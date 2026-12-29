#include <dxgi1_4.h>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

size_t count_draws(const std::shared_ptr<const me::backend::CommandStream>& stream) {
    size_t draws = 0;
    for (const auto& command : stream->commands) {
        draws += std::holds_alternative<me::backend::Draw>(command) ? 1 : 0;
    }
    return draws;
}

} // namespace

void test_bundles() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);

    ID3D12CommandAllocator* direct_allocator = nullptr;
    ID3D12CommandAllocator* bundle_allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&direct_allocator)) == S_OK);
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_BUNDLE,
                                         IID_PPV_ARGS(&bundle_allocator)) == S_OK);

    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12GraphicsCommandList* bundle = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, direct_allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_BUNDLE, bundle_allocator, nullptr,
                                    IID_PPV_ARGS(&bundle)) == S_OK);
    CHECK(bundle->GetType() == D3D12_COMMAND_LIST_TYPE_BUNDLE);

    bundle->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    bundle->DrawInstanced(3, 1, 0, 0);

    // A bundle that is still open does not run.
    list->ExecuteBundle(bundle);
    CHECK(bundle->Close() == S_OK);

    // A bundle runs once per call, and its commands follow the ones recorded before it.
    list->DrawInstanced(6, 1, 0, 0);
    list->ExecuteBundle(bundle);
    list->ExecuteBundle(bundle);
    // A list cannot run itself, a bundle cannot run a bundle, and a null list is ignored.
    list->ExecuteBundle(list);
    list->ExecuteBundle(nullptr);
    CHECK(list->Close() == S_OK);

    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    CHECK(fake_log().executed.size() == 1);
    CHECK(count_draws(fake_log().executed.back()) == 3);

    // A bundle is reusable after the list that ran it is reset, and a reset bundle is empty.
    CHECK(list->Reset(direct_allocator, nullptr) == S_OK);
    list->ExecuteBundle(bundle);
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, lists);
    CHECK(count_draws(fake_log().executed.back()) == 1);

    CHECK(bundle->Reset(bundle_allocator, nullptr) == S_OK);
    CHECK(bundle->Close() == S_OK);
    CHECK(list->Reset(direct_allocator, nullptr) == S_OK);
    list->ExecuteBundle(bundle);
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, lists);
    CHECK(count_draws(fake_log().executed.back()) == 0);

    // Only a direct list runs bundles, and only a bundle can be run.
    ID3D12CommandAllocator* compute_allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                         IID_PPV_ARGS(&compute_allocator)) == S_OK);
    ID3D12GraphicsCommandList* compute = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, compute_allocator, nullptr,
                                    IID_PPV_ARGS(&compute)) == S_OK);
    CHECK(bundle->Reset(bundle_allocator, nullptr) == S_OK);
    bundle->DrawInstanced(3, 1, 0, 0);
    CHECK(bundle->Close() == S_OK);
    compute->ExecuteBundle(bundle);
    CHECK(compute->Close() == S_OK);
    ID3D12CommandList* compute_lists[] = {compute};
    queue->ExecuteCommandLists(1, compute_lists);
    CHECK(count_draws(fake_log().executed.back()) == 0);

    CHECK(list->Reset(direct_allocator, nullptr) == S_OK);
    ID3D12GraphicsCommandList* other = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, direct_allocator, nullptr,
                                    IID_PPV_ARGS(&other)) == S_OK);
    CHECK(other->Close() == S_OK);
    list->ExecuteBundle(other); // a direct list is not a bundle
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, lists);
    CHECK(count_draws(fake_log().executed.back()) == 0);

    other->Release();
    compute->Release();
    compute_allocator->Release();
    bundle->Release();
    list->Release();
    bundle_allocator->Release();
    direct_allocator->Release();
    queue->Release();
    device->Release();
}
