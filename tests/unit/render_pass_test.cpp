#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

template <typename T> int index_of(const std::shared_ptr<const me::backend::CommandStream>& s) {
    int at = 0;
    for (const auto& command : s->commands) {
        if (std::holds_alternative<T>(command)) {
            return at;
        }
        ++at;
    }
    return -1;
}

template <typename T> int count_of(const std::shared_ptr<const me::backend::CommandStream>& s) {
    int n = 0;
    for (const auto& command : s->commands) {
        n += std::holds_alternative<T>(command) ? 1 : 0;
    }
    return n;
}

// The test plays a program with a bug, so the sanitizer is told not to object to the bad value.
__attribute__((no_sanitize("enum"))) D3D12_RENDER_PASS_FLAGS pass_flags_of(uint32_t bits) {
    D3D12_RENDER_PASS_FLAGS flags;
    std::memcpy(&flags, &bits, sizeof flags);
    return flags;
}

D3D12_RESOURCE_FLAGS flags_of(uint32_t bits) {
    D3D12_RESOURCE_FLAGS flags;
    std::memcpy(&flags, &bits, sizeof flags);
    return flags;
}

} // namespace

void test_render_passes() {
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
    ID3D12GraphicsCommandList* plain = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&plain)) == S_OK);
    // The list answers for versions 1 to 8, and not for 9.
    ID3D12GraphicsCommandList4* list = nullptr;
    ID3D12GraphicsCommandList1* one = nullptr;
    ID3D12GraphicsCommandList8* eight = nullptr;
    ID3D12GraphicsCommandList9* nine = nullptr;
    CHECK(plain->QueryInterface(IID_PPV_ARGS(&list)) == S_OK);
    CHECK(plain->QueryInterface(IID_PPV_ARGS(&one)) == S_OK);
    CHECK(plain->QueryInterface(IID_PPV_ARGS(&eight)) == S_OK);
    CHECK(plain->QueryInterface(IID_PPV_ARGS(&nine)) == E_NOINTERFACE && nine == nullptr);
    eight->Release();
    one->Release();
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
    auto texture = [&](DXGI_FORMAT format, UINT samples, uint32_t flags) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = 16;
        d.Height = 16;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = format;
        d.SampleDesc.Count = samples;
        d.Flags = flags_of(flags);
        ID3D12Resource* resource = nullptr;
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&resource)) == S_OK);
        return resource;
    };
    ID3D12Resource* multisampled =
        texture(DXGI_FORMAT_R8G8B8A8_UNORM, 4, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    ID3D12Resource* resolved =
        texture(DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    ID3D12Resource* depth =
        texture(DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 4, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)) == S_OK);
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    ID3D12DescriptorHeap* dsv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&dsv_heap)) == S_OK);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(multisampled, nullptr, rtv);
    device->CreateDepthStencilView(depth, nullptr, dsv);

    const auto clear_with = [](const float color[4]) {
        D3D12_RENDER_PASS_BEGINNING_ACCESS access{};
        access.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR;
        std::memcpy(access.Clear.ClearValue.Color, color, 16);
        return access;
    };
    const float red[4] = {1, 0, 0, 1};

    // A pass that clears both targets, then keeps them: clears first, then the targets are set.
    D3D12_RENDER_PASS_RENDER_TARGET_DESC target{};
    target.cpuDescriptor = rtv;
    target.BeginningAccess = clear_with(red);
    target.EndingAccess.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE;
    D3D12_RENDER_PASS_DEPTH_STENCIL_DESC depth_target{};
    depth_target.cpuDescriptor = dsv;
    depth_target.DepthBeginningAccess.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR;
    depth_target.DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth = 0.5f;
    depth_target.StencilBeginningAccess.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR;
    depth_target.StencilBeginningAccess.Clear.ClearValue.DepthStencil.Stencil = 7;
    depth_target.DepthEndingAccess.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD;
    depth_target.StencilEndingAccess.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD;
    list->BeginRenderPass(1, &target, &depth_target, D3D12_RENDER_PASS_FLAG_NONE);
    list->EndRenderPass();
    auto stream = execute();
    CHECK(count_of<me::backend::ClearTarget>(stream) == 1);
    CHECK(count_of<me::backend::ClearDepth>(stream) == 1);
    CHECK(count_of<me::backend::SetRenderTargets>(stream) == 1);
    CHECK(index_of<me::backend::ClearTarget>(stream) <
          index_of<me::backend::SetRenderTargets>(stream));
    for (const auto& command : stream->commands) {
        if (const auto* clear = std::get_if<me::backend::ClearTarget>(&command)) {
            CHECK(clear->color[0] == 1.0f && clear->color[1] == 0.0f && clear->color[3] == 1.0f);
        }
        if (const auto* clear = std::get_if<me::backend::ClearDepth>(&command)) {
            CHECK(clear->clear_depth && clear->clear_stencil && clear->depth == 0.5f &&
                  clear->stencil == 7);
        }
        if (const auto* set = std::get_if<me::backend::SetRenderTargets>(&command)) {
            CHECK(set->colors.size() == 1 && set->depth != nullptr);
        }
    }

    // Preserving what is there clears nothing; depth only clears the part that is asked for.
    target.BeginningAccess.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE;
    depth_target.StencilBeginningAccess.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE;
    list->BeginRenderPass(1, &target, &depth_target, D3D12_RENDER_PASS_FLAG_ALLOW_UAV_WRITES);
    list->EndRenderPass();
    stream = execute();
    CHECK(count_of<me::backend::ClearTarget>(stream) == 0);
    CHECK(count_of<me::backend::ClearDepth>(stream) == 1);
    for (const auto& command : stream->commands) {
        if (const auto* clear = std::get_if<me::backend::ClearDepth>(&command)) {
            CHECK(clear->clear_depth && !clear->clear_stencil);
        }
    }

    // A resolve at the end happens at EndRenderPass, not before.
    D3D12_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS part{};
    target.EndingAccess.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_RESOLVE;
    target.EndingAccess.Resolve.pSrcResource = multisampled;
    target.EndingAccess.Resolve.pDstResource = resolved;
    target.EndingAccess.Resolve.SubresourceCount = 1;
    target.EndingAccess.Resolve.pSubresourceParameters = &part;
    target.EndingAccess.Resolve.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    target.EndingAccess.Resolve.ResolveMode = D3D12_RESOLVE_MODE_AVERAGE;
    list->BeginRenderPass(1, &target, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
    list->DrawInstanced(3, 1, 0, 0);
    list->EndRenderPass();
    stream = execute();
    CHECK(count_of<me::backend::ResolveTexture>(stream) == 1);
    CHECK(index_of<me::backend::ResolveTexture>(stream) >
          index_of<me::backend::SetRenderTargets>(stream));

    // A second begin inside a pass, an end with no begin and too many targets all do nothing.
    list->BeginRenderPass(1, &target, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
    list->BeginRenderPass(1, &target, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
    list->EndRenderPass();
    list->EndRenderPass();
    stream = execute();
    CHECK(count_of<me::backend::SetRenderTargets>(stream) == 1);
    list->BeginRenderPass(9, &target, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
    list->BeginRenderPass(1, nullptr, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
    list->BeginRenderPass(1, &target, nullptr, pass_flags_of(0x40));
    stream = execute();
    CHECK(count_of<me::backend::SetRenderTargets>(stream) == 0);
    // A list cannot be closed inside a pass.
    list->BeginRenderPass(1, &target, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
    CHECK(list->Close() == E_FAIL);
    list->EndRenderPass();
    stream = execute();

    // Writes of a value straight into a buffer: one four byte copy each, and none for a bad
    // address.
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 64;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);
    const D3D12_GPU_VIRTUAL_ADDRESS base = buffer->GetGPUVirtualAddress();
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER writes[4] = {
        {base + 8, 0xABCD1234}, {base + 62, 1}, {base + 2, 2}, {base + 60, 0x55}};
    list->WriteBufferImmediate(4, writes, nullptr);
    stream = execute();
    CHECK(count_of<me::backend::CopyBuffer>(stream) == 2); // the other two are off the end or odd
    for (const auto& command : stream->commands) {
        if (const auto* copy = std::get_if<me::backend::CopyBuffer>(&command)) {
            CHECK(copy->size == 4);
            uint32_t value = 0;
            std::memcpy(&value, copy->source->data(), 4);
            CHECK((copy->destination_offset == 8 && value == 0xABCD1234) ||
                  (copy->destination_offset == 60 && value == 0x55));
        }
    }
    list->WriteBufferImmediate(0, writes, nullptr);
    list->WriteBufferImmediate(1, nullptr, nullptr);
    stream = execute();
    CHECK(count_of<me::backend::CopyBuffer>(stream) == 0);

    buffer->Release();
    dsv_heap->Release();
    rtv_heap->Release();
    depth->Release();
    resolved->Release();
    multisampled->Release();
    list->Release();
    plain->Release();
    allocator->Release();
    queue->Release();
    device->Release();
}
