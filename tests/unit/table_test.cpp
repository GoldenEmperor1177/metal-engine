// D3D12 reads descriptor tables when a command list executes, not when the table is set.
#include <dxgi1_4.h>

#include <memory>
#include <vector>

#include "check.h"
#include "core/backend.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

// The offset of the constant buffer bound in front of the first dispatch of the last execution,
// or -1 when nothing was bound there.
int bound_offset() {
    int offset = -1;
    for (const auto& command : fake_log().executed.back()->commands) {
        if (const auto* set = std::get_if<me::backend::SetConstantBuffer>(&command)) {
            offset = static_cast<int>(set->offset);
        }
        if (std::holds_alternative<me::backend::Dispatch>(command)) {
            return offset;
        }
    }
    return -1;
}

} // namespace

void test_table() {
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
    ID3D12CommandAllocator* bundle_allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_BUNDLE,
                                         IID_PPV_ARGS(&bundle_allocator)) == S_OK);
    ID3D12GraphicsCommandList* bundle = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_BUNDLE, bundle_allocator, nullptr,
                                    IID_PPV_ARGS(&bundle)) == S_OK);

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 1024;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    auto write = [&](UINT offset) {
        D3D12_CONSTANT_BUFFER_VIEW_DESC view{};
        view.BufferLocation = buffer->GetGPUVirtualAddress() + offset;
        view.SizeInBytes = 256;
        device->CreateConstantBufferView(&view, heap->GetCPUDescriptorHandleForHeapStart());
    };

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    CHECK(blob->Release() == 0);

    auto set_table = [&](ID3D12GraphicsCommandList* on) {
        ID3D12DescriptorHeap* heaps[] = {heap};
        on->SetDescriptorHeaps(1, heaps);
        on->SetComputeRootSignature(root);
        on->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    };
    ID3D12CommandList* lists[] = {list};

    // Written after the table is set, and changed again after the list is closed.
    write(0);
    set_table(list);
    write(256);
    list->Dispatch(1, 1, 1);
    CHECK(list->Close() == S_OK);
    write(512);
    queue->ExecuteCommandLists(1, lists);
    CHECK(bound_offset() == 512);
    // The same list reads the descriptor again each time it runs.
    write(768);
    queue->ExecuteCommandLists(1, lists);
    CHECK(bound_offset() == 768);

    // A table set on the list serves the draws of a bundle it runs.
    bundle->Dispatch(1, 1, 1);
    CHECK(bundle->Close() == S_OK);
    CHECK(list->Reset(allocator, nullptr) == S_OK);
    set_table(list);
    list->ExecuteBundle(bundle);
    CHECK(list->Close() == S_OK);
    write(256);
    queue->ExecuteCommandLists(1, lists);
    CHECK(bound_offset() == 256);

    // So does a table the bundle sets itself.
    CHECK(bundle->Reset(bundle_allocator, nullptr) == S_OK);
    set_table(bundle);
    bundle->Dispatch(1, 1, 1);
    CHECK(bundle->Close() == S_OK);
    CHECK(list->Reset(allocator, nullptr) == S_OK);
    list->ExecuteBundle(bundle);
    CHECK(list->Close() == S_OK);
    write(512);
    queue->ExecuteCommandLists(1, lists);
    CHECK(bound_offset() == 512);

    // A list that has both a table and a timestamp still makes the GPU read its clock.
    D3D12_QUERY_HEAP_DESC query_desc{};
    query_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    query_desc.Count = 2;
    ID3D12QueryHeap* query_heap = nullptr;
    CHECK(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&query_heap)) == S_OK);
    CHECK(list->Reset(allocator, nullptr) == S_OK);
    set_table(list);
    list->EndQuery(query_heap, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    list->Dispatch(1, 1, 1);
    CHECK(list->Close() == S_OK);
    write(256);
    queue->ExecuteCommandLists(1, lists);
    CHECK(fake_log().executed.back()->has_timestamps);
    CHECK(bound_offset() == 256);
    query_heap->Release();
    CHECK(list->Reset(allocator, nullptr) == S_OK);
    set_table(list);
    list->Dispatch(1, 1, 1);
    CHECK(list->Close() == S_OK);
    write(512);
    queue->ExecuteCommandLists(1, lists);

    // A stream made of a recorded list and insertions reads as one list, and the recorded
    // list is shared, not changed.
    {
        auto recorded = std::make_shared<me::backend::CommandStream>();
        recorded->commands.emplace_back(me::backend::Draw{});
        recorded->commands.emplace_back(me::backend::Dispatch{});
        auto layered = std::make_shared<me::backend::CommandStream>();
        layered->base = recorded;
        layered->has_timestamps = true;
        layered->insertions.push_back({0, {me::backend::SetBlendFactor{}}});
        layered->insertions.push_back({2, {me::backend::SetStencilReference{}}});
        layered->insertions.push_back({2, {me::backend::SetBlendFactor{}}});
        const auto flat = me::backend::flatten(layered);
        CHECK(flat->commands.size() == 5);
        CHECK(flat->has_timestamps);
        CHECK(std::holds_alternative<me::backend::SetBlendFactor>(flat->commands[0]));
        CHECK(std::holds_alternative<me::backend::Draw>(flat->commands[1]));
        CHECK(std::holds_alternative<me::backend::Dispatch>(flat->commands[2]));
        CHECK(std::holds_alternative<me::backend::SetStencilReference>(flat->commands[3]));
        CHECK(std::holds_alternative<me::backend::SetBlendFactor>(flat->commands[4]));
        CHECK(recorded->commands.size() == 2);
        CHECK(me::backend::flatten(recorded) == recorded);
    }

    // The list keeps the heap's memory alive.
    CHECK(heap->Release() != 0);
    queue->ExecuteCommandLists(1, lists);
    CHECK(bound_offset() == 512);

    CHECK(bundle->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(root->Release() == 0);
    CHECK(buffer->Release() == 0);
    CHECK(bundle_allocator->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
