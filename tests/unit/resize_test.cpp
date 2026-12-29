#include <dxgi1_4.h>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_resize_buffers() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)) == S_OK);
    DXGI_SWAP_CHAIN_DESC1 sc{};
    sc.Width = 64;
    sc.Height = 32;
    sc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc.SampleDesc.Count = 1;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.BufferCount = 2;
    sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1* chain1 = nullptr;
    CHECK(factory->CreateSwapChainForHwnd(queue, 5, &sc, nullptr, nullptr, &chain1) == S_OK);
    IDXGISwapChain3* chain = nullptr;
    CHECK(chain1->QueryInterface(IID_PPV_ARGS(&chain)) == S_OK);
    CHECK(chain1->Release() == 1);

    // While the application holds a buffer, resizing is refused and nothing changes.
    ID3D12Resource* held = nullptr;
    CHECK(chain->GetBuffer(0, IID_PPV_ARGS(&held)) == S_OK);
    CHECK(chain->ResizeBuffers(0, 128, 96, DXGI_FORMAT_UNKNOWN, 0) == DXGI_ERROR_INVALID_CALL);
    CHECK(held->GetDesc().Width == 64);
    CHECK(held->Release() == 1);

    // Invalid counts and formats are refused.
    CHECK(chain->ResizeBuffers(1, 128, 96, DXGI_FORMAT_UNKNOWN, 0) == DXGI_ERROR_INVALID_CALL);
    CHECK(chain->ResizeBuffers(99, 128, 96, DXGI_FORMAT_UNKNOWN, 0) == DXGI_ERROR_INVALID_CALL);
    CHECK(chain->ResizeBuffers(0, 128, 96, DXGI_FORMAT_D32_FLOAT, 0) == DXGI_ERROR_INVALID_CALL);

    // A new size keeps the count and format.
    CHECK(chain->ResizeBuffers(0, 128, 96, DXGI_FORMAT_UNKNOWN, 0) == S_OK);
    DXGI_SWAP_CHAIN_DESC1 now{};
    CHECK(chain->GetDesc1(&now) == S_OK);
    CHECK(now.Width == 128 && now.Height == 96 && now.BufferCount == 2 &&
          now.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D12Resource* buffer = nullptr;
    CHECK(chain->GetBuffer(1, IID_PPV_ARGS(&buffer)) == S_OK);
    CHECK(buffer->GetDesc().Width == 128 && buffer->GetDesc().Height == 96);
    CHECK(buffer->Release() == 1);

    // A new count and format.
    CHECK(chain->ResizeBuffers(3, 32, 32, DXGI_FORMAT_B8G8R8A8_UNORM, 0) == S_OK);
    CHECK(chain->GetDesc1(&now) == S_OK);
    CHECK(now.BufferCount == 3 && now.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
    CHECK(chain->GetBuffer(2, IID_PPV_ARGS(&buffer)) == S_OK);
    CHECK(buffer->GetDesc().Format == DXGI_FORMAT_B8G8R8A8_UNORM);
    CHECK(buffer->Release() == 1);
    CHECK(chain->GetCurrentBackBufferIndex() == 0);

    // ResizeBuffers1 takes the queue the chain was made with, and no other.
    IUnknown* queues[3] = {queue, queue, queue};
    CHECK(chain->ResizeBuffers1(0, 64, 64, DXGI_FORMAT_UNKNOWN, 0, nullptr, queues) == S_OK);
    IUnknown* wrong[3] = {queue, device, queue};
    CHECK(chain->ResizeBuffers1(0, 64, 64, DXGI_FORMAT_UNKNOWN, 0, nullptr, wrong) ==
          DXGI_ERROR_INVALID_CALL);

    CHECK(chain->Release() == 0);
    CHECK(factory->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
