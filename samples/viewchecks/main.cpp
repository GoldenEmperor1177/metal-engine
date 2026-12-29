// Two render target view checks: an sRGB view of a typeless texture, and a multisampled texture
// array (two slices of four samples) cleared slice by slice and resolved.
#include <d3d12.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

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

constexpr UINT kSize = 4;
constexpr UINT kPitch = 256;

D3D12_RESOURCE_DESC texture_desc(DXGI_FORMAT format, UINT slices, UINT samples) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = kSize;
    d.Height = kSize;
    d.DepthOrArraySize = static_cast<UINT16>(slices);
    d.MipLevels = 1;
    d.Format = format;
    d.SampleDesc.Count = samples;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    return d;
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    // The three textures: typeless (read through an sRGB view), the multisampled array, and the
    // array it resolves into.
    const D3D12_RESOURCE_DESC typeless_desc = texture_desc(DXGI_FORMAT_R8G8B8A8_TYPELESS, 1, 1);
    const D3D12_RESOURCE_DESC multi_desc = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 2, 4);
    const D3D12_RESOURCE_DESC resolved_desc = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 2, 1);
    ID3D12Resource* typeless = nullptr;
    ID3D12Resource* multi = nullptr;
    ID3D12Resource* resolved = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &typeless_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&typeless)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &multi_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&multi)));
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &resolved_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&resolved)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 3;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)));
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_srgb = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_all = rtv_srgb;
    rtv_all.ptr += step;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_second = rtv_all;
    rtv_second.ptr += step;
    D3D12_RENDER_TARGET_VIEW_DESC view = {};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    device->CreateRenderTargetView(typeless, &view, rtv_srgb);
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY;
    view.Texture2DMSArray.FirstArraySlice = 0;
    view.Texture2DMSArray.ArraySize = 2;
    device->CreateRenderTargetView(multi, &view, rtv_all);
    view.Texture2DMSArray.FirstArraySlice = 1;
    view.Texture2DMSArray.ArraySize = 1;
    device->CreateRenderTargetView(multi, &view, rtv_second);

    D3D12_RESOURCE_DESC readback_desc = {};
    readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    readback_desc.Width = UINT64{kPitch} * kSize * 3;
    readback_desc.Height = 1;
    readback_desc.DepthOrArraySize = 1;
    readback_desc.MipLevels = 1;
    readback_desc.SampleDesc.Count = 1;
    readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));
    const float half[4] = {0.5F, 0.5F, 0.5F, 1.0F};
    const float red[4] = {1, 0, 0, 1};
    const float green[4] = {0, 1, 0, 1};
    list->ClearRenderTargetView(rtv_srgb, half, 0, nullptr);
    list->ClearRenderTargetView(rtv_all, red, 0, nullptr);
    list->ClearRenderTargetView(rtv_second, green, 0, nullptr);
    list->ResolveSubresource(resolved, 0, multi, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    list->ResolveSubresource(resolved, 1, multi, 1, DXGI_FORMAT_R8G8B8A8_UNORM);
    auto to_copy = [&](ID3D12Resource* resource) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
    };
    to_copy(typeless);
    to_copy(resolved);
    auto copy = [&](ID3D12Resource* source, UINT subresource, UINT64 offset) {
        D3D12_TEXTURE_COPY_LOCATION to = {};
        to.pResource = readback;
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint.Offset = offset;
        to.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1, kPitch};
        D3D12_TEXTURE_COPY_LOCATION from = {};
        from.pResource = source;
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = subresource;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    };
    copy(typeless, 0, 0);
    copy(resolved, 0, UINT64{kPitch} * kSize);
    copy(resolved, 1, UINT64{kPitch} * kSize * 2);
    CHECK(list->Close());
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    CHECK(queue->Signal(fence, 1));
    if (fence->GetCompletedValue() < 1) {
        CHECK(fence->SetEventOnCompletion(1, fence_event));
        ME_WaitForSingleObject(fence_event, ME_INFINITE);
    }

    const unsigned char* bytes = nullptr;
    CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&bytes))));
    unsigned wrong = 0;
    auto expect = [&](const char* name, UINT picture, int r, int g, int b, int tolerance) {
        for (UINT y = 0; y < kSize; ++y) {
            for (UINT x = 0; x < kSize; ++x) {
                const unsigned char* p =
                    bytes + size_t{picture} * kPitch * kSize + size_t{y} * kPitch + size_t{x} * 4;
                if (std::abs(p[0] - r) > tolerance || std::abs(p[1] - g) > tolerance ||
                    std::abs(p[2] - b) > tolerance || p[3] != 255) {
                    std::printf("viewchecks: %s (%u, %u) is %u %u %u %u\n", name, x, y, p[0], p[1],
                                p[2], p[3]);
                    ++wrong;
                    return;
                }
            }
        }
    };
    // Half grey written through an sRGB view is stored as 188 (0.7354 of 255).
    expect("sRGB view of a typeless texture", 0, 188, 188, 188, 1);
    expect("multisampled array slice 0", 1, 255, 0, 0, 0);
    expect("multisampled array slice 1", 2, 0, 255, 0, 0);
    std::printf("viewchecks: %u pictures wrong\n", wrong);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    readback->Release();
    rtv_heap->Release();
    resolved->Release();
    multi->Release();
    typeless->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
