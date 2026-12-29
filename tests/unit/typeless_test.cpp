#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "core/format.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_typeless() {
    CHECK(me::storage_format(DXGI_FORMAT_R32_TYPELESS, true) == DXGI_FORMAT_D32_FLOAT);
    CHECK(me::storage_format(DXGI_FORMAT_R32_TYPELESS, false) == DXGI_FORMAT_R32_FLOAT);
    CHECK(me::storage_format(DXGI_FORMAT_R16_TYPELESS, false) == DXGI_FORMAT_R16_UNORM);
    CHECK(me::storage_format(DXGI_FORMAT_R24G8_TYPELESS, true) == DXGI_FORMAT_D24_UNORM_S8_UINT);
    CHECK(me::storage_format(DXGI_FORMAT_B8G8R8A8_TYPELESS, false) == DXGI_FORMAT_B8G8R8A8_UNORM);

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
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    auto make = [&](DXGI_FORMAT format, uint32_t flag_bits) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = 16;
        d.Height = 16;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = format;
        d.SampleDesc.Count = 1;
        std::memcpy(&d.Flags, &flag_bits, sizeof flag_bits);
        ID3D12Resource* resource = nullptr;
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&resource)) == S_OK);
        return resource;
    };

    // The backend gets the stored format; the resource still reports the typeless one.
    ID3D12Resource* depth = make(DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    CHECK(fake_log().textures.back().format == DXGI_FORMAT_D32_FLOAT &&
          !fake_log().textures.back().reinterpret);
    CHECK(depth->GetDesc().Format == DXGI_FORMAT_R32_TYPELESS);
    ID3D12Resource* stencil =
        make(DXGI_FORMAT_R24G8_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    ID3D12Resource* color =
        make(DXGI_FORMAT_R8G8B8A8_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    CHECK(fake_log().textures.back().format == DXGI_FORMAT_R8G8B8A8_UNORM &&
          fake_log().textures.back().reinterpret);
    ID3D12Resource* plain =
        make(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);

    ID3D12Resource* single =
        make(DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    CHECK(fake_log().textures.back().format == DXGI_FORMAT_R32_FLOAT);
    ID3D12Resource* half = make(DXGI_FORMAT_R16_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    CHECK(fake_log().textures.back().format == DXGI_FORMAT_R16_UNORM);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* shader_views = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&shader_views)) == S_OK);
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    ID3D12DescriptorHeap* depth_views = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&depth_views)) == S_OK);
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap* target_views = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&target_views)) == S_OK);

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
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

    // The format override of the bound shader view, or -1 when the view was refused.
    auto read_as = [&](ID3D12Resource* resource, DXGI_FORMAT format) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = format;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(resource, &view,
                                         shader_views->GetCPUDescriptorHandleForHeapStart());
        list->SetComputeRootSignature(root);
        ID3D12DescriptorHeap* heaps[] = {shader_views};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootDescriptorTable(0, shader_views->GetGPUDescriptorHandleForHeapStart());
        auto stream = execute();
        for (const auto& command : stream->commands) {
            if (const auto* set = std::get_if<me::backend::SetTexture>(&command)) {
                return static_cast<int>(set->format);
            }
        }
        return -1;
    };
    CHECK(read_as(depth, DXGI_FORMAT_R32_FLOAT) == 0);
    CHECK(read_as(depth, DXGI_FORMAT_R32_UINT) == -1);
    CHECK(read_as(depth, DXGI_FORMAT_D32_FLOAT) == -1);
    CHECK(read_as(depth, DXGI_FORMAT_UNKNOWN) == -1);
    CHECK(read_as(stencil, DXGI_FORMAT_R24_UNORM_X8_TYPELESS) == -1); // not supported yet
    CHECK(read_as(color, DXGI_FORMAT_R8G8B8A8_UNORM) == 0);
    CHECK(read_as(color, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    CHECK(read_as(color, DXGI_FORMAT_B8G8R8A8_UNORM) == -1);
    CHECK(read_as(color, DXGI_FORMAT_UNKNOWN) == -1);
    CHECK(read_as(plain, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) == -1); // only a typeless texture

    CHECK(read_as(single, DXGI_FORMAT_R32_FLOAT) == 0);
    CHECK(read_as(half, DXGI_FORMAT_R16_UNORM) == 0);
    CHECK(read_as(half, DXGI_FORMAT_R16_FLOAT) == -1); // one concrete format per texture

    // Depth views: the stored depth format, read-only or not.
    auto depth_bound = [&](ID3D12Resource* resource, DXGI_FORMAT format, uint32_t flag_bits) {
        D3D12_DEPTH_STENCIL_VIEW_DESC view{};
        view.Format = format;
        view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        std::memcpy(&view.Flags, &flag_bits, sizeof flag_bits);
        const auto handle = depth_views->GetCPUDescriptorHandleForHeapStart();
        device->CreateDepthStencilView(resource, &view, handle);
        list->OMSetRenderTargets(0, nullptr, FALSE, &handle);
        auto stream = execute();
        for (const auto& command : stream->commands) {
            if (const auto* set = std::get_if<me::backend::SetRenderTargets>(&command)) {
                return set->depth != nullptr;
            }
        }
        return false;
    };
    CHECK(depth_bound(depth, DXGI_FORMAT_D32_FLOAT, D3D12_DSV_FLAG_NONE));
    CHECK(depth_bound(depth, DXGI_FORMAT_D32_FLOAT, D3D12_DSV_FLAG_READ_ONLY_DEPTH));
    CHECK(depth_bound(stencil, DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12_DSV_FLAG_READ_ONLY_STENCIL));
    CHECK(!depth_bound(depth, DXGI_FORMAT_D16_UNORM, D3D12_DSV_FLAG_NONE));
    CHECK(!depth_bound(depth, DXGI_FORMAT_UNKNOWN, D3D12_DSV_FLAG_NONE));
    CHECK(!depth_bound(color, DXGI_FORMAT_D32_FLOAT, D3D12_DSV_FLAG_NONE));

    // Render views: the stored color format only.
    auto target_bound = [&](ID3D12Resource* resource, DXGI_FORMAT format) {
        D3D12_RENDER_TARGET_VIEW_DESC view{};
        view.Format = format;
        view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        const auto handle = target_views->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(resource, &view, handle);
        const float black[4] = {0, 0, 0, 0};
        list->ClearRenderTargetView(handle, black, 0, nullptr);
        return !execute()->commands.empty();
    };
    CHECK(target_bound(color, DXGI_FORMAT_R8G8B8A8_UNORM));
    // The sRGB form of a typeless RGBA8 texture is a view of it too.
    CHECK(target_bound(color, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB));
    CHECK(!target_bound(color, DXGI_FORMAT_UNKNOWN));

    // A typeless texture copies to and from its concrete format.
    list->CopyResource(plain, color);
    auto stream = execute();
    CHECK(stream->commands.size() == 1 &&
          std::holds_alternative<me::backend::CopyTexture>(stream->commands[0]));

    CHECK(root->Release() == 0);
    CHECK(target_views->Release() == 0);
    CHECK(depth_views->Release() == 0);
    CHECK(shader_views->Release() == 0);
    for (ID3D12Resource* resource : {depth, stencil, color, plain, single, half}) {
        CHECK(resource->Release() == 0);
    }
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
