#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

using me::backend::SetConstantBuffer;
using me::backend::SetConstantBytes;

D3D12_ROOT_PARAMETER constants_param(UINT reg, UINT count, D3D12_SHADER_VISIBILITY visibility) {
    D3D12_ROOT_PARAMETER p{};
    p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p.Constants = {reg, 0, count};
    p.ShaderVisibility = visibility;
    return p;
}

D3D12_ROOT_PARAMETER view_param(D3D12_ROOT_PARAMETER_TYPE type, UINT reg,
                                D3D12_SHADER_VISIBILITY visibility) {
    D3D12_ROOT_PARAMETER p{};
    p.ParameterType = type;
    p.Descriptor = {reg, 0};
    p.ShaderVisibility = visibility;
    return p;
}

ID3D12RootSignature* make_root(ID3D12Device* device, const D3D12_ROOT_PARAMETER* params, UINT n) {
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = n;
    desc.pParameters = params;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* root = nullptr;
    CHECK(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    CHECK(blob->Release() == 0);
    return root;
}

uint32_t word(const SetConstantBytes& bytes, size_t index) {
    uint32_t value = 0;
    std::memcpy(&value, bytes.data.data() + index * 4, 4);
    return value;
}

} // namespace

void test_root_parameters() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 1024;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);
    const D3D12_GPU_VIRTUAL_ADDRESS address = buffer->GetGPUVirtualAddress();

    // Runs the recorded list and returns what the backend saw; the list is ready to record again.
    auto execute = [&] {
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };

    const D3D12_ROOT_PARAMETER params[] = {
        constants_param(1, 4, D3D12_SHADER_VISIBILITY_PIXEL),
        view_param(D3D12_ROOT_PARAMETER_TYPE_SRV, 2, D3D12_SHADER_VISIBILITY_ALL),
        view_param(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, D3D12_SHADER_VISIBILITY_ALL),
        view_param(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, D3D12_SHADER_VISIBILITY_ALL),
    };
    ID3D12RootSignature* root = make_root(device, params, 4);

    // Root constants: a partial update keeps the values set before it, and the block is padded to
    // 16 bytes and bound at the slot of the constant buffer register.
    list->SetGraphicsRootSignature(root);
    const UINT two[2] = {1, 2};
    list->SetGraphicsRoot32BitConstants(0, 2, two, 0);
    list->SetGraphicsRoot32BitConstant(0, 9, 3);
    auto stream = execute();
    CHECK(stream->commands.size() == 2);
    const auto& first = std::get<SetConstantBytes>(stream->commands[0]);
    CHECK(first.stages == 2 && first.slot == me::kConstantBufferBase + 1);
    CHECK(first.data.size() == 16 && word(first, 0) == 1 && word(first, 1) == 2 &&
          word(first, 2) == 0 && word(first, 3) == 0);
    const auto& second = std::get<SetConstantBytes>(stream->commands[1]);
    CHECK(word(second, 0) == 1 && word(second, 1) == 2 && word(second, 3) == 9);

    // Calls that break the rules are ignored: a range past the end, a parameter of another type,
    // a parameter that does not exist, no data, and no root signature at all.
    list->SetGraphicsRootSignature(root);
    list->SetGraphicsRoot32BitConstants(0, 2, two, 3);
    list->SetGraphicsRoot32BitConstants(0, 1, two, 4);
    list->SetGraphicsRoot32BitConstants(1, 1, two, 0);
    list->SetGraphicsRoot32BitConstants(9, 1, two, 0);
    list->SetGraphicsRoot32BitConstants(0, 1, nullptr, 0);
    CHECK(execute()->commands.empty());

    // Setting the root signature again forgets the earlier values.
    list->SetGraphicsRootSignature(root);
    list->SetGraphicsRoot32BitConstant(0, 7, 3);
    stream = execute();
    const auto& fresh = std::get<SetConstantBytes>(stream->commands[0]);
    CHECK(word(fresh, 0) == 0 && word(fresh, 3) == 7);

    // The same list, with the compute root signature, binds constants for the compute stage.
    const D3D12_ROOT_PARAMETER compute_params[] = {
        constants_param(1, 4, D3D12_SHADER_VISIBILITY_ALL)};
    ID3D12RootSignature* compute_root = make_root(device, compute_params, 1);
    list->SetComputeRootSignature(root);
    list->SetComputeRoot32BitConstants(0, 2, two, 2); // pixel only: nothing for compute
    CHECK(execute()->commands.empty());
    list->SetComputeRootSignature(compute_root);
    list->SetComputeRoot32BitConstants(0, 2, two, 2);
    stream = execute();
    CHECK(stream->commands.size() == 1);
    const auto& compute = std::get<SetConstantBytes>(stream->commands[0]);
    CHECK(compute.stages == 4 && word(compute, 2) == 1 && word(compute, 3) == 2);

    // Root shader resource views bind a buffer at the shader resource slot of the register.
    list->SetGraphicsRootSignature(root);
    list->SetGraphicsRootShaderResourceView(1, address + 256);
    list->SetGraphicsRootShaderResourceView(1, 0x42);    // not a buffer: ignored
    list->SetGraphicsRootShaderResourceView(3, address); // a CBV parameter: ignored
    stream = execute();
    CHECK(stream->commands.size() == 1);
    const auto& srv = std::get<SetConstantBuffer>(stream->commands[0]);
    CHECK(srv.stages == 123 && srv.slot == me::kBufferViewSlot + 2 && srv.offset == 256);

    // Root unordered access views are for compute, pixel, mesh and amplification shaders, where
    // register uN is slot N. A graphics call reaches the pixel, mesh (128) and amplification (256)
    // stages, whatever else the parameter is visible to.
    list->SetGraphicsRootSignature(root);
    list->SetGraphicsRootUnorderedAccessView(2, address);
    stream = execute();
    CHECK(stream->commands.size() == 1);
    const auto& pixel_uav = std::get<SetConstantBuffer>(stream->commands[0]);
    CHECK(pixel_uav.stages == (2 | 128 | 256) && pixel_uav.slot == 3 && pixel_uav.offset == 0);
    list->SetComputeRootSignature(root);
    list->SetComputeRootUnorderedAccessView(2, address + 512);
    list->SetComputeRootShaderResourceView(1, address);
    stream = execute();
    CHECK(stream->commands.size() == 2);
    const auto& uav = std::get<SetConstantBuffer>(stream->commands[0]);
    CHECK(uav.stages == 4 && uav.slot == 3 && uav.offset == 512);
    const auto& compute_srv = std::get<SetConstantBuffer>(stream->commands[1]);
    CHECK(compute_srv.stages == 4 && compute_srv.slot == me::kBufferViewSlot + 2);

    // A constants parameter with no values has nothing to bind and must not reach the backend.
    const D3D12_ROOT_PARAMETER empty_params[] = {
        constants_param(0, 0, D3D12_SHADER_VISIBILITY_ALL)};
    ID3D12RootSignature* empty_root = make_root(device, empty_params, 1);
    list->SetGraphicsRootSignature(empty_root);
    list->SetGraphicsRoot32BitConstants(0, 0, two, 0);
    list->SetGraphicsRoot32BitConstant(0, 1, 0);
    CHECK(execute()->commands.empty());
    CHECK(empty_root->Release() == 0);

    CHECK(compute_root->Release() == 0);
    CHECK(root->Release() == 0);
    CHECK(buffer->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
