#include <dxgi1_4.h>

#include <atomic>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

// Several threads share one device and one queue, each with lists, resources and descriptors of its
// own, as game engines do with a worker per core. Nothing is checked about the pictures: the point
// is that it works, and under the thread sanitizer that nothing is shared that should not be.
void test_threads() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);

    const char* rounds_env = std::getenv("ME_THREAD_ROUNDS");
    const int rounds = rounds_env != nullptr ? std::atoi(rounds_env) : 40; // NOLINT
    constexpr int kThreads = 8;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            ID3D12CommandAllocator* allocator = nullptr;
            ID3D12GraphicsCommandList* list = nullptr;
            ID3D12DescriptorHeap* rtv_heap = nullptr;
            ID3D12Fence* fence = nullptr;
            D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
            heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            heap_desc.NumDescriptors = 1;
            if (device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                               IID_PPV_ARGS(&allocator)) != S_OK ||
                device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                          IID_PPV_ARGS(&list)) != S_OK ||
                device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)) != S_OK ||
                device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)) != S_OK) {
                ++failures;
                return;
            }
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            uint64_t signalled = 0;
            for (int i = 0; i < rounds; ++i) {
                D3D12_RESOURCE_DESC texture{};
                texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                texture.Width = 16;
                texture.Height = 16;
                texture.DepthOrArraySize = 1;
                texture.MipLevels = 1;
                texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                texture.SampleDesc.Count = 1;
                texture.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
                D3D12_RESOURCE_DESC buffer = texture;
                buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                buffer.Width = 256;
                buffer.Height = 1;
                buffer.Format = DXGI_FORMAT_UNKNOWN;
                buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                buffer.Flags = D3D12_RESOURCE_FLAG_NONE;
                ID3D12Resource* target = nullptr;
                ID3D12Resource* from = nullptr;
                ID3D12Resource* to = nullptr;
                if (device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
                                                    D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                                    IID_PPV_ARGS(&target)) != S_OK ||
                    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                    D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(&from)) != S_OK ||
                    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                    D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(&to)) != S_OK) {
                    ++failures;
                    break;
                }
                const auto view = rtv_heap->GetCPUDescriptorHandleForHeapStart();
                device->CreateRenderTargetView(target, nullptr, view);
                const float color[4] = {0.1f, 0.2f, 0.3f, 1.0f};
                list->ClearRenderTargetView(view, color, 0, nullptr);
                list->CopyBufferRegion(to, 0, from, 0, 256);
                if (list->Close() != S_OK) {
                    ++failures;
                }
                ID3D12CommandList* lists[] = {list};
                queue->ExecuteCommandLists(1, lists);
                ++signalled;
                if (queue->Signal(fence, signalled) != S_OK ||
                    fence->GetCompletedValue() < signalled) {
                    ++failures;
                }
                if (allocator->Reset() != S_OK || list->Reset(allocator, nullptr) != S_OK) {
                    ++failures;
                }
                to->Release();
                from->Release();
                target->Release();
            }
            list->Close();
            fence->Release();
            rtv_heap->Release();
            list->Release();
            allocator->Release();
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(failures == 0);
    queue->Release();
    device->Release();
}
