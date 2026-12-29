#include <dxgi1_4.h>

#include <cstring>
#include <string>

#include "check.h"
#include "core/backend.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"
#include "uavtexture_shaders.h"

namespace {

// Resource flags from bits, since or-ing the enumerators makes values the enumeration lacks.
D3D12_RESOURCE_FLAGS flags_of(uint32_t bits) {
    D3D12_RESOURCE_FLAGS flags;
    std::memcpy(&flags, &bits, sizeof flags);
    return flags;
}

D3D12_RESOURCE_DESC texture_desc(DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = 64;
    d.Height = 64;
    d.DepthOrArraySize = 1;
    d.MipLevels = 3;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Flags = flags;
    return d;
}

} // namespace

void test_uav_textures() {
    // The shader converts, and the texture lands in the slot above the shader resource textures.
    me::shader::Translation out;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kUavTextureCS, kUavTextureCSSize, me::shader::Stage::Compute, {},
                                  {}, &out, &error));
    CHECK(out.uav_textures.size() == 1 && out.uav_textures[0] == 0 &&
          out.unordered_access_views.empty());
    CHECK(out.msl.find("access::write") != std::string::npos &&
          out.msl.find("[[texture(" + std::to_string(me::kUavTextureBase) + ")]]") !=
              std::string::npos);
    // The same shader is refused as a pixel shader: unordered access there comes later.
    CHECK(!me::shader::dxil_to_msl(kUavTextureCS, kUavTextureCSSize, me::shader::Stage::Pixel, {},
                                   {}, &out, &error));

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

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    auto make = [&](const D3D12_RESOURCE_DESC& desc, ID3D12Resource** out_resource) {
        return device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                               IID_PPV_ARGS(out_resource));
    };

    // The flag reaches the backend; depth formats and multisampled textures cannot have it.
    ID3D12Resource* uav_texture = nullptr;
    CHECK(make(texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
               &uav_texture) == S_OK);
    CHECK(fake_log().textures.back().shader_write);
    ID3D12Resource* plain = nullptr;
    CHECK(make(texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE), &plain) == S_OK);
    CHECK(!fake_log().textures.back().shader_write);
    ID3D12Resource* rejected = nullptr;
    CHECK(make(texture_desc(DXGI_FORMAT_D32_FLOAT,
                            flags_of(uint32_t{D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL} |
                                     uint32_t{D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS})),
               &rejected) == E_INVALIDARG);
    D3D12_RESOURCE_DESC multisampled = texture_desc(
        DXGI_FORMAT_R8G8B8A8_UNORM, flags_of(uint32_t{D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET} |
                                             uint32_t{D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS}));
    multisampled.MipLevels = 1;
    multisampled.SampleDesc.Count = 4;
    CHECK(make(multisampled, &rejected) == E_INVALIDARG);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 4;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();

    // Slot 0: the view of mip 1. Slots 1 to 3 are views that must become null descriptors: a
    // texture without the flag, a mip that does not exist, and a format that differs.
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipSlice = 1;
    device->CreateUnorderedAccessView(uav_texture, nullptr, &view, cpu);
    cpu.ptr += step;
    device->CreateUnorderedAccessView(plain, nullptr, &view, cpu);
    cpu.ptr += step;
    D3D12_UNORDERED_ACCESS_VIEW_DESC far_mip = view;
    far_mip.Texture2D.MipSlice = 3;
    device->CreateUnorderedAccessView(uav_texture, nullptr, &far_mip, cpu);
    cpu.ptr += step;
    D3D12_UNORDERED_ACCESS_VIEW_DESC other_format = view;
    other_format.Format = DXGI_FORMAT_R32_FLOAT;
    device->CreateUnorderedAccessView(uav_texture, nullptr, &other_format, cpu);

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 4;
    range.BaseShaderRegister = 2;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {1, &range};
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &param;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* root = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    CHECK(blob->Release() == 0);

    auto execute = [&] {
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    auto stream = execute();
    CHECK(stream->commands.size() == 1);
    const auto& bound = std::get<me::backend::SetTexture>(stream->commands[0]);
    CHECK(bound.stages == 4 && bound.slot == me::kUavTextureBase + 2 && bound.first_mip == 1 &&
          bound.mip_count == 1 && bound.format == 0);

    // Without a description the view is the first mip, and the flag is still required.
    cpu = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateUnorderedAccessView(uav_texture, nullptr, nullptr, cpu);
    cpu.ptr += step;
    device->CreateUnorderedAccessView(plain, nullptr, nullptr, cpu);
    list->SetComputeRootSignature(root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    stream = execute();
    CHECK(stream->commands.size() == 1);
    const auto& undescribed = std::get<me::backend::SetTexture>(stream->commands[0]);
    CHECK(undescribed.slot == me::kUavTextureBase + 2 && undescribed.first_mip == 0 &&
          undescribed.mip_count == 1);

    // Texture to buffer: a whole subresource, then a region, then calls that break the rules.
    D3D12_HEAP_PROPERTIES readback_heap{};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = UINT64{64} * 256;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)) == S_OK);
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256};
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = uav_texture;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    stream = execute();
    CHECK(stream->commands.size() == 1);
    const auto& whole = std::get<me::backend::CopyTextureToBuffer>(stream->commands[0]);
    CHECK(whole.width == 64 && whole.height == 64 && whole.bytes_per_row == 256 &&
          whole.rows == 64 && whole.mip == 0 && whole.layer == 0 && whole.buffer_offset == 0);

    // Mip 1 is 32 by 32, and a box picks a region of it.
    src.SubresourceIndex = 1;
    const D3D12_BOX box = {4, 8, 0, 20, 16, 1};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    stream = execute();
    const auto& region = std::get<me::backend::CopyTextureToBuffer>(stream->commands[0]);
    CHECK(region.mip == 1 && region.x == 4 && region.y == 8 && region.width == 16 &&
          region.height == 8 && region.rows == 8);

    // Ignored: a pitch that is not a multiple of 256, a footprint that runs past the buffer, a
    // box outside the level, a format that differs, a subresource that does not exist, a
    // destination offset, and a destination that is not a buffer.
    src.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION bad = dst;
    bad.PlacedFootprint.Footprint.RowPitch = 260;
    list->CopyTextureRegion(&bad, 0, 0, 0, &src, nullptr);
    bad = dst;
    bad.PlacedFootprint.Offset = 512;
    list->CopyTextureRegion(&bad, 0, 0, 0, &src, nullptr);
    const D3D12_BOX outside = {0, 0, 0, 65, 64, 1};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, &outside);
    bad = dst;
    bad.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_FLOAT;
    list->CopyTextureRegion(&bad, 0, 0, 0, &src, nullptr);
    D3D12_TEXTURE_COPY_LOCATION missing = src;
    missing.SubresourceIndex = 9;
    list->CopyTextureRegion(&dst, 0, 0, 0, &missing, nullptr);
    list->CopyTextureRegion(&dst, 4, 0, 0, &src, nullptr);
    list->CopyTextureRegion(&src, 0, 0, 0, &src, nullptr);
    CHECK(execute()->commands.empty());

    // A depth texture cannot be read back this way yet.
    ID3D12Resource* depth = nullptr;
    CHECK(make(texture_desc(DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL),
               &depth) == S_OK);
    D3D12_TEXTURE_COPY_LOCATION depth_src = src;
    depth_src.pResource = depth;
    D3D12_TEXTURE_COPY_LOCATION depth_dst = dst;
    depth_dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_D32_FLOAT;
    list->CopyTextureRegion(&depth_dst, 0, 0, 0, &depth_src, nullptr);
    CHECK(execute()->commands.empty());
    CHECK(depth->Release() == 0);

    CHECK(readback->Release() == 0);
    CHECK(root->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(plain->Release() == 0);
    CHECK(uav_texture->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
