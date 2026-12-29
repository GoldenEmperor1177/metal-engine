// Clears unordered access views with ClearUnorderedAccessViewUint and Float, reads the results back
// and checks every byte: raw and typed buffers, a whole texture, a rectangle of one, and single
// mip levels and layers of an array texture.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cstdint>
#include <cstdio>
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

D3D12_RESOURCE_DESC buffer_desc(UINT64 size, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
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
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    // Resources: a buffer for the raw and typed clears, an RGBA8 texture, and a two-layer
    // two-mip R32_UINT texture. One readback buffer holds all the copies.
    ID3D12Resource* buffer = nullptr;
    const D3D12_RESOURCE_DESC uav_buffer_desc =
        buffer_desc(512, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &uav_buffer_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&buffer)));
    D3D12_RESOURCE_DESC texture_desc = {};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = 64;
    texture_desc.Height = 64;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* color = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&color)));
    D3D12_RESOURCE_DESC array_desc = texture_desc;
    array_desc.Width = 32;
    array_desc.Height = 32;
    array_desc.DepthOrArraySize = 2;
    array_desc.MipLevels = 2;
    array_desc.Format = DXGI_FORMAT_R32_UINT;
    ID3D12Resource* array = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &array_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&array)));

    // Readback layout: buffer 512 bytes at 0, color 64 rows of 256 at 512, then two 16 by 16
    // layers of the array's mip 1, 256 bytes a row.
    const UINT64 color_at = 512;
    const UINT64 row = 256;
    const UINT64 layer_at[2] = {color_at + UINT64{64} * row,
                                color_at + UINT64{64} * row + UINT64{16} * row};
    const UINT64 total = layer_at[1] + UINT64{16} * row;
    ID3D12Resource* readback = nullptr;
    const D3D12_RESOURCE_DESC readback_desc = buffer_desc(total, D3D12_RESOURCE_FLAG_NONE);
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.NumDescriptors = 6;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = [&](UINT i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T{i} * step;
        return h;
    };
    auto gpu = [&](UINT i) {
        D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64{i} * step;
        return h;
    };
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);

    // 0: the first 256 bytes of the buffer as raw dwords. 1: the rest as 16 R32G32B32A32_UINT
    // texels.
    D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
    view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    view.Format = DXGI_FORMAT_R32_TYPELESS;
    view.Buffer.NumElements = 64;
    view.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    device->CreateUnorderedAccessView(buffer, nullptr, &view, cpu(0));
    view.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    view.Buffer.FirstElement = 16;
    view.Buffer.NumElements = 16;
    view.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
    device->CreateUnorderedAccessView(buffer, nullptr, &view, cpu(1));
    // 2: the RGBA8 texture. 3, 4: mip 1 of layers 0 and 1 of the array.
    D3D12_UNORDERED_ACCESS_VIEW_DESC texture_view = {};
    texture_view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(color, nullptr, &texture_view, cpu(2));
    D3D12_UNORDERED_ACCESS_VIEW_DESC layer_view = {};
    layer_view.Format = DXGI_FORMAT_R32_UINT;
    layer_view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    layer_view.Texture2DArray.MipSlice = 1;
    layer_view.Texture2DArray.ArraySize = 1;
    layer_view.Texture2DArray.FirstArraySlice = 0;
    device->CreateUnorderedAccessView(array, nullptr, &layer_view, cpu(3));
    layer_view.Texture2DArray.FirstArraySlice = 1;
    device->CreateUnorderedAccessView(array, nullptr, &layer_view, cpu(4));

    const UINT raw_value[4] = {0xDEADBEEF, 1, 2, 3};
    list->ClearUnorderedAccessViewUint(gpu(0), cpu(0), buffer, raw_value, 0, nullptr);
    const UINT typed_value[4] = {11, 22, 33, 44};
    list->ClearUnorderedAccessViewUint(gpu(1), cpu(1), buffer, typed_value, 0, nullptr);
    const FLOAT blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    list->ClearUnorderedAccessViewFloat(gpu(2), cpu(2), color, blue, 0, nullptr);
    const FLOAT orange[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    const D3D12_RECT rects[2] = {{8, 8, 24, 16}, {40, 50, 64, 64}};
    list->ClearUnorderedAccessViewFloat(gpu(2), cpu(2), color, orange, 2, rects);
    const UINT seven[4] = {7, 0, 0, 0};
    list->ClearUnorderedAccessViewUint(gpu(3), cpu(3), array, seven, 0, nullptr);
    const UINT nine[4] = {9, 0, 0, 0};
    list->ClearUnorderedAccessViewUint(gpu(4), cpu(4), array, nine, 0, nullptr);

    list->CopyBufferRegion(readback, 0, buffer, 0, 512);
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = readback;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    destination.PlacedFootprint.Offset = color_at;
    destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256};
    source.pResource = color;
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    source.pResource = array;
    for (UINT layer = 0; layer < 2; ++layer) {
        destination.PlacedFootprint.Offset = layer_at[layer];
        destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, 16, 16, 1, 256};
        source.SubresourceIndex = layer * 2 + 1; // mip 1 of this layer
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    }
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
    UINT wrong = 0;
    UINT checked = 0;
    auto word = [&](UINT64 offset) {
        uint32_t v;
        std::memcpy(&v, bytes + offset, 4);
        return v;
    };
    // Dwords 0 to 63 are raw (the first value everywhere); dwords 64 to 127 are 16 texels.
    for (UINT i = 0; i < 64; ++i, ++checked) {
        wrong += word(UINT64{i} * 4) == 0xDEADBEEF ? 0 : 1;
    }
    for (UINT i = 0; i < 64; ++i, ++checked) {
        wrong += word(256 + UINT64{i} * 4) == typed_value[i % 4] ? 0 : 1;
    }
    for (UINT y = 0; y < 64; ++y) {
        for (UINT x = 0; x < 64; ++x, ++checked) {
            const unsigned char* p = bytes + color_at + UINT64{y} * row + UINT64{x} * 4;
            const bool in_orange = (x >= 8 && x < 24 && y >= 8 && y < 16) || (x >= 40 && y >= 50);
            const bool right = in_orange ? (p[0] == 255 && p[1] == 0 && p[2] == 0 && p[3] == 255)
                                         : (p[0] == 0 && p[1] == 0 && p[2] == 255 && p[3] == 255);
            wrong += right ? 0 : 1;
        }
    }
    for (UINT layer = 0; layer < 2; ++layer) {
        for (UINT y = 0; y < 16; ++y) {
            for (UINT x = 0; x < 16; ++x, ++checked) {
                wrong += word(layer_at[layer] + UINT64{y} * row + UINT64{x} * 4) ==
                                 (layer == 0 ? 7U : 9U)
                             ? 0
                             : 1;
            }
        }
    }
    std::printf("uavclear: %u of %u values wrong\n", wrong, checked);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    heap->Release();
    readback->Release();
    array->Release();
    color->Release();
    buffer->Release();
    list->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
