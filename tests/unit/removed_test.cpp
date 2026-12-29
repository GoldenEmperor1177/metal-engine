#include <dxgi1_4.h>

#include <memory>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_device_removed() {
    auto gpu = std::make_shared<FakeGpu>("fake", 1);
    fake_gpus().assign({gpu});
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
    IDXGISwapChain1* chain = nullptr;
    CHECK(factory->CreateSwapChainForHwnd(queue, 5, &sc, nullptr, nullptr, &chain) == S_OK);

    // A working GPU reports nothing and shows frames.
    CHECK(device->GetDeviceRemovedReason() == S_OK);
    CHECK(chain->Present(0, 0) == S_OK);

    // After a failure the reason is the DXGI error, it stays, and nothing more is shown.
    constexpr HRESULT kHung = static_cast<HRESULT>(0x887A0006);
    gpu->removed = static_cast<uint32_t>(kHung);
    CHECK(device->GetDeviceRemovedReason() == kHung);
    CHECK(device->GetDeviceRemovedReason() == kHung);
    CHECK(chain->Present(0, 0) == kHung);
    CHECK(chain->Present(0, DXGI_PRESENT_TEST) == S_OK);

    chain->Release();
    factory->Release();
    queue->Release();
    device->Release();
}
