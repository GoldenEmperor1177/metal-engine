#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

template <typename T>
const T* find_command(const std::shared_ptr<const me::backend::CommandStream>& s) {
    for (const auto& command : s->commands) {
        if (const auto* found = std::get_if<T>(&command)) {
            return found;
        }
    }
    return nullptr;
}

D3D12_RESOURCE_FLAGS flags_of(uint32_t bits) {
    D3D12_RESOURCE_FLAGS flags;
    std::memcpy(&flags, &bits, sizeof flags);
    return flags;
}

} // namespace

void test_slice_views() {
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
    auto make = [&](DXGI_FORMAT format, uint32_t flags, UINT layers, UINT mips) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = 16;
        d.Height = 16;
        d.DepthOrArraySize = static_cast<UINT16>(layers);
        d.MipLevels = static_cast<UINT16>(mips);
        d.Format = format;
        d.SampleDesc.Count = 1;
        d.Flags = flags_of(flags);
        ID3D12Resource* resource = nullptr;
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&resource)) == S_OK);
        return resource;
    };
    constexpr UINT color_layers = 4;
    ID3D12Resource* color = make(DXGI_FORMAT_R8G8B8A8_UNORM,
                                 uint32_t{D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET} |
                                     uint32_t{D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS},
                                 color_layers, 3);
    ID3D12Resource* depth =
        make(DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, 4, 3);

    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = 12;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap)) == S_OK);
    D3D12_DESCRIPTOR_HEAP_DESC dsv_desc = rtv_desc;
    dsv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    ID3D12DescriptorHeap* dsv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&dsv_desc, IID_PPV_ARGS(&dsv_heap)) == S_OK);
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    auto rtv_at = [&](UINT i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += size_t{i} * step;
        return h;
    };
    auto dsv_at = [&](UINT i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = dsv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += size_t{i} * step;
        return h;
    };
    const float red[4] = {1, 0, 0, 1};

    // Render target views: one mip and layer each; no description means mip 0, layer 0.
    D3D12_RENDER_TARGET_VIEW_DESC rtv{};
    rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
    rtv.Texture2DArray.MipSlice = 2;
    rtv.Texture2DArray.FirstArraySlice = 3;
    rtv.Texture2DArray.ArraySize = 1;
    device->CreateRenderTargetView(color, &rtv, rtv_at(0));
    device->CreateRenderTargetView(color, nullptr, rtv_at(1));
    rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    rtv.Texture2D.MipSlice = 1;
    rtv.Texture2D.PlaneSlice = 0;
    device->CreateRenderTargetView(color, &rtv, rtv_at(2));
    // A view of several layers is a layered render target: slot 3 is two layers from the start,
    // and an array size of UINT_MAX means every layer from the first.
    rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
    rtv.Texture2DArray = {0, 1, 2, 0};
    device->CreateRenderTargetView(color, &rtv, rtv_at(3));
    rtv.Texture2DArray = {0, 2, UINT_MAX, 0};
    device->CreateRenderTargetView(color, &rtv, rtv_at(8));
    // Null descriptors: a mip past the chain, a layer past the array, more layers than the array
    // has from the first one, an empty range, a format that differs, a dimension that is not
    // two-dimensional.
    rtv.Texture2DArray = {3, 0, 1, 0};
    device->CreateRenderTargetView(color, &rtv, rtv_at(4));
    rtv.Texture2DArray = {0, 4, 1, 0};
    device->CreateRenderTargetView(color, &rtv, rtv_at(5));
    rtv.Texture2DArray = {0, 3, 9, 0};
    device->CreateRenderTargetView(color, &rtv, rtv_at(9));
    rtv.Texture2DArray = {0, 0, 0, 0};
    device->CreateRenderTargetView(color, &rtv, rtv_at(10));
    rtv.Texture2DArray = {0, 0, 1, 0};
    rtv.Format = DXGI_FORMAT_R32_FLOAT;
    device->CreateRenderTargetView(color, &rtv, rtv_at(6));
    rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtv.ViewDimension = D3D12_RTV_DIMENSION_BUFFER;
    device->CreateRenderTargetView(color, &rtv, rtv_at(7));

    list->ClearRenderTargetView(rtv_at(0), red, 0, nullptr);
    auto* clear = find_command<me::backend::ClearTarget>(execute());
    CHECK(clear != nullptr && clear->slice.mip == 2 && clear->slice.layer == 3);
    list->ClearRenderTargetView(rtv_at(1), red, 0, nullptr);
    clear = find_command<me::backend::ClearTarget>(execute());
    CHECK(clear != nullptr && clear->slice.mip == 0 && clear->slice.layer == 0);
    list->ClearRenderTargetView(rtv_at(2), red, 0, nullptr);
    clear = find_command<me::backend::ClearTarget>(execute());
    CHECK(clear != nullptr && clear->slice.mip == 1 && clear->slice.layer == 0);
    list->ClearRenderTargetView(rtv_at(3), red, 0, nullptr);
    clear = find_command<me::backend::ClearTarget>(execute());
    CHECK(clear != nullptr && clear->slice.layer == 1 && clear->slice.layer_count == 2);
    list->ClearRenderTargetView(rtv_at(8), red, 0, nullptr);
    clear = find_command<me::backend::ClearTarget>(execute());
    CHECK(clear != nullptr && clear->slice.layer == 2 &&
          clear->slice.layer_count == color_layers - 2);
    for (UINT i : {4u, 5u, 6u, 7u, 9u, 10u}) {
        list->ClearRenderTargetView(rtv_at(i), red, 0, nullptr);
        CHECK(find_command<me::backend::ClearTarget>(execute()) == nullptr);
    }

    // Depth views, and the slices travel with OMSetRenderTargets.
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
    dsv.Texture2DArray = {1, 2, 1};
    device->CreateDepthStencilView(depth, &dsv, dsv_at(0));
    dsv.Texture2DArray = {0, 0, 3};
    device->CreateDepthStencilView(depth, &dsv, dsv_at(1)); // a layered depth view
    dsv.Texture2DArray = {0, 0, 0};
    device->CreateDepthStencilView(depth, &dsv, dsv_at(3)); // an empty range
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    dsv.Texture2D.MipSlice = 3;
    device->CreateDepthStencilView(depth, &dsv, dsv_at(2)); // mip past the chain
    list->ClearDepthStencilView(dsv_at(0), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    auto* clear_depth = find_command<me::backend::ClearDepth>(execute());
    CHECK(clear_depth != nullptr && clear_depth->slice.mip == 1 && clear_depth->slice.layer == 2);
    list->ClearDepthStencilView(dsv_at(1), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    clear_depth = find_command<me::backend::ClearDepth>(execute());
    CHECK(clear_depth != nullptr && clear_depth->slice.layer == 0 &&
          clear_depth->slice.layer_count == 3);
    for (UINT i : {2u, 3u}) {
        list->ClearDepthStencilView(dsv_at(i), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        CHECK(find_command<me::backend::ClearDepth>(execute()) == nullptr);
    }
    const D3D12_CPU_DESCRIPTOR_HANDLE colors[] = {rtv_at(0), rtv_at(2)};
    const D3D12_CPU_DESCRIPTOR_HANDLE depth_handle = dsv_at(0);
    list->OMSetRenderTargets(2, colors, FALSE, &depth_handle);
    const auto* targets = find_command<me::backend::SetRenderTargets>(execute());
    CHECK(targets != nullptr && targets->color_slices.size() == 2 &&
          targets->color_slices[0].mip == 2 && targets->color_slices[0].layer == 3 &&
          targets->color_slices[1].mip == 1 && targets->color_slices[1].layer == 0 &&
          targets->depth_slice.mip == 1 && targets->depth_slice.layer == 2);

    // Unordered access views of an array: a range of layers at one mip, and a plain view of an
    // array texture reads layer 0.
    D3D12_DESCRIPTOR_HEAP_DESC uav_heap_desc{};
    uav_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    uav_heap_desc.NumDescriptors = 4;
    uav_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* uav_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&uav_heap_desc, IID_PPV_ARGS(&uav_heap)) == S_OK);
    const UINT ustep =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto uav_at = [&](UINT i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = uav_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += size_t{i} * ustep;
        return h;
    };
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    uav.Texture2DArray = {1, 1, 2, 0};
    device->CreateUnorderedAccessView(color, nullptr, &uav, uav_at(0));
    uav.Texture2DArray = {0, 2, UINT_MAX, 0};
    device->CreateUnorderedAccessView(color, nullptr, &uav, uav_at(1));
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uav.Texture2D = {2, 0};
    device->CreateUnorderedAccessView(color, nullptr, &uav, uav_at(2));
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    uav.Texture2DArray = {0, 3, 2, 0}; // runs past the layers: null
    device->CreateUnorderedAccessView(color, nullptr, &uav, uav_at(3));

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 4;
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
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {uav_heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, uav_heap->GetGPUDescriptorHandleForHeapStart());
    auto stream = execute();
    CHECK(stream->commands.size() == 3);
    const auto& a = std::get<me::backend::SetTexture>(stream->commands[0]);
    CHECK(a.first_mip == 1 && a.mip_count == 1 && a.first_layer == 1 && a.layer_count == 2 &&
          a.dimension == 1);
    const auto& b = std::get<me::backend::SetTexture>(stream->commands[1]);
    CHECK(b.first_layer == 2 && b.layer_count == 2 && b.dimension == 1);
    const auto& c = std::get<me::backend::SetTexture>(stream->commands[2]);
    CHECK(c.first_mip == 2 && c.first_layer == 0 && c.layer_count == 1 && c.dimension == 0);

    CHECK(root->Release() == 0);
    CHECK(uav_heap->Release() == 0);
    CHECK(dsv_heap->Release() == 0);
    CHECK(rtv_heap->Release() == 0);
    CHECK(depth->Release() == 0);
    CHECK(color->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
