#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "compute_shaders.h"
#include "constbuffer_shaders.h"
#include "core/backend.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"

namespace {

template <typename T>
const T* find_command(const std::shared_ptr<const me::backend::CommandStream>& stream) {
    for (const auto& command : stream->commands) {
        if (const auto* found = std::get_if<T>(&command)) {
            return found;
        }
    }
    return nullptr;
}

ID3D12RootSignature* make_root(ID3D12Device* device, D3D12_SHADER_VISIBILITY visibility) {
    D3D12_DESCRIPTOR_RANGE ranges[3] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
    ranges[0].NumDescriptors = 1;
    ranges[0].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[1].NumDescriptors = 1;
    ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[2].NumDescriptors = 1;
    ranges[2].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {3, ranges};
    param.ShaderVisibility = visibility;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 1;
    desc.pParameters = &param;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* root = nullptr;
    CHECK(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    CHECK(blob->Release() == 0);
    return root;
}

} // namespace

void test_compute() {
    // The shader converter reads the thread group size, the constant buffer and the buffer view.
    me::shader::Translation cs;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kComputeCS, kComputeCSSize, me::shader::Stage::Compute, {}, {},
                                  &cs, &error));
    CHECK(cs.threads[0] == 64 && cs.threads[1] == 1 && cs.threads[2] == 1);
    CHECK(cs.constant_buffers == std::vector<uint32_t>{0});
    CHECK(cs.unordered_access_views == std::vector<uint32_t>{0});
    CHECK(cs.buffer_views == std::vector<uint32_t>{0});
    CHECK(cs.msl.find("[[buffer(25)]]") != std::string::npos);
    CHECK(cs.msl.find("kernel void main0") != std::string::npos);
    CHECK(cs.msl.find("[[buffer(16)]]") != std::string::npos);
    CHECK(cs.msl.find("device") != std::string::npos);
    // A compute shader is refused as a pixel shader, and a pixel shader as a compute shader.
    me::shader::Translation other;
    CHECK(!me::shader::dxil_to_msl(kComputeCS, kComputeCSSize, me::shader::Stage::Pixel, {}, {},
                                   &other, &error));
    CHECK(!me::shader::dxil_to_msl(kConstBufferPS, kConstBufferPSSize, me::shader::Stage::Compute,
                                   {}, {}, &other, &error));

    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    ID3D12RootSignature* root = make_root(device, D3D12_SHADER_VISIBILITY_ALL);
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root;
    pso.CS = {kComputeCS, kComputeCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)) == S_OK);
    CHECK(fake_log().compute_pipelines.size() == 1 &&
          fake_log().compute_pipelines[0].threads[0] == 64 &&
          fake_log().compute_pipelines[0].entry == "main0");

    // Descriptions that cannot work are refused.
    ID3D12PipelineState* rejected = nullptr;
    D3D12_COMPUTE_PIPELINE_STATE_DESC bad = pso;
    bad.CS = {};
    CHECK(device->CreateComputePipelineState(&bad, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    CHECK(device->CreateComputePipelineState(nullptr, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    bad = pso;
    bad.CS = {kConstBufferPS, kConstBufferPSSize};
    CHECK(device->CreateComputePipelineState(&bad, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    bad = pso;
    bad.Flags = D3D12_PIPELINE_STATE_FLAG_TOOL_DEBUG;
    CHECK(device->CreateComputePipelineState(&bad, IID_PPV_ARGS(&rejected)) ==
          DXGI_ERROR_UNSUPPORTED);
    bad = pso;
    std::memset(&bad.Flags, 0xAB, sizeof(bad.Flags));
    CHECK(device->CreateComputePipelineState(&bad, IID_PPV_ARGS(&rejected)) ==
          DXGI_ERROR_UNSUPPORTED);
    CHECK(rejected == nullptr);

    // Resources: a constant buffer and a buffer for unordered access.
    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 4096;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buffer_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* data = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&data)) == S_OK);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 3;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const D3D12_CPU_DESCRIPTOR_HANDLE cbv_slot = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_CPU_DESCRIPTOR_HANDLE srv_slot = cbv_slot;
    srv_slot.ptr += step;
    D3D12_CPU_DESCRIPTOR_HANDLE uav_slot = srv_slot;
    uav_slot.ptr += step;
    const D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap->GetGPUDescriptorHandleForHeapStart();

    D3D12_CONSTANT_BUFFER_VIEW_DESC cbv{};
    cbv.BufferLocation = data->GetGPUVirtualAddress() + 256;
    cbv.SizeInBytes = 256;
    device->CreateConstantBufferView(&cbv, cbv_slot);

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Buffer.FirstElement = 32;
    srv.Buffer.NumElements = 16;
    srv.Buffer.StructureByteStride = 4;
    device->CreateShaderResourceView(data, &srv, srv_slot);

    D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
    view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    view.Buffer.FirstElement = 16;
    view.Buffer.NumElements = 64;
    view.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(data, nullptr, &view, uav_slot);

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);
    ID3D12DescriptorHeap* heaps[] = {heap};
    auto run = [&]() {
        list->SetPipelineState(pipeline);
        list->SetComputeRootSignature(root);
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootDescriptorTable(0, gpu);
        list->Dispatch(16, 2, 1);
        CHECK(list->Close() == S_OK);
        queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };
    auto buffers_in = [](const std::shared_ptr<const me::backend::CommandStream>& stream) {
        std::vector<me::backend::SetConstantBuffer> found;
        for (const auto& command : stream->commands) {
            if (const auto* set = std::get_if<me::backend::SetConstantBuffer>(&command)) {
                found.push_back(*set);
            }
        }
        return found;
    };

    auto stream = run();
    const auto bound = buffers_in(stream);
    CHECK(bound.size() == 3);
    // The constant buffer keeps slot 16 + N, the buffer view of register tN uses slot 25 + N and
    // the view of register uN uses slot N.
    CHECK(bound[0].stages == 4 && bound[0].slot == 16 && bound[0].offset == 256);
    CHECK(bound[1].stages == 4 && bound[1].slot == me::kBufferViewSlot && bound[1].offset == 128);
    CHECK(bound[2].stages == 4 && bound[2].slot == 0 && bound[2].offset == 64);
    const auto* dispatch = find_command<me::backend::Dispatch>(stream);
    CHECK(dispatch != nullptr && dispatch->x == 16 && dispatch->y == 2 && dispatch->z == 1);
    CHECK(find_command<me::backend::SetPipeline>(stream) != nullptr);

    // Views that cannot be bound become null descriptors, and the table binds only the rest.
    auto null_view = [&](ID3D12Resource* resource, ID3D12Resource* counter,
                         const D3D12_UNORDERED_ACCESS_VIEW_DESC* v) {
        device->CreateUnorderedAccessView(resource, counter, v, uav_slot);
        CHECK(buffers_in(run()).size() == 2);
    };
    D3D12_UNORDERED_ACCESS_VIEW_DESC bad_view = view;
    bad_view.Buffer.FirstElement = 1000;
    null_view(data, nullptr, &bad_view); // past the end
    bad_view = view;
    bad_view.Buffer.NumElements = UINT_MAX;
    null_view(data, nullptr, &bad_view); // too many
    bad_view = view;
    bad_view.Buffer.FirstElement = UINT64_MAX;
    null_view(data, nullptr, &bad_view); // would overflow
    bad_view = view;
    bad_view.Buffer.StructureByteStride = 0;
    null_view(data, nullptr, &bad_view); // no element size
    bad_view = view;
    bad_view.Format = DXGI_FORMAT_R32_FLOAT;
    null_view(data, nullptr, &bad_view); // typed
    bad_view = view;
    bad_view.Buffer.CounterOffsetInBytes = 16;
    null_view(data, nullptr, &bad_view);
    bad_view = view;
    bad_view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    null_view(data, nullptr, &bad_view);
    bad_view = view;
    std::memset(&bad_view.ViewDimension, 0xAB, sizeof(bad_view.ViewDimension));
    null_view(data, nullptr, &bad_view);
    device->CreateUnorderedAccessView(data, data, &view, uav_slot); // a counter at offset 0
    CHECK(buffers_in(run()).back().counter != nullptr);
    null_view(data, nullptr, nullptr);
    null_view(nullptr, nullptr, &view);
    // A raw view needs R32_TYPELESS and no stride.
    bad_view = view;
    bad_view.Format = DXGI_FORMAT_R32_TYPELESS;
    bad_view.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    null_view(data, nullptr, &bad_view); // the stride is still set
    bad_view.Buffer.StructureByteStride = 0;
    device->CreateUnorderedAccessView(data, nullptr, &bad_view, uav_slot);
    CHECK(buffers_in(run()).size() == 3);
    device->CreateUnorderedAccessView(nullptr, nullptr, nullptr, {0});

    // Buffer shader resource views: bad ones become null descriptors and bind nothing.
    auto null_srv = [&](ID3D12Resource* resource, const D3D12_SHADER_RESOURCE_VIEW_DESC* v) {
        device->CreateShaderResourceView(resource, v, srv_slot);
        CHECK(buffers_in(run()).size() == 2);
    };
    D3D12_SHADER_RESOURCE_VIEW_DESC bad_srv = srv;
    bad_srv.Buffer.FirstElement = 5000;
    null_srv(data, &bad_srv);
    bad_srv = srv;
    bad_srv.Buffer.NumElements = UINT_MAX;
    null_srv(data, &bad_srv);
    bad_srv = srv;
    bad_srv.Buffer.FirstElement = UINT64_MAX;
    null_srv(data, &bad_srv);
    bad_srv = srv;
    bad_srv.Buffer.StructureByteStride = 0;
    null_srv(data, &bad_srv);
    bad_srv = srv;
    bad_srv.Format = DXGI_FORMAT_R32_FLOAT;
    null_srv(data, &bad_srv);
    bad_srv = srv;
    bad_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    null_srv(data, &bad_srv);
    bad_srv = srv;
    std::memset(&bad_srv.ViewDimension, 0xAB, sizeof(bad_srv.ViewDimension));
    null_srv(data, &bad_srv);
    null_srv(data, nullptr);
    null_srv(nullptr, &srv);
    // A raw view needs R32_TYPELESS and no stride.
    bad_srv = srv;
    bad_srv.Format = DXGI_FORMAT_R32_TYPELESS;
    bad_srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    null_srv(data, &bad_srv);
    bad_srv.Buffer.StructureByteStride = 0;
    device->CreateShaderResourceView(data, &bad_srv, srv_slot);
    CHECK(buffers_in(run()).size() == 3);
    device->CreateShaderResourceView(data, &srv, srv_slot);

    // A table that is not visible to compute shaders binds nothing, and so does a missing one.
    ID3D12RootSignature* pixel_only = make_root(device, D3D12_SHADER_VISIBILITY_PIXEL);
    list->SetComputeRootSignature(pixel_only);
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, gpu);
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    CHECK(buffers_in(fake_log().executed.back()).empty());
    CHECK(list->Reset(allocator, nullptr) == S_OK);
    // The graphics root signature is separate: a compute table does not use it.
    list->SetGraphicsRootSignature(root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, gpu);
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    CHECK(buffers_in(fake_log().executed.back()).empty());
    CHECK(list->Reset(allocator, nullptr) == S_OK);

    CHECK(pixel_only->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(data->Release() == 0);
    CHECK(pipeline->Release() == 0);
    CHECK(root->Release() == 0);
    CHECK(device->Release() == 0);
}
