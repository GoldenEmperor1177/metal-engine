#include <dxgi1_4.h>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "d3d12/child.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

int count_of(IUnknown* object) {
    return dynamic_cast<me::d3d12::Residency*>(object)->residency_count();
}

} // namespace

void test_residency_and_barriers() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 7)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 256;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);

    // Objects start resident. Evict and MakeResident are counted, and an eviction of an object
    // that is not resident changes nothing.
    ID3D12Pageable* both[] = {buffer, heap};
    CHECK(count_of(buffer) == 1 && count_of(heap) == 1);
    CHECK(device->Evict(2, both) == S_OK);
    CHECK(count_of(buffer) == 0 && count_of(heap) == 0);
    CHECK(device->Evict(1, both) == S_OK);
    CHECK(count_of(buffer) == 0);
    CHECK(device->MakeResident(2, both) == S_OK);
    CHECK(device->MakeResident(1, both) == S_OK);
    CHECK(count_of(buffer) == 2 && count_of(heap) == 1);
    CHECK(device->Evict(1, both) == S_OK);
    CHECK(device->Evict(1, both) == S_OK);
    CHECK(count_of(buffer) == 0);
    CHECK(device->MakeResident(2, both) == S_OK);
    CHECK(count_of(buffer) == 1 && count_of(heap) == 2);

    // Nothing at all is fine; a list with a missing object, or no list, changes nothing.
    CHECK(device->MakeResident(0, nullptr) == S_OK && device->Evict(0, nullptr) == S_OK);
    ID3D12Pageable* with_hole[] = {buffer, nullptr};
    CHECK(device->Evict(2, with_hole) == E_INVALIDARG);
    CHECK(device->MakeResident(2, with_hole) == E_INVALIDARG);
    CHECK(device->Evict(1, nullptr) == E_INVALIDARG);
    CHECK(count_of(buffer) == 1);

    // Barriers need no work on Apple GPUs, which track hazards themselves. Every kind is accepted,
    // including nothing and a null pointer with a count of zero, and none reaches the backend.
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);
    D3D12_RESOURCE_BARRIER barriers[3] = {};
    barriers[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[0].Transition.pResource = buffer;
    barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_GENERIC_READ;
    barriers[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barriers[1].UAV.pResource = buffer;
    barriers[2].Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    list->ResourceBarrier(3, barriers);
    list->ResourceBarrier(0, nullptr);
    CHECK(list->Close() == S_OK);
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    CHECK(fake_log().executed.back()->commands.empty());

    // The reservation belongs to the GPU, so a second adapter object sees it. Only half of the
    // working set (4096 bytes here) can be reserved, and only in the local segment group.
    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)) == S_OK);
    IDXGIAdapter3* first = nullptr;
    IDXGIAdapter3* again = nullptr;
    CHECK(factory->EnumAdapters1(0, reinterpret_cast<IDXGIAdapter1**>(&first)) == S_OK);
    CHECK(factory->EnumAdapters1(0, reinterpret_cast<IDXGIAdapter1**>(&again)) == S_OK);
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    CHECK(first->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info) == S_OK);
    CHECK(info.AvailableForReservation == 2048 && info.CurrentReservation == 0);
    CHECK(first->SetVideoMemoryReservation(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, 1024) == S_OK);
    CHECK(again->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info) == S_OK);
    CHECK(info.CurrentReservation == 1024);
    CHECK(first->SetVideoMemoryReservation(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, 2049) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(first->SetVideoMemoryReservation(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, 1) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(first->SetVideoMemoryReservation(1, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, 0) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(again->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info) == S_OK);
    CHECK(info.CurrentReservation == 1024); // the refused calls changed nothing
    CHECK(first->SetVideoMemoryReservation(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, 0) == S_OK);
    CHECK(again->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info) == S_OK);
    CHECK(info.CurrentReservation == 0);

    // Budget notifications: an event and a cookie; nothing without an event or a cookie.
    DWORD cookie = 0;
    HANDLE event = reinterpret_cast<HANDLE>(0x10);
    CHECK(first->RegisterVideoMemoryBudgetChangeNotificationEvent(nullptr, &cookie) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(first->RegisterVideoMemoryBudgetChangeNotificationEvent(event, nullptr) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(first->RegisterVideoMemoryBudgetChangeNotificationEvent(event, &cookie) == S_OK);
    DWORD second_cookie = 0;
    CHECK(again->RegisterVideoMemoryBudgetChangeNotificationEvent(event, &second_cookie) == S_OK);
    CHECK(cookie != 0 && second_cookie != cookie);
    first->UnregisterVideoMemoryBudgetChangeNotification(cookie);
    first->UnregisterVideoMemoryBudgetChangeNotification(cookie); // twice is harmless
    again->UnregisterVideoMemoryBudgetChangeNotification(second_cookie);

    CHECK(again->Release() == 0);
    CHECK(first->Release() == 0);
    CHECK(factory->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(buffer->Release() == 0);
    CHECK(device->Release() == 0);
}
