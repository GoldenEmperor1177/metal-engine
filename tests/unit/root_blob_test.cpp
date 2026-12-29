// Root signature blobs in Microsoft's form, and the deserializers that read them.
#include <cstring>

#include "check.h"
#include "d3d12/api.h"
#include "d3d12/root_signature.h"
#include "tests.h"

namespace {

void release(IUnknown* object) {
    if (object != nullptr) {
        object->Release();
    }
}

} // namespace

void test_root_blob() {
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 2, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &range};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {1, 0, 4};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = 8.0F;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 2;
    desc.pParameters = params;
    desc.NumStaticSamplers = 1;
    desc.pStaticSamplers = &sampler;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    // Microsoft's header: version, parameter count and offset, sampler count and offset, flags.
    uint32_t header[6]{};
    CHECK(blob->GetBufferSize() >= sizeof(header));
    std::memcpy(header, blob->GetBufferPointer(), sizeof(header));
    CHECK(header[0] == 1);
    CHECK(header[1] == 2);
    CHECK(header[2] == 24);
    CHECK(header[3] == 1);
    CHECK(header[5] == static_cast<uint32_t>(desc.Flags));

    // The deserializer returns the description that was serialized.
    ID3D12RootSignatureDeserializer* reader = nullptr;
    CHECK(D3D12CreateRootSignatureDeserializer(blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_ID3D12RootSignatureDeserializer,
                                               reinterpret_cast<void**>(&reader)) == S_OK);
    const D3D12_ROOT_SIGNATURE_DESC* back = reader->GetRootSignatureDesc();
    CHECK(back->NumParameters == 2);
    CHECK(back->pParameters[0].ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE);
    CHECK(back->pParameters[0].DescriptorTable.pDescriptorRanges[0].NumDescriptors == 4);
    CHECK(back->pParameters[0].DescriptorTable.pDescriptorRanges[0].BaseShaderRegister == 2);
    CHECK(back->pParameters[1].Constants.Num32BitValues == 4);
    CHECK(back->NumStaticSamplers == 1);
    CHECK(back->pStaticSamplers[0].MaxLOD == 8.0F);
    CHECK(back->Flags == desc.Flags);
    release(reader);

    // The versioned one converts a 1.0 blob to 1.1 with volatile flags.
    ID3D12VersionedRootSignatureDeserializer* versioned = nullptr;
    CHECK(D3D12CreateVersionedRootSignatureDeserializer(
              blob->GetBufferPointer(), blob->GetBufferSize(),
              IID_ID3D12VersionedRootSignatureDeserializer,
              reinterpret_cast<void**>(&versioned)) == S_OK);
    CHECK(versioned->GetUnconvertedRootSignatureDesc()->Version == D3D_ROOT_SIGNATURE_VERSION_1_0);
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* up = nullptr;
    CHECK(versioned->GetRootSignatureDescAtVersion(D3D_ROOT_SIGNATURE_VERSION_1_1, &up) == S_OK);
    CHECK(up->Version == D3D_ROOT_SIGNATURE_VERSION_1_1);
    CHECK(static_cast<uint32_t>(
              up->Desc_1_1.pParameters[0].DescriptorTable.pDescriptorRanges[0].Flags) ==
          (static_cast<uint32_t>(D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE) |
           static_cast<uint32_t>(D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE)));
    release(versioned);

    // A 1.1 blob round-trips its flags.
    D3D12_DESCRIPTOR_RANGE1 range1{D3D12_DESCRIPTOR_RANGE_TYPE_UAV,         1, 0, 0,
                                   D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC, 0};
    D3D12_ROOT_PARAMETER1 param1{};
    param1.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param1.DescriptorTable = {1, &range1};
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC vdesc{};
    vdesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    vdesc.Desc_1_1.NumParameters = 1;
    vdesc.Desc_1_1.pParameters = &param1;
    ID3DBlob* blob11 = nullptr;
    CHECK(D3D12SerializeVersionedRootSignature(&vdesc, &blob11, nullptr) == S_OK);
    CHECK(D3D12CreateVersionedRootSignatureDeserializer(
              blob11->GetBufferPointer(), blob11->GetBufferSize(),
              IID_ID3D12VersionedRootSignatureDeserializer,
              reinterpret_cast<void**>(&versioned)) == S_OK);
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* same = versioned->GetUnconvertedRootSignatureDesc();
    CHECK(same->Version == D3D_ROOT_SIGNATURE_VERSION_1_1);
    CHECK(same->Desc_1_1.pParameters[0].DescriptorTable.pDescriptorRanges[0].Flags ==
          D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC);
    release(versioned);
    release(blob11);

    // Damaged bytes are refused, and so is a wrong interface.
    int placeholder = 0;
    void* none = &placeholder;
    CHECK(D3D12CreateRootSignatureDeserializer("junk", 4, IID_ID3D12RootSignatureDeserializer,
                                               &none) == E_INVALIDARG);
    CHECK(none == nullptr);
    CHECK(D3D12CreateRootSignatureDeserializer(blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_ID3D12Device, &none) == E_NOINTERFACE);
    release(blob);
}
