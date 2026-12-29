#include <dxgi1_4.h>

#include <climits>

#include "check.h"
#include "core/backend.h"
#include "core/binding.h"
#include "cubemap_shaders.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"

namespace {

struct Bound {
    uint32_t first_mip, mip_count, first_layer, layer_count, dimension;
};

} // namespace

void test_arrays_and_cubes() {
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
    auto make = [&](UINT64 width, UINT height, UINT layers, UINT mips) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = width;
        d.Height = height;
        d.DepthOrArraySize = static_cast<UINT16>(layers);
        d.MipLevels = static_cast<UINT16>(mips);
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        ID3D12Resource* resource = nullptr;
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &d,
                                              D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              IID_PPV_ARGS(&resource)) == S_OK);
        return resource;
    };

    // The layers reach the backend.
    ID3D12Resource* cubes = make(16, 16, 12, 3);
    CHECK(fake_log().textures.back().array_layers == 12 &&
          fake_log().textures.back().mip_levels == 3);
    ID3D12Resource* single = make(16, 16, 1, 1);
    ID3D12Resource* wide = make(32, 16, 6, 1); // six layers, but not square
    ID3D12Resource* five = make(16, 16, 5, 1);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 16;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    UINT used = 0;
    auto view = [&](ID3D12Resource* resource, const D3D12_SHADER_RESOURCE_VIEW_DESC& desc) {
        D3D12_CPU_DESCRIPTOR_HANDLE at = cpu;
        at.ptr += size_t{used++} * step;
        device->CreateShaderResourceView(resource, &desc, at);
    };
    auto base = [](D3D12_SRV_DIMENSION dimension) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.ViewDimension = dimension;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        return d;
    };

    // 0: an array view of layers 2 to 4, mips 1 to 2.
    D3D12_SHADER_RESOURCE_VIEW_DESC array_view = base(D3D12_SRV_DIMENSION_TEXTURE2DARRAY);
    array_view.Texture2DArray.MostDetailedMip = 1;
    array_view.Texture2DArray.MipLevels = 2;
    array_view.Texture2DArray.FirstArraySlice = 2;
    array_view.Texture2DArray.ArraySize = 3;
    view(cubes, array_view);
    // 1: an array view of "all the remaining layers".
    array_view.Texture2DArray.FirstArraySlice = 4;
    array_view.Texture2DArray.ArraySize = UINT_MAX;
    view(cubes, array_view);
    // 2: a cube, and 3: the second cube of a cube array.
    D3D12_SHADER_RESOURCE_VIEW_DESC cube_view = base(D3D12_SRV_DIMENSION_TEXTURECUBE);
    cube_view.TextureCube.MipLevels = UINT_MAX;
    view(cubes, cube_view);
    D3D12_SHADER_RESOURCE_VIEW_DESC cube_array_view = base(D3D12_SRV_DIMENSION_TEXTURECUBEARRAY);
    cube_array_view.TextureCubeArray.MipLevels = 1;
    cube_array_view.TextureCubeArray.First2DArrayFace = 6;
    cube_array_view.TextureCubeArray.NumCubes = 1;
    view(cubes, cube_array_view);
    // 4: a plain two-dimensional view of an array texture reads the first layer.
    D3D12_SHADER_RESOURCE_VIEW_DESC plain_view = base(D3D12_SRV_DIMENSION_TEXTURE2D);
    plain_view.Texture2D.MipLevels = 1;
    view(cubes, plain_view);
    // Null descriptors: 5 a cube of a texture with too few layers, 6 a cube of a texture that is
    // not square, 7 a cube of a texture whose layers are not a multiple of six, 8 an array that
    // runs past the layers, 9 a cube array starting inside a cube, 10 too many cubes.
    view(single, cube_view);
    view(wide, cube_view);
    view(five, cube_view);
    D3D12_SHADER_RESOURCE_VIEW_DESC past = base(D3D12_SRV_DIMENSION_TEXTURE2DARRAY);
    past.Texture2DArray.MipLevels = 1;
    past.Texture2DArray.FirstArraySlice = 10;
    past.Texture2DArray.ArraySize = 5;
    view(cubes, past);
    cube_array_view.TextureCubeArray.First2DArrayFace = 3;
    view(cubes, cube_array_view);
    cube_array_view.TextureCubeArray.First2DArrayFace = 0;
    cube_array_view.TextureCubeArray.NumCubes = 3;
    view(cubes, cube_array_view);

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = used;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {1, &range};
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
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
    list->SetGraphicsRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    CHECK(list->Close() == S_OK);
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    const auto stream = fake_log().executed.back();

    // Slot n is texture slot n; the null descriptors (5 to 10) bind nothing.
    Bound found[16] = {};
    bool present[16] = {};
    for (const auto& command : stream->commands) {
        const auto& set = std::get<me::backend::SetTexture>(command);
        present[set.slot] = true;
        found[set.slot] = {set.first_mip, set.mip_count, set.first_layer, set.layer_count,
                           set.dimension};
    }
    for (UINT n = 0; n < 5; ++n) {
        CHECK(present[n]);
    }
    for (UINT n = 5; n < used; ++n) {
        CHECK(!present[n]);
    }
    CHECK(found[0].first_mip == 1 && found[0].mip_count == 2 && found[0].first_layer == 2 &&
          found[0].layer_count == 3 && found[0].dimension == 1);
    CHECK(found[1].first_layer == 4 && found[1].layer_count == 8 && found[1].dimension == 1);
    CHECK(found[2].first_layer == 0 && found[2].layer_count == 6 && found[2].dimension == 2 &&
          found[2].first_mip == 0 && found[2].mip_count == 3);
    CHECK(found[3].first_layer == 6 && found[3].layer_count == 6 && found[3].dimension == 3);
    CHECK(found[4].first_layer == 0 && found[4].layer_count == 1 && found[4].dimension == 0);

    // The shader converter takes arrays and cubes: the cube is a Metal texturecube and the array a
    // texture2d_array, both at the texture slot of their register.
    me::shader::Translation out;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kCubeMapCS, kCubeMapCSSize, me::shader::Stage::Compute, {}, {},
                                  &out, &error));
    CHECK(out.textures.size() == 2 && out.msl.find("texturecube<") != std::string::npos &&
          out.msl.find("texture2d_array<") != std::string::npos);
    CHECK(list->Reset(allocator, nullptr) == S_OK); // drops the list's hold on the root signature
    CHECK(root->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(five->Release() == 0);
    CHECK(wide->Release() == 0);
    CHECK(single->Release() == 0);
    CHECK(cubes->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
