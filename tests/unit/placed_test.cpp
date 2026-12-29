#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_placed_resources() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    constexpr UINT64 kSlot = 65536;
    constexpr UINT64 kBig = UINT64{4} * 1024 * 1024;

    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = 100;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_RESOURCE_DESC texture{};
    texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture.Width = 256;
    texture.Height = 128; // 128 KiB in the fake GPU
    texture.DepthOrArraySize = 1;
    texture.MipLevels = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.SampleDesc.Count = 1;

    // Allocation sizes are whole 64 KiB slots; several resources add up with their alignments.
    auto info = device->GetResourceAllocationInfo(0, 1, &buffer);
    CHECK(info.SizeInBytes == kSlot && info.Alignment == kSlot);
    info = device->GetResourceAllocationInfo(0, 1, &texture);
    CHECK(info.SizeInBytes == 2 * kSlot);
    D3D12_RESOURCE_DESC multisampled = texture;
    multisampled.SampleDesc.Count = 4;
    const uint32_t target_flag = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    std::memcpy(&multisampled.Flags, &target_flag, sizeof target_flag);
    info = device->GetResourceAllocationInfo(0, 1, &multisampled);
    CHECK(info.SizeInBytes == kBig && info.Alignment == kBig);
    const D3D12_RESOURCE_DESC both[2] = {buffer, multisampled};
    info = device->GetResourceAllocationInfo(0, 2, both);
    CHECK(info.SizeInBytes == 2 * kBig && info.Alignment == kBig);
    D3D12_RESOURCE_DESC bad = buffer;
    bad.Width = 0;
    CHECK(device->GetResourceAllocationInfo(0, 1, &bad).SizeInBytes == UINT64_MAX);

    D3D12_HEAP_DESC desc{};
    desc.SizeInBytes = 4 * kSlot;
    desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Heap* heap = nullptr;
    CHECK(device->CreateHeap(&desc, IID_PPV_ARGS(&heap)) == S_OK);
    CHECK(heap->GetDesc().SizeInBytes == 4 * kSlot);
    ID3D12Heap* refused = nullptr;
    D3D12_HEAP_DESC wrong = desc;
    wrong.SizeInBytes = 0;
    CHECK(device->CreateHeap(&wrong, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    wrong = desc;
    wrong.Alignment = 100;
    CHECK(device->CreateHeap(&wrong, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    wrong = desc;
    wrong.Properties.Type = D3D12_HEAP_TYPE_CUSTOM;
    CHECK(device->CreateHeap(&wrong, IID_PPV_ARGS(&refused)) == E_NOTIMPL);
    CHECK(refused == nullptr);

    auto place = [&](ID3D12Heap* into, UINT64 offset, const D3D12_RESOURCE_DESC& d,
                     ID3D12Resource** out) {
        return device->CreatePlacedResource(into, offset, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(out));
    };
    ID3D12Resource* placed_buffer = nullptr;
    CHECK(place(heap, kSlot, buffer, &placed_buffer) == S_OK);
    CHECK(fake_log().placements.back() == kSlot);
    CHECK(placed_buffer->GetGPUVirtualAddress() != 0 && placed_buffer->GetDesc().Width == 100);
    ID3D12Resource* placed_texture = nullptr;
    CHECK(place(heap, 2 * kSlot, texture, &placed_texture) == S_OK);
    CHECK(fake_log().placements.back() == 2 * kSlot &&
          placed_texture->GetDesc().Format == DXGI_FORMAT_R8G8B8A8_UNORM);

    // Refused: misaligned, past the end (including an offset that would overflow), no heap.
    ID3D12Resource* none = nullptr;
    CHECK(place(heap, 100, buffer, &none) == E_INVALIDARG);
    CHECK(place(heap, 4 * kSlot, buffer, &none) == E_INVALIDARG);
    CHECK(place(heap, 3 * kSlot, texture, &none) == E_INVALIDARG);
    CHECK(place(heap, UINT64_MAX - kSlot + 1, buffer, &none) == E_INVALIDARG);
    CHECK(place(nullptr, 0, buffer, &none) == E_INVALIDARG);
    CHECK(place(heap, 0, bad, &none) == E_INVALIDARG);

    // A heap refuses the kinds its flags deny, and an upload heap holds buffers only.
    wrong = desc;
    const uint32_t deny = D3D12_HEAP_FLAG_DENY_BUFFERS;
    std::memcpy(&wrong.Flags, &deny, sizeof deny);
    ID3D12Heap* textures_only = nullptr;
    CHECK(device->CreateHeap(&wrong, IID_PPV_ARGS(&textures_only)) == S_OK);
    CHECK(place(textures_only, 0, buffer, &none) == E_INVALIDARG);
    wrong = desc;
    wrong.Properties.Type = D3D12_HEAP_TYPE_UPLOAD;
    ID3D12Heap* upload = nullptr;
    CHECK(device->CreateHeap(&wrong, IID_PPV_ARGS(&upload)) == S_OK);
    CHECK(place(upload, 0, texture, &none) == E_INVALIDARG);
    CHECK(none == nullptr);

    CHECK(upload->Release() == 0);
    CHECK(textures_only->Release() == 0);
    CHECK(placed_texture->Release() == 0);
    CHECK(placed_buffer->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(device->Release() == 0);
}
