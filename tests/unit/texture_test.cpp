#include <dxgi1_4.h>

#include <cstring>
#include <memory>

#include "check.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

D3D12_RESOURCE_DESC texture_desc(UINT64 width, UINT height, DXGI_FORMAT format, UINT16 mips = 1) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = mips;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    return desc;
}

ID3D12RootSignature* srv_root(ID3D12Device* device) {
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {1, &range};
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 1;
    desc.pParameters = &param;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* root = nullptr;
    CHECK(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    CHECK(blob->Release() == 0);
    return root;
}

template <typename T>
const T* find_command(const std::shared_ptr<const me::backend::CommandStream>& stream) {
    for (const auto& command : stream->commands) {
        if (const auto* found = std::get_if<T>(&command)) {
            return found;
        }
    }
    return nullptr;
}

} // namespace

void test_textures() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    auto create = [&](const D3D12_RESOURCE_DESC& desc, ID3D12Resource** out) {
        return device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(out));
    };

    // Creation: the mip chain is resolved, the backend sees the final description.
    ID3D12Resource* texture = nullptr;
    D3D12_RESOURCE_DESC desc = texture_desc(256, 256, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    CHECK(create(desc, &texture) == S_OK);
    CHECK(texture->GetDesc().MipLevels == 9);
    CHECK(fake_log().textures.size() == 1);
    CHECK(fake_log().textures[0].width == 256 && fake_log().textures[0].mip_levels == 9 &&
          fake_log().textures[0].format == DXGI_FORMAT_R8G8B8A8_UNORM &&
          !fake_log().textures[0].render_target);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* target = nullptr;
    CHECK(create(desc, &target) == S_OK && fake_log().textures[1].render_target);
    CHECK(target->Release() == 0);

    ID3D12Resource* rejected = nullptr;
    CHECK(create(texture_desc(256, 256, DXGI_FORMAT_UNKNOWN), &rejected) == E_INVALIDARG);
    CHECK(create(texture_desc(0, 256, DXGI_FORMAT_R8G8B8A8_UNORM), &rejected) == E_INVALIDARG);
    CHECK(create(texture_desc(20000, 256, DXGI_FORMAT_R8G8B8A8_UNORM), &rejected) == E_INVALIDARG);
    CHECK(create(texture_desc(256, 256, DXGI_FORMAT_R8G8B8A8_UNORM, 12), &rejected) ==
          E_INVALIDARG);
    // Arrays have at most 2048 layers, and a multisampled array is made.
    D3D12_RESOURCE_DESC array = texture_desc(64, 64, DXGI_FORMAT_R8G8B8A8_UNORM);
    array.DepthOrArraySize = 2049;
    CHECK(create(array, &rejected) == E_INVALIDARG);
    array.DepthOrArraySize = 4;
    array.SampleDesc.Count = 4;
    array.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    {
        ID3D12Resource* made = nullptr;
        CHECK(create(array, &made) == S_OK);
        made->Release();
    }
    array.SampleDesc.Quality = 7; // only 0 and the standard pattern exist
    CHECK(create(array, &rejected) == E_INVALIDARG);
    D3D12_RESOURCE_DESC multisampled = texture_desc(64, 64, DXGI_FORMAT_R8G8B8A8_UNORM);
    multisampled.SampleDesc.Count = 4;
    CHECK(create(multisampled, &rejected) == E_INVALIDARG); // needs a target flag
    D3D12_RESOURCE_DESC depth = texture_desc(64, 64, DXGI_FORMAT_R8G8B8A8_UNORM);
    depth.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    CHECK(create(depth, &rejected) == E_INVALIDARG); // depth flag on a color format
    D3D12_RESOURCE_DESC poisoned = texture_desc(64, 64, DXGI_FORMAT_R8G8B8A8_UNORM);
    std::memset(&poisoned.Flags, 0xAB, sizeof(poisoned.Flags));
    CHECK(FAILED(create(poisoned, &rejected)));
    CHECK(rejected == nullptr);

    // Footprints follow the D3D12 alignment rules: 256 byte pitch, 512 byte placement.
    {
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT rows = 0;
        UINT64 row_size = 0;
        UINT64 total = 0;
        D3D12_RESOURCE_DESC small = texture_desc(256, 256, DXGI_FORMAT_R8G8B8A8_UNORM);
        device->GetCopyableFootprints(&small, 0, 1, 0, &layout, &rows, &row_size, &total);
        CHECK(layout.Offset == 0 && layout.Footprint.RowPitch == 1024 && rows == 256 &&
              row_size == 1024 && total == 1024 * 255 + 1024);
        CHECK(layout.Footprint.Width == 256 && layout.Footprint.Depth == 1);

        D3D12_RESOURCE_DESC odd = texture_desc(100, 50, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layouts[7]{};
        UINT row_counts[7]{};
        UINT64 row_sizes[7]{};
        device->GetCopyableFootprints(&odd, 0, 7, 100, layouts, row_counts, row_sizes, &total);
        CHECK(layouts[0].Offset == 100 && layouts[0].Footprint.RowPitch == 512 &&
              row_counts[0] == 50 && row_sizes[0] == 400);
        const UINT64 first_end = 100 + 512 * 49 + 400;
        CHECK(layouts[1].Offset == ((first_end + 511) & ~UINT64{511}));
        CHECK(layouts[1].Footprint.Width == 50 && layouts[1].Footprint.Height == 25 &&
              layouts[1].Footprint.RowPitch == 256);
        CHECK(layouts[6].Footprint.Width == 1 && layouts[6].Footprint.Height == 1);
        CHECK(total == layouts[6].Offset + row_sizes[6] - 100);

        D3D12_RESOURCE_DESC compressed = texture_desc(64, 64, DXGI_FORMAT_BC1_UNORM);
        device->GetCopyableFootprints(&compressed, 0, 1, 0, &layout, &rows, &row_size, &total);
        CHECK(rows == 16 && row_size == 128 && layout.Footprint.RowPitch == 256 &&
              total == 256 * 15 + 128);

        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width = 300;
        device->GetCopyableFootprints(&buffer, 0, 1, 64, &layout, &rows, &row_size, &total);
        CHECK(layout.Offset == 64 && total == 300 && rows == 1);

        device->GetCopyableFootprints(&small, 0, 2, 0, layouts, row_counts, row_sizes, &total);
        CHECK(total == UINT64_MAX && layouts[0].Footprint.RowPitch == 0);
        device->GetCopyableFootprints(nullptr, 0, 1, 0, layouts, row_counts, row_sizes, &total);
        CHECK(total == UINT64_MAX);
        D3D12_RESOURCE_DESC bad_dimension{};
        std::memset(&bad_dimension.Dimension, 0xAB, sizeof(bad_dimension.Dimension));
        device->GetCopyableFootprints(&bad_dimension, 0, 1, 0, layouts, row_counts, row_sizes,
                                      &total);
        CHECK(total == UINT64_MAX);
    }

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = UINT64{512} * 1024;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* staging = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&staging)) == S_OK);

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);
    auto execute = [&]() {
        CHECK(list->Close() == S_OK);
        queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };

    auto location = [&](ID3D12Resource* resource, UINT subresource) {
        D3D12_TEXTURE_COPY_LOCATION loc{};
        loc.pResource = resource;
        loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        loc.SubresourceIndex = subresource;
        return loc;
    };
    auto footprint = [&](UINT64 offset, DXGI_FORMAT format, UINT w, UINT h, UINT pitch) {
        D3D12_TEXTURE_COPY_LOCATION loc{};
        loc.pResource = staging;
        loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        loc.PlacedFootprint.Offset = offset;
        loc.PlacedFootprint.Footprint = {format, w, h, 1, pitch};
        return loc;
    };

    // A whole-subresource upload, then the same with a box and a destination offset.
    D3D12_TEXTURE_COPY_LOCATION dst = location(texture, 0);
    D3D12_TEXTURE_COPY_LOCATION src = footprint(0, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 1024);
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    auto stream = execute();
    const auto* copy = find_command<me::backend::CopyBufferToTexture>(stream);
    CHECK(copy != nullptr && copy->buffer_offset == 0 && copy->bytes_per_row == 1024 &&
          copy->mip == 0 && copy->width == 256 && copy->height == 256 && copy->x == 0);

    const D3D12_BOX box = {64, 32, 0, 192, 96, 1};
    list->CopyTextureRegion(&dst, 8, 4, 0, &src, &box);
    copy = find_command<me::backend::CopyBufferToTexture>(stream = execute());
    CHECK(copy != nullptr && copy->x == 8 && copy->y == 4 && copy->width == 128 &&
          copy->height == 64 && copy->buffer_offset == 32 * 1024 + 64 * 4);

    D3D12_TEXTURE_COPY_LOCATION mip_dst = location(texture, 3);
    D3D12_TEXTURE_COPY_LOCATION mip_src = footprint(1024, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 256);
    list->CopyTextureRegion(&mip_dst, 0, 0, 0, &mip_src, nullptr);
    copy = find_command<me::backend::CopyBufferToTexture>(stream = execute());
    CHECK(copy != nullptr && copy->mip == 3 && copy->width == 32 && copy->bytes_per_row == 256);

    // Each of these breaks a D3D12 rule and is ignored.
    auto ignored = [&](const D3D12_TEXTURE_COPY_LOCATION& to, UINT x, UINT y,
                       const D3D12_TEXTURE_COPY_LOCATION& from, const D3D12_BOX* from_box) {
        list->CopyTextureRegion(&to, x, y, 0, &from, from_box);
        stream = execute();
        CHECK(find_command<me::backend::CopyBufferToTexture>(stream) == nullptr);
    };
    ignored(dst, 0, 0, footprint(0, DXGI_FORMAT_B8G8R8A8_UNORM, 256, 256, 1024), nullptr); // format
    ignored(dst, 0, 0, footprint(100, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 1024),
            nullptr);                                                                      // offset
    ignored(dst, 0, 0, footprint(0, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 1000), nullptr); // pitch
    ignored(dst, 0, 0, footprint(0, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 512),
            nullptr); // short row
    ignored(dst, 0, 0, footprint(UINT64{500} * 1024, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 1024),
            nullptr);                                   // past the end
    ignored(location(texture, 99), 0, 0, src, nullptr); // subresource
    ignored(dst, 200, 0, src, nullptr);                 // off the edge
    const D3D12_BOX empty = {10, 10, 0, 10, 20, 1};
    ignored(dst, 0, 0, src, &empty);
    ignored(src, 0, 0, dst, nullptr); // wrong way
    D3D12_TEXTURE_COPY_LOCATION poisoned_type = dst;
    std::memset(&poisoned_type.Type, 0xAB, sizeof(poisoned_type.Type));
    ignored(poisoned_type, 0, 0, src, nullptr);

    // Buffer to buffer copies check both ranges without overflowing.
    ID3D12Resource* second = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&second)) == S_OK);
    list->CopyBufferRegion(second, 16, staging, 32, 64);
    const auto* buffer_copy = find_command<me::backend::CopyBuffer>(stream = execute());
    CHECK(buffer_copy != nullptr && buffer_copy->source_offset == 32 &&
          buffer_copy->destination_offset == 16 && buffer_copy->size == 64);
    list->CopyBufferRegion(second, UINT64_MAX - 4, staging, 0, 16);
    list->CopyBufferRegion(second, 0, staging, UINT64_MAX, 1);
    list->CopyBufferRegion(second, 0, staging, 0, UINT64_MAX);
    list->CopyBufferRegion(second, 0, staging, 0, 0);
    list->CopyBufferRegion(second, 0, texture, 0, 16);
    stream = execute();
    CHECK(find_command<me::backend::CopyBuffer>(stream) == nullptr);

    // A copy inside one buffer may not overlap itself; one that does not is fine.
    list->CopyBufferRegion(second, 8, second, 0, 16);
    stream = execute();
    CHECK(find_command<me::backend::CopyBuffer>(stream) == nullptr);
    list->CopyBufferRegion(second, 16, second, 0, 16);
    stream = execute();
    CHECK(find_command<me::backend::CopyBuffer>(stream) != nullptr);

    // Shader resource views reach the pixel stage through a descriptor table.
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 4;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap->GetGPUDescriptorHandleForHeapStart();
    ID3D12RootSignature* root = srv_root(device);
    ID3D12DescriptorHeap* heaps[] = {heap};

    auto bind = [&](UINT slot) {
        list->SetGraphicsRootSignature(root);
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootDescriptorTable(0, {gpu.ptr + uint64_t{slot} * step});
        return find_command<me::backend::SetTexture>(stream = execute());
    };

    device->CreateShaderResourceView(texture, nullptr, cpu);
    const auto* bound = bind(0);
    CHECK(bound != nullptr && bound->stages == 2 && bound->slot == 0 && bound->first_mip == 0 &&
          bound->mip_count == 9 && bound->format == 0);

    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MostDetailedMip = 2;
    view.Texture2D.MipLevels = UINT_MAX;
    cpu.ptr += step;
    device->CreateShaderResourceView(texture, &view, cpu);
    bound = bind(1);
    CHECK(bound != nullptr && bound->first_mip == 2 && bound->mip_count == 7);

    view.Texture2D.MostDetailedMip = 0;
    view.Texture2D.MipLevels = 3;
    cpu.ptr += step;
    device->CreateShaderResourceView(texture, &view, cpu);
    bound = bind(2);
    CHECK(bound != nullptr && bound->first_mip == 0 && bound->mip_count == 3);

    // Views this version cannot represent are null descriptors, and binding one does nothing.
    cpu.ptr += step;
    auto null_view = [&](ID3D12Resource* resource, const D3D12_SHADER_RESOURCE_VIEW_DESC* v) {
        device->CreateShaderResourceView(resource, v, cpu);
        CHECK(bind(3) == nullptr);
    };
    D3D12_SHADER_RESOURCE_VIEW_DESC bad = view;
    bad.Texture2D.MipLevels = 10;
    null_view(texture, &bad);
    bad = view;
    bad.Texture2D.MostDetailedMip = 9;
    null_view(texture, &bad);
    bad = view;
    bad.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    null_view(texture, &bad);
    bad = view;
    bad.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    null_view(texture, &bad);
    bad = view;
    std::memset(&bad.ViewDimension, 0xAB, sizeof(bad.ViewDimension));
    null_view(texture, &bad);
    bad = view;
    bad.Texture2D.PlaneSlice = 1;
    null_view(texture, &bad);
    null_view(staging, nullptr);
    null_view(nullptr, nullptr);

    CHECK(root->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(second->Release() == 0);
    CHECK(staging->Release() == 0);
    CHECK(texture->Release() == 0);
    CHECK(device->Release() == 0);
}
