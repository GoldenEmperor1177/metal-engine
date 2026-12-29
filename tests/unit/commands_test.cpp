#include <dxgi1_4.h>
#include <metal_engine.h>

#include <memory>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_commands() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device,
                            reinterpret_cast<void**>(&device)) == S_OK);

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_ID3D12CommandQueue,
                                     reinterpret_cast<void**>(&queue)) == S_OK);
    CHECK(queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT);
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): an invalid type on purpose
    queue_desc.Type = static_cast<D3D12_COMMAND_LIST_TYPE>(42);
    ID3D12CommandQueue* bad_queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_ID3D12CommandQueue,
                                     reinterpret_cast<void**>(&bad_queue)) == E_INVALIDARG);

    ID3D12Pageable* pageable = nullptr;
    CHECK(queue->QueryInterface(IID_ID3D12Pageable, reinterpret_cast<void**>(&pageable)) == S_OK);
    CHECK(pageable->Release() == 1);

    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_IDXGIFactory4, reinterpret_cast<void**>(&factory)) == S_OK);

    DXGI_SWAP_CHAIN_DESC1 sc{};
    sc.Width = 64;
    sc.Height = 32;
    sc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc.SampleDesc.Count = 1;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.BufferCount = 2;
    sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    IDXGISwapChain1* chain1 = nullptr;
    CHECK(factory->CreateSwapChainForHwnd(device, 5, &sc, nullptr, nullptr, &chain1) ==
          DXGI_ERROR_INVALID_CALL);
    sc.BufferCount = 1;
    CHECK(factory->CreateSwapChainForHwnd(queue, 5, &sc, nullptr, nullptr, &chain1) ==
          DXGI_ERROR_INVALID_CALL);
    sc.BufferCount = 2;
    sc.SampleDesc.Count = 4;
    CHECK(factory->CreateSwapChainForHwnd(queue, 5, &sc, nullptr, nullptr, &chain1) ==
          DXGI_ERROR_INVALID_CALL);
    sc.SampleDesc.Count = 1;
    CHECK(factory->CreateSwapChainForHwnd(queue, 0, &sc, nullptr, nullptr, &chain1) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(factory->CreateSwapChainForHwnd(queue, 5, &sc, nullptr, nullptr, &chain1) == S_OK);

    IDXGISwapChain3* chain = nullptr;
    CHECK(chain1->QueryInterface(IID_IDXGISwapChain3, reinterpret_cast<void**>(&chain)) == S_OK);
    CHECK(chain1->Release() == 1);
    CHECK(chain->GetCurrentBackBufferIndex() == 0);

    ID3D12Resource* buffers[2] = {};
    for (UINT i = 0; i < 2; ++i) {
        CHECK(chain->GetBuffer(i, IID_ID3D12Resource, reinterpret_cast<void**>(&buffers[i])) ==
              S_OK);
    }
    CHECK(buffers[0]->GetDesc().Width == 64 && buffers[0]->GetDesc().Height == 32);
    ID3D12Resource* none = nullptr;
    CHECK(chain->GetBuffer(2, IID_ID3D12Resource, reinterpret_cast<void**>(&none)) ==
          DXGI_ERROR_INVALID_CALL);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 2;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_ID3D12DescriptorHeap,
                                       reinterpret_cast<void**>(&heap)) == S_OK);
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    CHECK(step > 0);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < 2; ++i) {
        device->CreateRenderTargetView(buffers[i], nullptr, rtv);
        rtv.ptr += step;
    }
    rtv.ptr -= step;

    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_ID3D12CommandAllocator,
                                         reinterpret_cast<void**>(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, allocator, nullptr,
                                    IID_ID3D12GraphicsCommandList,
                                    reinterpret_cast<void**>(&list)) == E_INVALIDARG);
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_ID3D12GraphicsCommandList,
                                    reinterpret_cast<void**>(&list)) == S_OK);

    ID3D12CommandList* base = nullptr;
    CHECK(list->QueryInterface(IID_ID3D12CommandList, reinterpret_cast<void**>(&base)) == S_OK);
    CHECK(base->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT);
    CHECK(base->Release() == 1);
    ID3D12Pageable* not_pageable = nullptr;
    CHECK(list->QueryInterface(IID_ID3D12Pageable, reinterpret_cast<void**>(&not_pageable)) ==
          E_NOINTERFACE);

    const FLOAT color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    list->ClearRenderTargetView(rtv, color, 0, nullptr);

    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    CHECK(fake_log().executed.empty());

    CHECK(list->Close() == S_OK);
    CHECK(list->Close() == E_FAIL);
    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    CHECK(fake_log().executed.size() == 1);
    const auto& commands = fake_log().executed[0]->commands;
    CHECK(commands.size() == 1);
    const auto& clear = std::get<me::backend::ClearTarget>(commands[0]);
    CHECK(clear.color[1] == 0.5f);

    CHECK(list->Reset(allocator, nullptr) == S_OK);
    CHECK(list->Reset(allocator, nullptr) == E_FAIL);
    // Drawing or dispatching nothing is allowed and records nothing; anything else is recorded.
    list->DrawInstanced(0, 1, 0, 0);
    list->DrawInstanced(3, 0, 0, 0);
    list->DrawIndexedInstanced(0, 1, 0, 0, 0);
    list->DrawIndexedInstanced(3, 0, 0, 0, 0);
    list->Dispatch(0, 1, 1);
    list->Dispatch(1, 0, 1);
    list->Dispatch(1, 1, 0);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    CHECK(fake_log().executed.back()->commands.size() == 1);
    fake_log().executed.pop_back();

    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence,
                              reinterpret_cast<void**>(&fence)) == S_OK);
    CHECK(queue->Signal(fence, 1) == S_OK);
    CHECK(fence->GetCompletedValue() == 1);
    CHECK(queue->Signal(reinterpret_cast<ID3D12Fence*>(allocator), 2) == E_INVALIDARG);

    HANDLE done = ME_CreateEvent(FALSE, FALSE);
    CHECK(fence->SetEventOnCompletion(1, done) == S_OK);
    CHECK(ME_WaitForSingleObject(done, 0) == ME_WAIT_OBJECT_0);
    CHECK(fence->SetEventOnCompletion(5, done) == S_OK);
    CHECK(ME_WaitForSingleObject(done, 0) == ME_WAIT_TIMEOUT);
    CHECK(fence->Signal(5) == S_OK);
    CHECK(ME_WaitForSingleObject(done, 0) == ME_WAIT_OBJECT_0);
    CHECK(fence->SetEventOnCompletion(5, nullptr) == S_OK);
    CHECK(ME_CloseHandle(done) == TRUE);
    // A handle may be closed while its fence is still to finish.
    HANDLE closed = ME_CreateEvent(FALSE, FALSE);
    CHECK(fence->SetEventOnCompletion(9, closed) == S_OK);
    CHECK(ME_CloseHandle(closed) == TRUE);
    CHECK(fence->Signal(9) == S_OK);

    CHECK(chain->Present(1, 0) == S_OK);
    CHECK(fake_log().presents == 1);
    CHECK(chain->GetCurrentBackBufferIndex() == 1);
    CHECK(chain->Present(1, DXGI_PRESENT_TEST) == S_OK);
    CHECK(fake_log().presents == 1);
    CHECK(chain->Present(1, 0) == S_OK);
    CHECK(chain->GetCurrentBackBufferIndex() == 0);
    UINT count = 0;
    CHECK(chain->GetLastPresentCount(&count) == S_OK && count == 2);
    CHECK(ME_SaveBackBufferPNG(chain, "unused.png") == S_OK);

    ID3D12Device* from_chain = nullptr;
    CHECK(chain->GetDevice(IID_ID3D12Device, reinterpret_cast<void**>(&from_chain)) == S_OK);
    CHECK(from_chain == device);
    from_chain->Release();

    for (auto* b : buffers) {
        CHECK(b->Release() == 1);
    }
    CHECK(fence->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(chain->Release() == 0);
    CHECK(factory->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
