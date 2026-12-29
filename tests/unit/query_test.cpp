#include <dxgi1_4.h>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_queries() {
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
    auto execute = [&] {
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };

    UINT64 frequency = 0;
    CHECK(queue->GetTimestampFrequency(&frequency) == S_OK);
    CHECK(frequency == 1000000000);
    CHECK(queue->GetTimestampFrequency(nullptr) == E_INVALIDARG);
    UINT64 gpu_clock = 0;
    UINT64 cpu_clock = 0;
    CHECK(queue->GetClockCalibration(&gpu_clock, &cpu_clock) == S_OK);
    CHECK(gpu_clock == 1000 && cpu_clock == 2000);
    CHECK(queue->GetClockCalibration(nullptr, &cpu_clock) == E_INVALIDARG);
    CHECK(queue->GetClockCalibration(&gpu_clock, nullptr) == E_INVALIDARG);

    // Timestamp heaps are made; heaps that would need real results are refused.
    D3D12_QUERY_HEAP_DESC desc{};
    desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    desc.Count = 8;
    ID3D12QueryHeap* heap = nullptr;
    CHECK(device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap)) == S_OK);
    ID3D12QueryHeap* refused = nullptr;
    desc.Type = D3D12_QUERY_HEAP_TYPE_VIDEO_DECODE_STATISTICS;
    CHECK(device->CreateQueryHeap(&desc, IID_PPV_ARGS(&refused)) == E_NOTIMPL);
    // Pipeline statistics heaps are made; their results are zeros.
    desc.Type = D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS;
    ID3D12QueryHeap* statistics = nullptr;
    CHECK(device->CreateQueryHeap(&desc, IID_PPV_ARGS(&statistics)) == S_OK);
    statistics->Release();
    // The Device5 to Device9 methods that are accepted.
    ID3D12Device9* device9 = nullptr;
    if (device->QueryInterface(IID_PPV_ARGS(&device9)) == S_OK) {
        ID3D12CommandQueue* queue1 = nullptr;
        CHECK(device9->CreateCommandQueue1(&queue_desc, IID_ID3D12Device, IID_PPV_ARGS(&queue1)) ==
              S_OK);
        queue1->Release();
        D3D12_SHADER_CACHE_SESSION_DESC cache_desc{};
        ID3D12ShaderCacheSession* cache = nullptr;
        CHECK(device9->CreateShaderCacheSession(&cache_desc, IID_PPV_ARGS(&cache)) == S_OK);
        const char key[] = "key";
        const char value[] = "value";
        CHECK(cache->StoreValue(key, 3, value, 5) == S_OK);
        char found[8] = {};
        UINT found_size = sizeof(found);
        CHECK(cache->FindValue(key, 3, found, &found_size) == S_OK && found_size == 5);
        cache->Release();
        CHECK(
            device9->ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAG_IMPLICIT_D3D_CACHE_FOR_DRIVER,
                                        D3D12_SHADER_CACHE_CONTROL_FLAG_CLEAR) == S_OK);
        device9->Release();
    }
    desc.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
    ID3D12QueryHeap* occlusion = nullptr;
    CHECK(device->CreateQueryHeap(&desc, IID_PPV_ARGS(&occlusion)) == S_OK);
    desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    desc.Count = 0;
    CHECK(device->CreateQueryHeap(&desc, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    CHECK(device->CreateQueryHeap(nullptr, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    CHECK(refused == nullptr);

    D3D12_HEAP_PROPERTIES readback{};
    readback.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 64;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);

    // A timestamp is recorded where it is asked for, and resolving copies exactly the range asked
    // for. Both name the same storage, which is one eight-byte slot per query.
    list->EndQuery(heap, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    list->EndQuery(heap, D3D12_QUERY_TYPE_TIMESTAMP, 7);
    list->ResolveQueryData(heap, D3D12_QUERY_TYPE_TIMESTAMP, 2, 4, buffer, 16);
    auto stream = execute();
    CHECK(stream->commands.size() == 3);
    const auto& first = std::get<me::backend::WriteTimestamp>(stream->commands[0]);
    const auto& last = std::get<me::backend::WriteTimestamp>(stream->commands[1]);
    CHECK(first.heap != nullptr && first.index == 0 && last.heap == first.heap && last.index == 7);
    CHECK(first.heap->size() == 64);
    CHECK(stream->has_timestamps);
    const auto& copy = std::get<me::backend::ResolveTimestamps>(stream->commands[2]);
    CHECK(copy.heap == first.heap && copy.first == 2 && copy.count == 4 &&
          copy.destination != nullptr && copy.destination_offset == 16);

    // An occlusion query is open between its two calls, and resolving copies the counts as they
    // are.
    list->BeginQuery(occlusion, D3D12_QUERY_TYPE_OCCLUSION, 1);
    list->EndQuery(occlusion, D3D12_QUERY_TYPE_OCCLUSION, 1);
    list->BeginQuery(occlusion, D3D12_QUERY_TYPE_BINARY_OCCLUSION, 2);
    list->EndQuery(occlusion, D3D12_QUERY_TYPE_BINARY_OCCLUSION, 2);
    list->ResolveQueryData(occlusion, D3D12_QUERY_TYPE_OCCLUSION, 1, 2, buffer, 8);
    // Predication on a value in a buffer, then off. Not equal zero is on for a value that is not
    // zero, so the commands run when it is.
    list->SetPredication(buffer, 16, D3D12_PREDICATION_OP_NOT_EQUAL_ZERO);
    list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    auto occluded = execute();
    CHECK(occluded->commands.size() == 7);
    const auto& begin = std::get<me::backend::BeginOcclusion>(occluded->commands[0]);
    CHECK(begin.slots != nullptr && begin.index == 1 && !begin.binary);
    CHECK(std::holds_alternative<me::backend::EndOcclusion>(occluded->commands[1]));
    CHECK(std::get<me::backend::BeginOcclusion>(occluded->commands[2]).binary);
    const auto& counts = std::get<me::backend::CopyBuffer>(occluded->commands[4]);
    CHECK(counts.source == begin.slots && counts.source_offset == 8 && counts.size == 16 &&
          counts.destination_offset == 8);
    const auto& on = std::get<me::backend::SetPredication>(occluded->commands[5]);
    CHECK(on.buffer != nullptr && on.offset == 16 && on.run_when_zero);
    CHECK(std::get<me::backend::SetPredication>(occluded->commands[6]).buffer == nullptr);

    // Ignored: past the heap, another type, no heap.
    list->EndQuery(heap, D3D12_QUERY_TYPE_TIMESTAMP, 8);
    list->EndQuery(heap, D3D12_QUERY_TYPE_OCCLUSION, 0);
    list->BeginQuery(heap, D3D12_QUERY_TYPE_OCCLUSION, 0);
    list->BeginQuery(occlusion, D3D12_QUERY_TYPE_OCCLUSION, 8);
    list->BeginQuery(occlusion, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    list->EndQuery(nullptr, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    // Ignored: past the heap, past the buffer, a misaligned offset, no queries, another query
    // type, no heap and no buffer. Predication records nothing.
    list->ResolveQueryData(heap, D3D12_QUERY_TYPE_TIMESTAMP, 6, 3, buffer, 0);
    list->ResolveQueryData(heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 8, buffer, 8);
    list->ResolveQueryData(heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 1, buffer, 4);
    list->ResolveQueryData(heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 0, buffer, 0);
    list->ResolveQueryData(heap, D3D12_QUERY_TYPE_OCCLUSION, 0, 1, buffer, 0);
    list->ResolveQueryData(nullptr, D3D12_QUERY_TYPE_TIMESTAMP, 0, 1, buffer, 0);
    list->ResolveQueryData(heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 1, nullptr, 0);
    list->ResolveQueryData(occlusion, D3D12_QUERY_TYPE_TIMESTAMP, 0, 1, buffer, 0);
    list->SetPredication(buffer, 4, D3D12_PREDICATION_OP_EQUAL_ZERO);  // misaligned
    list->SetPredication(buffer, 64, D3D12_PREDICATION_OP_EQUAL_ZERO); // past the buffer
    CHECK(execute()->commands.empty());

    CHECK(buffer->Release() == 0);
    CHECK(occlusion->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
