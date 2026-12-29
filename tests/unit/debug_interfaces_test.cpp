// The debug interfaces: device removed extended data, and DXGI's debug and information queue.
#include <dxgidebug.h>

#include <cstring>
#include <memory>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_debug_interfaces() {
    auto gpu = std::make_shared<FakeGpu>("debug", 11);
    fake_gpus().assign({gpu});
    fake_log() = {};

    // DRED settings come from D3D12GetInterface, before the device.
    ID3D12DeviceRemovedExtendedDataSettings2* settings = nullptr;
    CHECK(D3D12GetInterface(CLSID_D3D12DeviceRemovedExtendedData, IID_PPV_ARGS(&settings)) == S_OK);
    settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    settings->SetWatsonDumpEnablement(D3D12_DRED_ENABLEMENT_SYSTEM_CONTROLLED);
    settings->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    settings->UseMarkersOnlyAutoBreadcrumbs(TRUE);
    CHECK(settings->Release() == 0);

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    ID3D12DeviceRemovedExtendedData2* data = nullptr;
    CHECK(device->QueryInterface(IID_PPV_ARGS(&data)) == S_OK);
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs{};
    D3D12_DRED_PAGE_FAULT_OUTPUT faults{};
    // Nothing is available until the device is removed.
    CHECK(data->GetAutoBreadcrumbsOutput(&breadcrumbs) == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
    CHECK(data->GetPageFaultAllocationOutput(&faults) == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
    CHECK(data->GetDeviceState() == D3D12_DRED_DEVICE_STATE_UNKNOWN);
    CHECK(data->GetAutoBreadcrumbsOutput(nullptr) == E_INVALIDARG);
    gpu->removed = static_cast<uint32_t>(DXGI_ERROR_DEVICE_HUNG);
    CHECK(data->GetAutoBreadcrumbsOutput(&breadcrumbs) == S_OK);
    CHECK(breadcrumbs.pHeadAutoBreadcrumbNode == nullptr);
    CHECK(data->GetPageFaultAllocationOutput(&faults) == S_OK);
    CHECK(faults.PageFaultVA == 0);
    CHECK(data->GetDeviceState() == D3D12_DRED_DEVICE_STATE_HUNG);
    CHECK(data->Release() == 0);
    CHECK(device->Release() == 0);

    // The live object report and the leak tracking switch.
    IDXGIDebug1* debug = nullptr;
    CHECK(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&debug)) == S_OK);
    CHECK(debug->ReportLiveObjects(DXGI_DEBUG_ALL, DXGI_DEBUG_RLO_ALL) == S_OK);
    CHECK(!debug->IsLeakTrackingEnabledForThread());
    debug->EnableLeakTrackingForThread();
    CHECK(debug->IsLeakTrackingEnabledForThread());
    CHECK(debug->Release() == 0);
    CHECK(DXGIGetDebugInterface1(1, IID_PPV_ARGS(&debug)) == E_INVALIDARG);

    // The information queue keeps what the program adds, up to its limit.
    IDXGIInfoQueue* queue = nullptr;
    CHECK(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&queue)) == S_OK);
    queue->ClearStoredMessages(DXGI_DEBUG_ALL);
    CHECK(queue->GetNumStoredMessages(DXGI_DEBUG_ALL) == 0);
    CHECK(queue->AddApplicationMessage(DXGI_INFO_QUEUE_MESSAGE_SEVERITY_WARNING, "a warning") ==
          S_OK);
    CHECK(queue->GetNumStoredMessages(DXGI_DEBUG_ALL) == 1);
    SIZE_T length = 0;
    CHECK(queue->GetMessage(DXGI_DEBUG_ALL, 0, nullptr, &length) == S_OK);
    std::vector<unsigned char> storage(length);
    auto* message = reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(storage.data());
    CHECK(queue->GetMessage(DXGI_DEBUG_ALL, 0, message, &length) == S_OK);
    CHECK(std::strcmp(message->pDescription, "a warning") == 0);
    CHECK(message->Severity == DXGI_INFO_QUEUE_MESSAGE_SEVERITY_WARNING);
    CHECK(queue->GetMessage(DXGI_DEBUG_ALL, 5, message, &length) == E_INVALIDARG);
    CHECK(queue->SetMessageCountLimit(DXGI_DEBUG_ALL, 1) == S_OK);
    CHECK(queue->AddApplicationMessage(DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR, "dropped") == S_OK);
    CHECK(queue->GetNumStoredMessages(DXGI_DEBUG_ALL) == 1);
    CHECK(queue->GetNumMessagesDiscardedByMessageCountLimit(DXGI_DEBUG_ALL) == 1);
    CHECK(queue->PushEmptyStorageFilter(DXGI_DEBUG_ALL) == S_OK);
    CHECK(queue->GetStorageFilterStackSize(DXGI_DEBUG_ALL) == 1);
    queue->PopStorageFilter(DXGI_DEBUG_ALL);
    CHECK(queue->GetStorageFilterStackSize(DXGI_DEBUG_ALL) == 0);
    queue->ClearStoredMessages(DXGI_DEBUG_ALL);
    CHECK(queue->SetMessageCountLimit(DXGI_DEBUG_ALL,
                                      DXGI_INFO_QUEUE_DEFAULT_MESSAGE_COUNT_LIMIT) == S_OK);
    queue->Release();
}
