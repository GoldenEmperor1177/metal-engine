#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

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

void test_depth_and_indices() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 64;
    desc.Height = 64;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_D32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    ID3D12Resource* depth = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                          IID_PPV_ARGS(&depth)) == S_OK);
    CHECK(fake_log().textures.back().render_target &&
          fake_log().textures.back().format == DXGI_FORMAT_D32_FLOAT);
    // The depth flag needs a depth format, and a depth format needs the flag.
    D3D12_RESOURCE_DESC no_flag = desc;
    no_flag.Flags = D3D12_RESOURCE_FLAG_NONE;
    ID3D12Resource* rejected = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &no_flag,
                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                          IID_PPV_ARGS(&rejected)) == E_INVALIDARG);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heap_desc.NumDescriptors = 2;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateDepthStencilView(depth, nullptr, dsv);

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

    // Clearing: only the depth flag clears, and the value is clamped.
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.5f, 0, 0, nullptr);
    const auto* clear = find_command<me::backend::ClearDepth>(execute());
    CHECK(clear != nullptr && clear->depth == 0.5f && clear->texture != nullptr);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 7.0f, 0, 0, nullptr);
    clear = find_command<me::backend::ClearDepth>(execute());
    CHECK(clear != nullptr && clear->depth == 1.0f);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, -3.0f, 0, 0, nullptr);
    clear = find_command<me::backend::ClearDepth>(execute());
    CHECK(clear != nullptr && clear->depth == 0.0f);
    // The depth only format has no stencil to clear, so this does nothing.
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_STENCIL, 0.5f, 7, 0, nullptr);
    CHECK(find_command<me::backend::ClearDepth>(execute()) == nullptr);
    // A null descriptor, a descriptor of the wrong kind, and a poisoned flag value do nothing.
    list->ClearDepthStencilView({0}, D3D12_CLEAR_FLAG_DEPTH, 0.5f, 0, 0, nullptr);
    CHECK(find_command<me::backend::ClearDepth>(execute()) == nullptr);

    // The depth target travels with the render targets.
    list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    const auto* targets = find_command<me::backend::SetRenderTargets>(execute());
    CHECK(targets != nullptr && targets->depth != nullptr && targets->colors.empty());
    list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    targets = find_command<me::backend::SetRenderTargets>(execute());
    CHECK(targets != nullptr && targets->depth == nullptr);

    // Views the layer cannot represent become null descriptors.
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_D16_UNORM;
    view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device->CreateDepthStencilView(depth, &view, dsv);
    list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    CHECK(find_command<me::backend::SetRenderTargets>(execute())->depth == nullptr);
    // A read-only view binds as the depth target but cannot be cleared through.
    view.Format = DXGI_FORMAT_UNKNOWN;
    view.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    device->CreateDepthStencilView(depth, &view, dsv);
    list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    CHECK(find_command<me::backend::SetRenderTargets>(execute())->depth != nullptr);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.5f, 0, 0, nullptr);
    CHECK(find_command<me::backend::ClearDepth>(execute()) == nullptr);
    const uint32_t unknown_flags = 0x80;
    std::memcpy(&view.Flags, &unknown_flags, sizeof unknown_flags);
    device->CreateDepthStencilView(depth, &view, dsv);
    list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    CHECK(find_command<me::backend::SetRenderTargets>(execute())->depth == nullptr);
    std::memset(&view.ViewDimension, 0xAB, sizeof(view.ViewDimension));
    view.Flags = D3D12_DSV_FLAG_NONE;
    device->CreateDepthStencilView(depth, &view, dsv);
    list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    CHECK(find_command<me::backend::SetRenderTargets>(execute())->depth == nullptr);
    device->CreateDepthStencilView(nullptr, nullptr, dsv);
    device->CreateDepthStencilView(depth, nullptr, {0});

    // A depth and stencil texture clears either plane or both.
    D3D12_RESOURCE_DESC stencil_desc = desc;
    stencil_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    ID3D12Resource* stencil_texture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &stencil_desc,
                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                          IID_PPV_ARGS(&stencil_texture)) == S_OK);
    D3D12_CPU_DESCRIPTOR_HANDLE stencil_dsv = dsv;
    stencil_dsv.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    device->CreateDepthStencilView(stencil_texture, nullptr, stencil_dsv);
    list->ClearDepthStencilView(stencil_dsv, D3D12_CLEAR_FLAG_STENCIL, 0.5f, 42, 0, nullptr);
    clear = find_command<me::backend::ClearDepth>(execute());
    CHECK(clear != nullptr && !clear->clear_depth && clear->clear_stencil && clear->stencil == 42);
    // Both planes at once; the flags are combined bit by bit, as D3D12 programs do.
    D3D12_CLEAR_FLAGS both;
    const uint32_t both_bits = D3D12_CLEAR_FLAG_DEPTH + D3D12_CLEAR_FLAG_STENCIL;
    std::memcpy(&both, &both_bits, sizeof(both));
    list->ClearDepthStencilView(stencil_dsv, both, 0.25f, 3, 0, nullptr);
    clear = find_command<me::backend::ClearDepth>(execute());
    CHECK(clear != nullptr && clear->clear_depth && clear->clear_stencil && clear->depth == 0.25f);
    CHECK(stencil_texture->Release() == 0);
    list->OMSetStencilRef(77);
    const auto* reference = find_command<me::backend::SetStencilReference>(execute());
    CHECK(reference != nullptr && reference->value == 77);

    // The blend factor: a null pointer restores white.
    const float factor[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    list->OMSetBlendFactor(factor);
    const auto* blend = find_command<me::backend::SetBlendFactor>(execute());
    CHECK(blend != nullptr && blend->color[0] == 0.25f && blend->color[2] == 0.75f);
    list->OMSetBlendFactor(nullptr);
    blend = find_command<me::backend::SetBlendFactor>(execute());
    CHECK(blend != nullptr && blend->color[0] == 1.0f && blend->color[3] == 1.0f);

    // Index buffers.
    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 1024;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* indices = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&indices)) == S_OK);
    D3D12_INDEX_BUFFER_VIEW index_view{};
    index_view.BufferLocation = indices->GetGPUVirtualAddress() + 64;
    index_view.SizeInBytes = 512;
    index_view.Format = DXGI_FORMAT_R16_UINT;
    list->IASetIndexBuffer(&index_view);
    list->DrawIndexedInstanced(6, 2, 3, -4, 1);
    auto stream = execute();
    const auto* set = find_command<me::backend::SetIndexBuffer>(stream);
    CHECK(set != nullptr && set->offset == 64 && !set->wide);
    const auto* draw = find_command<me::backend::DrawIndexed>(stream);
    CHECK(draw != nullptr && draw->index_count == 6 && draw->instance_count == 2 &&
          draw->first_index == 3 && draw->base_vertex == -4 && draw->first_instance == 1);
    index_view.Format = DXGI_FORMAT_R32_UINT;
    list->IASetIndexBuffer(&index_view);
    set = find_command<me::backend::SetIndexBuffer>(execute());
    CHECK(set != nullptr && set->wide);
    // Bad formats, unknown addresses and null views are ignored.
    index_view.Format = DXGI_FORMAT_R8_UINT;
    list->IASetIndexBuffer(&index_view);
    index_view.Format = DXGI_FORMAT_R16_UINT;
    index_view.BufferLocation = 12345;
    list->IASetIndexBuffer(&index_view);
    list->IASetIndexBuffer(nullptr);
    std::memset(&index_view.Format, 0xAB, sizeof(index_view.Format));
    index_view.BufferLocation = indices->GetGPUVirtualAddress();
    list->IASetIndexBuffer(&index_view);
    CHECK(find_command<me::backend::SetIndexBuffer>(execute()) == nullptr);

    CHECK(indices->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(depth->Release() == 0);
    CHECK(device->Release() == 0);
}
