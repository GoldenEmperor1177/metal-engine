// Placed resources: data written through one buffer is read through another that occupies the same
// bytes of the heap, a neighbouring buffer is filled by the GPU without touching them, and textures
// placed in the same heap are rendered to and read back.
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

constexpr UINT kWords = 16384; // 64 KiB, one placement slot
constexpr UINT64 kBytes = UINT64{kWords} * 4;
constexpr UINT kSize = 64;
constexpr UINT kPitch = kSize * 4;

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

    D3D12_RESOURCE_DESC target_desc = {};
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = kSize;
    target_desc.Height = kSize;
    target_desc.DepthOrArraySize = 1;
    target_desc.MipLevels = 1;
    target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    target_desc.SampleDesc.Count = 1;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_RESOURCE_ALLOCATION_INFO info =
        device->GetResourceAllocationInfo(0, 1, &target_desc);
    if (info.SizeInBytes == 0 || info.SizeInBytes == UINT64_MAX ||
        info.SizeInBytes % info.Alignment != 0) {
        std::fprintf(stderr, "bad allocation info\n");
        return 1;
    }

    // The default heap: a buffer slot, a second one, then two textures.
    const UINT64 first_texture = 2 * kBytes;
    const UINT64 second_texture = first_texture + info.SizeInBytes;
    D3D12_HEAP_DESC heap_desc = {};
    heap_desc.SizeInBytes = second_texture + info.SizeInBytes;
    heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Heap* heap = nullptr;
    CHECK(device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    heap_desc.SizeInBytes = kBytes;
    heap_desc.Properties.Type = D3D12_HEAP_TYPE_UPLOAD;
    ID3D12Heap* upload_heap = nullptr;
    CHECK(device->CreateHeap(&heap_desc, IID_PPV_ARGS(&upload_heap)));

    auto place = [&](ID3D12Heap* into, UINT64 offset, const D3D12_RESOURCE_DESC& desc,
                     ID3D12Resource** out) {
        // An upload heap only holds resources that start readable; render targets start as such.
        const D3D12_RESOURCE_STATES state =
            into == upload_heap ? D3D12_RESOURCE_STATE_GENERIC_READ
            : (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0
                ? D3D12_RESOURCE_STATE_RENDER_TARGET
                : D3D12_RESOURCE_STATE_COMMON;
        return device->CreatePlacedResource(into, offset, &desc, state, nullptr, IID_PPV_ARGS(out));
    };
    ID3D12Resource* upload = nullptr;
    CHECK(place(upload_heap, 0, buffer_desc(kBytes, D3D12_RESOURCE_FLAG_NONE), &upload));
    ID3D12Resource* writer = nullptr;
    CHECK(place(heap, 0, buffer_desc(kBytes, D3D12_RESOURCE_FLAG_NONE), &writer));
    ID3D12Resource* reader = nullptr;
    CHECK(place(heap, 0, buffer_desc(kBytes, D3D12_RESOURCE_FLAG_NONE), &reader));
    ID3D12Resource* neighbour = nullptr;
    CHECK(place(heap, kBytes, buffer_desc(kBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                &neighbour));
    ID3D12Resource* textures[2] = {};
    CHECK(place(heap, first_texture, target_desc, &textures[0]));
    CHECK(place(heap, second_texture, target_desc, &textures[1]));

    void* mapped = nullptr;
    CHECK(upload->Map(0, nullptr, &mapped));
    for (UINT i = 0; i < kWords; ++i) {
        const uint32_t value = i * 2654435761U;
        std::memcpy(static_cast<unsigned char*>(mapped) + size_t{i} * 4, &value, 4);
    }
    upload->Unmap(0, nullptr);

    // Readback: the aliased data, the neighbour, then the two textures.
    D3D12_HEAP_PROPERTIES readback_properties = {};
    readback_properties.Type = D3D12_HEAP_TYPE_READBACK;
    const UINT64 pictures_at = 2 * kBytes;
    const UINT64 picture_bytes = UINT64{kPitch} * kSize;
    const D3D12_RESOURCE_DESC readback_desc =
        buffer_desc(pictures_at + 2 * picture_bytes, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_properties, D3D12_HEAP_FLAG_NONE,
                                          &readback_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    D3D12_DESCRIPTOR_HEAP_DESC views = {};
    views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    views.NumDescriptors = 1;
    views.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* uav_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&uav_heap)));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Format = DXGI_FORMAT_R32_TYPELESS;
    uav.Buffer.NumElements = kWords;
    uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    device->CreateUnorderedAccessView(neighbour, nullptr, &uav,
                                      uav_heap->GetCPUDescriptorHandleForHeapStart());
    views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    views.NumDescriptors = 2;
    views.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&rtv_heap)));
    const UINT rtv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));
    list->CopyBufferRegion(writer, 0, upload, 0, kBytes);
    auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                          D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        list->ResourceBarrier(1, &barrier);
    };
    transition(neighbour, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    D3D12_RESOURCE_BARRIER alias = {};
    alias.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    alias.Aliasing.pResourceBefore = writer;
    alias.Aliasing.pResourceAfter = reader;
    list->ResourceBarrier(1, &alias);
    const UINT pattern[4] = {0xA5A5A5A5, 0, 0, 0};
    ID3D12DescriptorHeap* heaps[] = {uav_heap};
    list->SetDescriptorHeaps(1, heaps);
    list->ClearUnorderedAccessViewUint(uav_heap->GetGPUDescriptorHandleForHeapStart(),
                                       uav_heap->GetCPUDescriptorHandleForHeapStart(), neighbour,
                                       pattern, 0, nullptr);
    transition(neighbour, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, reader, 0, kBytes);
    list->CopyBufferRegion(readback, kBytes, neighbour, 0, kBytes);
    const float colors[2][4] = {{1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}};
    for (UINT i = 0; i < 2; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += SIZE_T{i} * rtv_step;
        device->CreateRenderTargetView(textures[i], nullptr, rtv);
        list->ClearRenderTargetView(rtv, colors[i], 0, nullptr);
    }
    for (UINT i = 0; i < 2; ++i) {
        transition(textures[i], D3D12_RESOURCE_STATE_RENDER_TARGET,
                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION destination = {};
        destination.pResource = readback;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint.Offset = pictures_at + i * picture_bytes;
        destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, kSize, kSize, 1,
                                                 kPitch};
        D3D12_TEXTURE_COPY_LOCATION source = {};
        source.pResource = textures[i];
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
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
    UINT wrong_words = 0;
    for (UINT i = 0; i < kWords; ++i) {
        uint32_t aliased;
        uint32_t beside;
        std::memcpy(&aliased, bytes + size_t{i} * 4, 4);
        std::memcpy(&beside, bytes + kBytes + size_t{i} * 4, 4);
        wrong_words += aliased == i * 2654435761U ? 0 : 1;
        wrong_words += beside == 0xA5A5A5A5 ? 0 : 1;
    }
    UINT wrong_pixels = 0;
    for (UINT i = 0; i < 2; ++i) {
        for (UINT pixel = 0; pixel < kSize * kSize; ++pixel) {
            const unsigned char* p = bytes + pictures_at + i * picture_bytes + size_t{pixel} * 4;
            const bool right = p[0] == (i == 0 ? 255 : 0) && p[1] == (i == 1 ? 255 : 0) &&
                               p[2] == 0 && p[3] == 255;
            wrong_pixels += right ? 0 : 1;
        }
    }
    std::printf("placed: %u of %u words and %u of %u pixels wrong\n", wrong_words, 2 * kWords,
                wrong_pixels, 2 * kSize * kSize);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    rtv_heap->Release();
    uav_heap->Release();
    readback->Release();
    textures[1]->Release();
    textures[0]->Release();
    neighbour->Release();
    reader->Release();
    writer->Release();
    upload->Release();
    upload_heap->Release();
    heap->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong_words == 0 && wrong_pixels == 0 ? 0 : 1;
}
