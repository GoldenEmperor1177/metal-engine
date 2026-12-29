#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "core/format.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_clear_unordered() {
    // How a format takes a clear value.
    CHECK(me::texel_class(DXGI_FORMAT_R8G8B8A8_UNORM) == me::TexelClass::Float);
    CHECK(me::texel_class(DXGI_FORMAT_R32_UINT) == me::TexelClass::Uint);
    CHECK(me::texel_class(DXGI_FORMAT_R8G8B8A8_SINT) == me::TexelClass::Sint);
    CHECK(me::texel_class(DXGI_FORMAT_R8G8B8A8_SNORM) == me::TexelClass::Float);
    CHECK(me::texel_class(DXGI_FORMAT_R32_TYPELESS) == me::TexelClass::None);
    CHECK(me::texel_class(DXGI_FORMAT_D32_FLOAT) == me::TexelClass::None);
    CHECK(me::word_components(DXGI_FORMAT_R32G32B32A32_UINT) == 4);
    CHECK(me::word_components(DXGI_FORMAT_R32G32_FLOAT) == 2);
    CHECK(me::word_components(DXGI_FORMAT_R32_TYPELESS) == 1);
    CHECK(me::word_components(DXGI_FORMAT_R8G8B8A8_UNORM) == 0);

    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);
    auto execute = [&] {
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 512;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const uint32_t uav_flag = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    std::memcpy(&buffer_desc.Flags, &uav_flag, sizeof uav_flag);
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);
    D3D12_RESOURCE_DESC texture_desc = buffer_desc;
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = 64;
    texture_desc.Height = 32;
    texture_desc.MipLevels = 2;
    texture_desc.DepthOrArraySize = 2;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    ID3D12Resource* texture = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&texture)) == S_OK);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 8;
    ID3D12DescriptorHeap* views = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)) == S_OK);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = [&](UINT i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = views->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T{i} * step;
        return h;
    };
    const D3D12_GPU_DESCRIPTOR_HANDLE no_gpu{};

    // 0: raw dwords of the first 128 bytes. 1: 8 typed texels of R32G32B32A32_UINT from byte 128.
    // 2: 4 typed R32_FLOAT texels. 3: an R8G8B8A8_UINT-style view cannot exist on a buffer here.
    D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
    desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.Buffer.NumElements = 32;
    desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    device->CreateUnorderedAccessView(buffer, nullptr, &desc, cpu(0));
    desc.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    desc.Buffer.FirstElement = 8;
    desc.Buffer.NumElements = 8;
    desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
    device->CreateUnorderedAccessView(buffer, nullptr, &desc, cpu(1));
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.Buffer.FirstElement = 64;
    desc.Buffer.NumElements = 4;
    device->CreateUnorderedAccessView(buffer, nullptr, &desc, cpu(2));
    // 3: mip 1 of layer 1 of the texture. 4: its mip 0, both layers.
    D3D12_UNORDERED_ACCESS_VIEW_DESC texture_view{};
    texture_view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    texture_view.Texture2DArray.MipSlice = 1;
    texture_view.Texture2DArray.FirstArraySlice = 1;
    texture_view.Texture2DArray.ArraySize = 1;
    device->CreateUnorderedAccessView(texture, nullptr, &texture_view, cpu(3));
    texture_view.Texture2DArray.MipSlice = 0;
    texture_view.Texture2DArray.FirstArraySlice = 0;
    texture_view.Texture2DArray.ArraySize = 2;
    device->CreateUnorderedAccessView(texture, nullptr, &texture_view, cpu(4));

    // Buffers: the whole view, filled with the right component count.
    const UINT values[4] = {1, 2, 3, 4};
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(0), buffer, values, 0, nullptr);
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(1), buffer, values, 0, nullptr);
    auto stream = execute();
    CHECK(stream->commands.size() == 2);
    const auto& raw_clear = std::get<me::backend::ClearUnordered>(stream->commands[0]);
    CHECK(raw_clear.buffer != nullptr && raw_clear.buffer_offset == 0 &&
          raw_clear.buffer_size == 128 && raw_clear.components == 1 && raw_clear.values[3] == 4);
    const auto& typed_clear = std::get<me::backend::ClearUnordered>(stream->commands[1]);
    CHECK(typed_clear.buffer_offset == 128 && typed_clear.buffer_size == 128 &&
          typed_clear.components == 4);

    // A float clear of a float typed view keeps the bits; a float clear of an integer view, an
    // integer clear of a float view, rectangles on a buffer, a view of another resource, a
    // missing value array and a descriptor that is not a view are all ignored.
    const FLOAT floats[4] = {1.0f, 0.5f, 0, 0};
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(2), buffer, floats, 0, nullptr);
    stream = execute();
    CHECK(stream->commands.size() == 1);
    uint32_t one_bits;
    std::memcpy(&one_bits, &floats[0], 4);
    CHECK(std::get<me::backend::ClearUnordered>(stream->commands[0]).values[0] == one_bits);
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(1), buffer, floats, 0, nullptr);
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(2), buffer, values, 0, nullptr);
    const D3D12_RECT rect = {0, 0, 4, 4};
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(0), buffer, values, 1, &rect);
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(0), texture, values, 0, nullptr);
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(0), buffer, nullptr, 0, nullptr);
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(7), buffer, values, 0, nullptr);
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(0), nullptr, values, 0, nullptr);
    CHECK(execute()->commands.empty());

    // Textures: a float clear of the mip and layer the view names, over the whole level or
    // rectangles.
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(3), texture, floats, 0, nullptr);
    const D3D12_RECT rects[2] = {{0, 0, 8, 4}, {16, 8, 32, 16}};
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(4), texture, floats, 2, rects);
    stream = execute();
    CHECK(stream->commands.size() == 2);
    const auto& whole = std::get<me::backend::ClearUnordered>(stream->commands[0]);
    CHECK(whole.texture != nullptr && whole.mip == 1 && whole.first_layer == 1 &&
          whole.layer_count == 1 && whole.texel_class == 1 && whole.rects.empty());
    const auto& partial = std::get<me::backend::ClearUnordered>(stream->commands[1]);
    CHECK(partial.mip == 0 && partial.layer_count == 2 && partial.rects.size() == 2 &&
          partial.rects[1].x == 16 && partial.rects[1].y == 8 && partial.rects[1].width == 16 &&
          partial.rects[1].height == 8);

    // Ignored: an integer clear of a normalized format, a rectangle outside mip 1 (32 by 16), an
    // empty or negative rectangle, and a view descriptor used with another texture.
    list->ClearUnorderedAccessViewUint(no_gpu, cpu(3), texture, values, 0, nullptr);
    const D3D12_RECT outside = {0, 0, 33, 4};
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(3), texture, floats, 1, &outside);
    const D3D12_RECT empty = {4, 4, 4, 8};
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(3), texture, floats, 1, &empty);
    const D3D12_RECT negative = {-1, 0, 4, 4};
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(3), texture, floats, 1, &negative);
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(3), texture, floats, 1, nullptr);
    list->ClearUnorderedAccessViewFloat(no_gpu, cpu(3), buffer, floats, 0, nullptr);
    CHECK(execute()->commands.empty());

    CHECK(views->Release() == 0);
    CHECK(texture->Release() == 0);
    CHECK(buffer->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
