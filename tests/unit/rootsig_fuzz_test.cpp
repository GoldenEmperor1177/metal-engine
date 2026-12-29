// Damaged root signature blobs. A program (or a file on disk) can hand CreateRootSignature any
// bytes; the parser must accept only what it can represent, and whatever it accepts must be safe
// to bind, to build a pipeline from and to serialize again.
#include <dxgi1_4.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "d3d12/objects.h"
#include "d3d12/root_signature.h"
#include "fake_gpu.h"
#include "raytracing_shaders.h"
#include "shader/raytracing.h"
#include "tests.h"
#include "triangle_shaders.h"

namespace {

class Random {
public:
    explicit Random(uint32_t seed) : state_(seed == 0 ? 1 : seed) {}
    uint32_t next() {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return state_;
    }

private:
    uint32_t state_;
};

std::vector<unsigned char> rich_blob() {
    D3D12_DESCRIPTOR_RANGE1 ranges[2]{};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 3;
    ranges[0].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 2;
    ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER1 params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {2, ranges};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {2, 0, 4};
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[2].Descriptor = {1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[3].Descriptor = {4, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    for (auto& s : samplers) {
        s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        s.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        s.MaxLOD = D3D12_FLOAT32_MAX;
        s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    samplers[1].ShaderRegister = 1;
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
    desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    desc.Desc_1_1.NumParameters = 4;
    desc.Desc_1_1.pParameters = params;
    desc.Desc_1_1.NumStaticSamplers = 2;
    desc.Desc_1_1.pStaticSamplers = samplers;
    desc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeVersionedRootSignature(&desc, &blob, nullptr) == S_OK);
    const auto* p = static_cast<const unsigned char*>(blob->GetBufferPointer());
    std::vector<unsigned char> bytes(p, p + blob->GetBufferSize());
    blob->Release();
    return bytes;
}

// Everything a program can do with a root signature once it has one.
void use(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12RootSignature* root,
         bool build_pipeline) {
    const auto& model = dynamic_cast<me::d3d12::RootSignature*>(root)->model();
    list->SetGraphicsRootSignature(root);
    list->SetComputeRootSignature(root);
    const UINT count = static_cast<UINT>(model.parameters.size());
    const UINT values[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const D3D12_GPU_DESCRIPTOR_HANDLE table{16};
    for (UINT i = 0; i < count + 2 && i < 64; ++i) {
        list->SetGraphicsRootDescriptorTable(i, table);
        list->SetGraphicsRoot32BitConstants(i, 4, values, 0);
        list->SetGraphicsRoot32BitConstant(i, 1, 0);
        list->SetGraphicsRootConstantBufferView(i, 0);
        list->SetGraphicsRootShaderResourceView(i, 0);
        list->SetGraphicsRootUnorderedAccessView(i, 0);
        list->SetComputeRootDescriptorTable(i, table);
        list->SetComputeRoot32BitConstants(i, 4, values, 0);
    }
    if (build_pipeline) {
        const D3D12_INPUT_ELEMENT_DESC layout[2] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root;
        desc.VS = {kTriangleVS, kTriangleVSSize};
        desc.PS = {kTrianglePS, kTrianglePSSize};
        desc.InputLayout = {layout, 2};
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = UINT_MAX;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        ID3D12PipelineState* pso = nullptr;
        if (device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso)) == S_OK) {
            pso->Release();
        }
    }
}

} // namespace

void test_root_signature_fuzz() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);

    const std::vector<unsigned char> good = rich_blob();
    {
        ID3D12RootSignature* root = nullptr;
        CHECK(device->CreateRootSignature(0, good.data(), good.size(), IID_PPV_ARGS(&root)) ==
              S_OK);
        use(device, list, root, true);
        root->Release();
    }

    // The size limit: 64 constants fit, 65 do not, in both ways of making a signature.
    for (UINT values : {64u, 65u}) {
        D3D12_ROOT_PARAMETER param{};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        param.Constants = {0, 0, values};
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 1;
        desc.pParameters = &param;
        ID3DBlob* blob = nullptr;
        const HRESULT hr =
            D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr);
        CHECK(hr == (values == 64 ? S_OK : E_INVALIDARG));
        if (blob != nullptr) {
            blob->Release();
        }
    }

    const char* rounds_env = std::getenv("ME_ROOTSIG_ROUNDS");
    const int rounds =
        rounds_env != nullptr ? static_cast<int>(std::strtol(rounds_env, nullptr, 10)) : 4000;
    const char* seed_env = std::getenv("ME_ROOTSIG_SEED");
    Random random(seed_env != nullptr ? static_cast<uint32_t>(std::strtoul(seed_env, nullptr, 10))
                                      : 7);
    int accepted = 0;
    int refused = 0;
    int pipelines = 0;
    for (int round = 0; round < rounds; ++round) {
        std::vector<unsigned char> bytes = good;
        const uint32_t edits = 1 + random.next() % 4;
        for (uint32_t i = 0; i < edits; ++i) {
            const uint32_t at = random.next() % bytes.size();
            // Half the time put a value that is wrong but small, which is what reaches deep.
            bytes[at] = random.next() % 2 ? static_cast<unsigned char>(random.next())
                                          : static_cast<unsigned char>(random.next() % 12);
        }
        if (random.next() % 6 == 0) {
            bytes.resize(random.next() % bytes.size() + 1);
        }
        me::d3d12::RootSignatureModel model;
        // The blobs the serializer writes are in Microsoft's form; the private one is still read.
        if (!me::d3d12::deserialize_microsoft(bytes.data(), bytes.size(), &model) &&
            !me::d3d12::deserialize(bytes.data(), bytes.size(), &model)) {
            ++refused;
            ID3D12RootSignature* root = nullptr;
            // A blob in Microsoft's form is read too, so what the private reader refuses may be
            // accepted there; either way the answer is a result, not a crash.
            const HRESULT made =
                device->CreateRootSignature(0, bytes.data(), bytes.size(), IID_PPV_ARGS(&root));
            CHECK(made == E_INVALIDARG || made == S_OK);
            if (root != nullptr) {
                root->Release();
            }
            continue;
        }
        ++accepted;
        // What was accepted is a valid signature: it survives a round trip unchanged.
        const std::vector<unsigned char> again = me::d3d12::serialize(model);
        me::d3d12::RootSignatureModel second;
        CHECK(me::d3d12::deserialize(again.data(), again.size(), &second));
        CHECK(me::d3d12::serialize(second) == again);

        ID3D12RootSignature* root = nullptr;
        if (device->CreateRootSignature(0, bytes.data(), bytes.size(), IID_PPV_ARGS(&root)) !=
            S_OK) {
            continue;
        }
        const bool build = (pipelines < 300) && (round % 4 == 0);
        pipelines += build ? 1 : 0;
        use(device, list, root, build);
        root->Release();
    }
    // The form a shader library carries: the root signatures of the ray tracing sample's library,
    // damaged the same ways. Whatever is accepted has to be a model the rest can use.
    {
        std::vector<me::shader::RtLibrarySubobject> found;
        std::string library_error;
        CHECK(me::shader::rt_library_subobjects(kRayTracingLib, kRayTracingLibSize, &found,
                                                &library_error));
        int embedded = 0;
        for (const auto& subobject : found) {
            if (subobject.blob.empty()) {
                continue;
            }
            ++embedded;
            me::d3d12::RootSignatureModel model;
            CHECK(me::d3d12::deserialize_microsoft(subobject.blob.data(), subobject.blob.size(),
                                                   &model));
            for (int round = 0; round < 2000; ++round) {
                std::vector<unsigned char> bytes = subobject.blob;
                const uint32_t edits = 1 + random.next() % 4;
                for (uint32_t i = 0; i < edits; ++i) {
                    bytes[random.next() % bytes.size()] = static_cast<unsigned char>(
                        random.next() % 2 ? random.next() : random.next() % 12);
                }
                if (random.next() % 6 == 0) {
                    bytes.resize(random.next() % bytes.size() + 1);
                }
                me::d3d12::RootSignatureModel damaged;
                if (me::d3d12::deserialize_microsoft(bytes.data(), bytes.size(), &damaged)) {
                    CHECK(damaged.parameters.size() <= 64);
                }
            }
        }
        CHECK(embedded == 2);
    }
    CHECK(accepted > 0 && refused > 0);
    std::printf("damaged root signatures: %d refused, %d accepted\n", refused, accepted);

    list->Release();
    allocator->Release();
    CHECK(device->Release() == 0);
}
