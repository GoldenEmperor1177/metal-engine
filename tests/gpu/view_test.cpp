// A swap chain on a macOS view: frames are presented into its layer, and ResizeBuffers with no
// size takes the view's, as it takes the window's on Windows.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdio>

#include "view_helper.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

int main() {
    void* view = me_test_create_view(64, 32);
    const HWND window = ME_RegisterNativeView(view);
    CHECK(window != 0);
    CHECK(me_test_view_has_metal_layer(view));

    IDXGIFactory4* factory = nullptr;
    CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
    ID3D12Device* device = nullptr;
    CHECK(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(SUCCEEDED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))));

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1* chain = nullptr;
    CHECK(
        SUCCEEDED(factory->CreateSwapChainForHwnd(queue, window, &desc, nullptr, nullptr, &chain)));
    CHECK(SUCCEEDED(chain->GetDesc1(&desc)));
    // The buffers are in pixels and the view's size in points: two pixels each on a Retina screen.
    const unsigned int scale = me_test_view_scale(view);
    CHECK(desc.Width == 64 * scale && desc.Height == 32 * scale);
    for (int frame = 0; frame < 5; ++frame) {
        CHECK(SUCCEEDED(chain->Present(1, 0)));
    }

    me_test_resize_view(view, 100, 50);
    CHECK(SUCCEEDED(chain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0)));
    CHECK(SUCCEEDED(chain->GetDesc1(&desc)));
    std::printf("after resizing the view: %u by %u\n", desc.Width, desc.Height);
    CHECK(desc.Width == 100 * scale && desc.Height == 50 * scale);
    for (int frame = 0; frame < 3; ++frame) {
        CHECK(SUCCEEDED(chain->Present(1, 0)));
    }

    chain->Release();
    queue->Release();
    device->Release();
    factory->Release();
    ME_ReleaseWindow(window);
    me_test_release_view(view);
    std::printf("view: ok\n");
    return 0;
}
