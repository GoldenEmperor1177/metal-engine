// One-dimensional and three-dimensional textures: creation, footprints, and the copies that carry
// a depth.
#include <dxgi1_4.h>

#include <memory>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

D3D12_RESOURCE_DESC volume(UINT width, UINT height, UINT depth, UINT16 mips = 1) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = static_cast<UINT16>(depth);
    desc.MipLevels = mips;
    desc.Format = DXGI_FORMAT_R32_UINT;
    desc.SampleDesc.Count = 1;
    return desc;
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

void test_volumes() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    auto create = [&](const D3D12_RESOURCE_DESC& desc, ID3D12Resource** out) {
        return device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(out));
    };

    // A volume is one layer deep in the sense of subresources, and its mips halve the depth too.
    ID3D12Resource* cube = nullptr;
    CHECK(create(volume(16, 8, 32, 0), &cube) == S_OK);
    CHECK(cube->GetDesc().MipLevels == 6); // 32 is the largest side
    CHECK(fake_log().textures.size() == 1);
    const auto& made = fake_log().textures[0];
    CHECK(made.kind == 2 && made.depth == 32 && made.array_layers == 1 && made.width == 16 &&
          made.height == 8);
    ID3D12Resource* line = nullptr;
    D3D12_RESOURCE_DESC one_d = volume(64, 1, 1);
    one_d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D;
    one_d.DepthOrArraySize = 3;
    CHECK(create(one_d, &line) == S_OK);
    CHECK(fake_log().textures[1].kind == 1 && fake_log().textures[1].array_layers == 3);

    ID3D12Resource* rejected = nullptr;
    CHECK(create(volume(16, 8, 4, 9), &rejected) == E_INVALIDARG); // too many mips
    CHECK(create(volume(16, 8, 2049), &rejected) == E_INVALIDARG);
    D3D12_RESOURCE_DESC tall_line = one_d;
    tall_line.Height = 2;
    CHECK(create(tall_line, &rejected) == E_INVALIDARG);
    D3D12_RESOURCE_DESC depth_volume = volume(16, 8, 4);
    depth_volume.Format = DXGI_FORMAT_D32_FLOAT;
    depth_volume.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    CHECK(create(depth_volume, &rejected) == E_INVALIDARG);

    // Footprints: the depth slices lie a full footprint apart.
    {
        const D3D12_RESOURCE_DESC desc = volume(8, 4, 4, 3);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layouts[4]{};
        UINT rows[4]{};
        UINT64 sizes[4]{};
        UINT64 total = 0;
        device->GetCopyableFootprints(&desc, 0, 3, 0, layouts, rows, sizes, &total);
        CHECK(layouts[0].Footprint.Depth == 4 && layouts[0].Footprint.RowPitch == 256 &&
              rows[0] == 4 && sizes[0] == 32);
        CHECK(layouts[1].Footprint.Width == 4 && layouts[1].Footprint.Height == 2 &&
              layouts[1].Footprint.Depth == 2);
        CHECK(layouts[2].Footprint.Depth == 1);
        const UINT64 first_end = UINT64{256} * 4 * 3 + UINT64{256} * 3 + 32;
        CHECK(layouts[1].Offset == ((first_end + 511) & ~UINT64{511}));
        // A mip level of the volume is not an array slice: only three subresources exist.
        UINT64 bad_total = 0;
        device->GetCopyableFootprints(&desc, 0, 4, 0, layouts, rows, sizes, &bad_total);
        CHECK(bad_total == UINT64_MAX);
    }

    // An upload into a volume carries its depth and the distance between the slices.
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = 1 << 20;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* staging = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buffer,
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
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = cube;
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = staging;
    from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    from.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, 16, 8, 32, 256};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    auto stream = execute();
    const auto* up = find_command<me::backend::CopyBufferToTexture>(stream);
    CHECK(up != nullptr && up->depth == 32 && up->image_rows == 8 && up->layer == 0 &&
          up->bytes_per_row == 256);

    // A box with a front and a back, placed at a depth.
    const D3D12_BOX box = {0, 0, 4, 16, 8, 10};
    list->CopyTextureRegion(&to, 0, 0, 2, &from, &box);
    up = find_command<me::backend::CopyBufferToTexture>(stream = execute());
    CHECK(up != nullptr && up->z == 2 && up->depth == 6 &&
          up->buffer_offset == uint64_t{4} * 8 * 256);
    // It has to fit the depth the volume has.
    list->CopyTextureRegion(&to, 0, 0, 30, &from, &box);
    stream = execute();
    CHECK(find_command<me::backend::CopyBufferToTexture>(stream) == nullptr);

    // Reading a mip of a volume back, and a copy between volumes.
    D3D12_TEXTURE_COPY_LOCATION back{};
    back.pResource = staging;
    back.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    back.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_UINT, 8, 4, 16, 256};
    D3D12_TEXTURE_COPY_LOCATION mip1 = to;
    mip1.SubresourceIndex = 1;
    list->CopyTextureRegion(&back, 0, 0, 0, &mip1, nullptr);
    const auto* down = find_command<me::backend::CopyTextureToBuffer>(stream = execute());
    CHECK(down != nullptr && down->mip == 1 && down->depth == 16 && down->image_rows == 4);
    ID3D12Resource* other = nullptr;
    CHECK(create(volume(16, 8, 32, 0), &other) == S_OK);
    D3D12_TEXTURE_COPY_LOCATION other_to = to;
    other_to.pResource = other;
    const D3D12_BOX part = {2, 1, 3, 6, 5, 9};
    list->CopyTextureRegion(&other_to, 1, 2, 4, &to, &part);
    const auto* between = find_command<me::backend::CopyTexture>(stream = execute());
    CHECK(between != nullptr && between->source_z == 3 && between->destination_z == 4 &&
          between->depth == 6 && between->width == 4 && between->height == 4);
    // A volume cannot be copied into a 2D texture.
    ID3D12Resource* flat = nullptr;
    D3D12_RESOURCE_DESC flat_desc = volume(16, 8, 1);
    flat_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    CHECK(create(flat_desc, &flat) == S_OK);
    D3D12_TEXTURE_COPY_LOCATION flat_to = to;
    flat_to.pResource = flat;
    list->CopyTextureRegion(&flat_to, 0, 0, 0, &to, nullptr);
    stream = execute();
    CHECK(find_command<me::backend::CopyTexture>(stream) == nullptr);

    CHECK(flat->Release() == 0);
    CHECK(other->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(staging->Release() == 0);
    CHECK(line->Release() == 0);
    CHECK(cube->Release() == 0);
    CHECK(device->Release() == 0);
}
