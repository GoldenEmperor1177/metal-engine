#include <dxgi1_4.h>

#include <memory>

#include "check.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

D3D12_RESOURCE_DESC buffer_desc(UINT64 size) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}

ID3D12RootSignature* table_root(ID3D12Device* device, D3D12_SHADER_VISIBILITY visibility,
                                UINT space = 0) {
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
    range.NumDescriptors = 2;
    range.RegisterSpace = space;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {1, &range};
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

size_t count_constants(const std::shared_ptr<const me::backend::CommandStream>& stream) {
    size_t n = 0;
    for (const auto& command : stream->commands) {
        n += std::holds_alternative<me::backend::SetConstantBuffer>(command) ? 1 : 0;
    }
    return n;
}

} // namespace

void test_constant_buffers() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc = buffer_desc(1024);
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);
    const D3D12_GPU_VIRTUAL_ADDRESS address = buffer->GetGPUVirtualAddress();

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 4;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* hidden = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&hidden)) == S_OK);
    CHECK(hidden->GetGPUDescriptorHandleForHeapStart().ptr == 0);

    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_CONSTANT_BUFFER_VIEW_DESC view = {address + 256, 256};
    device->CreateConstantBufferView(&view, cpu);
    cpu.ptr += step;
    view = {address + 512, 512};
    device->CreateConstantBufferView(&view, cpu);
    cpu.ptr += step;
    view = {address + 512, 1024}; // runs past the end of the buffer: a null descriptor
    device->CreateConstantBufferView(&view, cpu);
    const D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap->GetGPUDescriptorHandleForHeapStart();
    CHECK(gpu.ptr != 0);

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);

    auto execute = [&]() -> std::shared_ptr<const me::backend::CommandStream> {
        CHECK(list->Close() == S_OK);
        queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };

    ID3D12RootSignature* vertex_root = table_root(device, D3D12_SHADER_VISIBILITY_VERTEX);
    ID3D12DescriptorHeap* heaps[] = {heap};

    // The two valid views come through, in register order, for the vertex stage.
    list->SetGraphicsRootSignature(vertex_root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, gpu);
    auto stream = execute();
    CHECK(count_constants(stream) == 2);
    const auto& first = std::get<me::backend::SetConstantBuffer>(stream->commands[0]);
    CHECK(first.stages == 1 && first.slot == me::kConstantBufferBase && first.offset == 256);
    const auto& second = std::get<me::backend::SetConstantBuffer>(stream->commands[1]);
    CHECK(second.slot == me::kConstantBufferBase + 1 && second.offset == 512);

    // Everything below is ignored: the call must not record anything, and must not crash.
    list->SetGraphicsRootSignature(vertex_root);
    list->SetGraphicsRootDescriptorTable(0, gpu); // no heap set on this list yet
    CHECK(count_constants(execute()) == 0);

    list->SetGraphicsRootSignature(vertex_root);
    ID3D12DescriptorHeap* hidden_heaps[] = {hidden};
    list->SetDescriptorHeaps(1, hidden_heaps);
    list->SetGraphicsRootDescriptorTable(0, hidden->GetGPUDescriptorHandleForHeapStart());
    list->SetGraphicsRootDescriptorTable(0, {0x1234});
    CHECK(count_constants(execute()) == 0);

    list->SetGraphicsRootSignature(vertex_root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, {gpu.ptr + 3}); // not on a slot boundary
    list->SetGraphicsRootDescriptorTable(0, {gpu.ptr + uint64_t{4} * step}); // one past the heap
    list->SetGraphicsRootDescriptorTable(7, gpu); // no such root parameter
    CHECK(count_constants(execute()) == 0);

    // A table whose range runs past the end of the heap stops at the end.
    list->SetGraphicsRootSignature(vertex_root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, {gpu.ptr + uint64_t{2} * step});
    CHECK(count_constants(execute()) == 0); // slot 2 is null and slot 3 is empty
    list->SetGraphicsRootSignature(vertex_root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, {gpu.ptr + uint64_t{1} * step});
    stream = execute();
    CHECK(count_constants(stream) == 1);
    CHECK(std::get<me::backend::SetConstantBuffer>(stream->commands[0]).offset == 512);

    // Stages follow the visibility.
    ID3D12RootSignature* all_root = table_root(device, D3D12_SHADER_VISIBILITY_ALL);
    list->SetGraphicsRootSignature(all_root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, gpu);
    stream = execute();
    CHECK(std::get<me::backend::SetConstantBuffer>(stream->commands[0]).stages == 123);

    ID3D12RootSignature* hull_root = table_root(device, D3D12_SHADER_VISIBILITY_HULL);
    list->SetGraphicsRootSignature(hull_root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, gpu);
    stream = execute();
    CHECK(count_constants(stream) == 2 &&
          std::get<me::backend::SetConstantBuffer>(stream->commands[0]).stages == 32);
    // A table in another register space is bound under a register of space 0.
    ID3D12RootSignature* space_root = table_root(device, D3D12_SHADER_VISIBILITY_VERTEX, 3);
    list->SetGraphicsRootSignature(space_root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, gpu);
    CHECK(count_constants(execute()) > 0);

    // A root constant buffer view resolves its address.
    D3D12_ROOT_PARAMETER root_cbv{};
    root_cbv.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    root_cbv.Descriptor = {2, 0};
    root_cbv.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &root_cbv;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* cbv_root = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&cbv_root)) == S_OK);
    CHECK(blob->Release() == 0);
    list->SetGraphicsRootSignature(cbv_root);
    list->SetGraphicsRootConstantBufferView(0, address + 768);
    list->SetGraphicsRootConstantBufferView(0, 0x42);    // not a buffer: ignored
    list->SetGraphicsRootConstantBufferView(9, address); // no such parameter: ignored
    stream = execute();
    CHECK(count_constants(stream) == 1);
    const auto& root_binding = std::get<me::backend::SetConstantBuffer>(stream->commands[0]);
    CHECK(root_binding.stages == 2 && root_binding.slot == me::kConstantBufferBase + 2 &&
          root_binding.offset == 768);

    CHECK(cbv_root->Release() == 0);
    CHECK(space_root->Release() == 0);
    CHECK(hull_root->Release() == 0);
    CHECK(all_root->Release() == 0);
    CHECK(vertex_root->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(hidden->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(buffer->Release() == 0);
    CHECK(device->Release() == 0);
}
