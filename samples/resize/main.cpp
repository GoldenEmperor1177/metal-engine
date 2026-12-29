// Resizes a swap chain twice (a new size, then a new size, count and format), renders to the new
// back buffers and reads a pixel back each time to prove the new buffers are the ones in use.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdio>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    HWND window = ME_CreateOffscreenWindow(256, 128);
    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));

    DXGI_SWAP_CHAIN_DESC1 chain_desc = {};
    chain_desc.Width = 256;
    chain_desc.Height = 128;
    chain_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    chain_desc.SampleDesc.Count = 1;
    chain_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    chain_desc.BufferCount = 2;
    chain_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain1* chain1 = nullptr;
    CHECK(factory->CreateSwapChainForHwnd(queue, window, &chain_desc, nullptr, nullptr, &chain1));
    IDXGISwapChain3* chain = nullptr;
    CHECK(chain1->QueryInterface(IID_PPV_ARGS(&chain)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 1;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));
    CHECK(list->Close());
    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    UINT64 fence_value = 0;

    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC readback_desc = {};
    readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    readback_desc.Width = UINT64{1536} * 192;
    readback_desc.Height = 1;
    readback_desc.DepthOrArraySize = 1;
    readback_desc.MipLevels = 1;
    readback_desc.SampleDesc.Count = 1;
    readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    // Draws one color into the current back buffer, copies its top left corner out, presents.
    // Returns false when the size, count or color seen is not what was asked for.
    auto frame = [&](UINT width, UINT height, UINT count, DXGI_FORMAT format,
                     const float (&color)[4], const unsigned char (&expected)[4]) {
        DXGI_SWAP_CHAIN_DESC1 now = {};
        if (FAILED(chain->GetDesc1(&now)) || now.Width != width || now.Height != height ||
            now.BufferCount != count || now.Format != format) {
            std::fprintf(stderr, "swap chain description is wrong after resizing\n");
            return false;
        }
        const UINT index = chain->GetCurrentBackBufferIndex();
        ID3D12Resource* target = nullptr;
        if (FAILED(chain->GetBuffer(index, IID_PPV_ARGS(&target)))) {
            return false;
        }
        const D3D12_RESOURCE_DESC target_desc = target->GetDesc();
        if (target_desc.Width != width || target_desc.Height != height ||
            target_desc.Format != format) {
            std::fprintf(stderr, "back buffer description is wrong after resizing\n");
            target->Release();
            return false;
        }
        device->CreateRenderTargetView(target, nullptr, heap->GetCPUDescriptorHandleForHeapStart());
        if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator, nullptr))) {
            target->Release();
            return false;
        }
        list->ClearRenderTargetView(heap->GetCPUDescriptorHandleForHeapStart(), color, 0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION destination = {};
        destination.pResource = readback;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        const UINT pitch = (width * 4 + 255) / 256 * 256;
        destination.PlacedFootprint.Footprint = {format, width, height, 1, pitch};
        D3D12_TEXTURE_COPY_LOCATION source = {};
        source.pResource = target;
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        const bool closed = SUCCEEDED(list->Close());
        ID3D12CommandList* lists[] = {list};
        if (closed) {
            queue->ExecuteCommandLists(1, lists);
        }
        const UINT64 value = ++fence_value;
        if (!closed || FAILED(queue->Signal(fence, value))) {
            target->Release();
            return false;
        }
        if (fence->GetCompletedValue() < value) {
            fence->SetEventOnCompletion(value, fence_event);
            ME_WaitForSingleObject(fence_event, ME_INFINITE);
        }
        const unsigned char* pixels = nullptr;
        bool right = false;
        if (SUCCEEDED(readback->Map(
                0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&pixels))))) {
            right = true;
            const UINT64 last = UINT64{height - 1} * pitch + UINT64{width - 1} * 4;
            for (UINT i = 0; i < 4; ++i) {
                right = right && pixels[i] == expected[i] && pixels[last + i] == expected[i];
            }
            readback->Unmap(0, nullptr);
        }
        target->Release();
        chain->Present(0, 0);
        return right;
    };

    const float red[4] = {1, 0, 0, 1};
    const unsigned char red_bytes[4] = {255, 0, 0, 255};
    const float green[4] = {0, 1, 0, 1};
    const unsigned char green_bytes[4] = {0, 255, 0, 255};
    const unsigned char green_bgra[4] = {0, 255, 0, 255};
    const unsigned char red_bgra[4] = {0, 0, 255, 255};
    UINT wrong = 0;
    wrong += frame(256, 128, 2, DXGI_FORMAT_R8G8B8A8_UNORM, red, red_bytes) ? 0 : 1;
    CHECK(chain->ResizeBuffers(0, 384, 192, DXGI_FORMAT_UNKNOWN, 0));
    wrong += frame(384, 192, 2, DXGI_FORMAT_R8G8B8A8_UNORM, green, green_bytes) ? 0 : 1;
    CHECK(chain->ResizeBuffers(3, 320, 160, DXGI_FORMAT_B8G8R8A8_UNORM, 0));
    wrong += frame(320, 160, 3, DXGI_FORMAT_B8G8R8A8_UNORM, green, green_bgra) ? 0 : 1;
    wrong += frame(320, 160, 3, DXGI_FORMAT_B8G8R8A8_UNORM, red, red_bgra) ? 0 : 1;
    std::printf("resize: %u of 4 frames wrong\n", wrong);

    ME_CloseHandle(fence_event);
    fence->Release();
    readback->Release();
    list->Release();
    allocator->Release();
    heap->Release();
    chain->Release();
    chain1->Release();
    queue->Release();
    device->Release();
    factory->Release();
    return wrong == 0 ? 0 : 1;
}
