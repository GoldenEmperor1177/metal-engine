#include "dxgi/adapter.h"
#include "dxgi/output.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>

#include "core/com_util.h"

namespace me::dxgi {
namespace {

constexpr UINT kAppleVendorId = 0x106B;

template <typename Desc> void fill_common(Desc& desc, const backend::GpuDevice& gpu) {
    std::memset(&desc, 0, sizeof(desc));
    const std::string name = gpu.name();
    const size_t n = std::min(name.size(), std::size(desc.Description) - 1);
    for (size_t i = 0; i < n; ++i) {
        desc.Description[i] = static_cast<unsigned char>(name[i]) < 0x80
                                  ? static_cast<WCHAR>(name[i])
                                  : static_cast<WCHAR>('?');
    }
    desc.VendorId = kAppleVendorId;
    desc.DedicatedVideoMemory = static_cast<SIZE_T>(gpu.recommended_max_working_set());
    desc.AdapterLuid = adapter_luid(gpu);
}

} // namespace

LUID adapter_luid(const backend::GpuDevice& gpu) {
    const uint64_t id = gpu.registry_id();
    LUID luid;
    luid.LowPart = static_cast<ULONG>(id & 0xFFFFFFFFu);
    luid.HighPart = static_cast<LONG>(id >> 32);
    return luid;
}

Adapter::Adapter(IDXGIFactory4* parent, std::shared_ptr<backend::GpuDevice> gpu)
    : parent_(parent), gpu_(std::move(gpu)) {
    parent_->AddRef();
}

Adapter::~Adapter() {
    parent_->Release();
}

HRESULT Adapter::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr) {
        return kEPointer;
    }
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDXGIObject) ||
        same_iid(riid, IID_IDXGIAdapter) || same_iid(riid, IID_IDXGIAdapter1) ||
        same_iid(riid, IID_IDXGIAdapter2) || same_iid(riid, IID_IDXGIAdapter3)) {
        AddRef();
        *ppvObject = static_cast<IDXGIAdapter3*>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG Adapter::AddRef() {
    return refs_.add();
}

ULONG Adapter::Release() {
    const ULONG remaining = refs_.release();
    if (remaining == 0) {
        delete this;
    }
    return remaining;
}

HRESULT Adapter::SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) {
    HRESULT result = S_OK;
    private_data_.set(Name, DataSize, pData, &result);
    return result;
}

HRESULT Adapter::SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) {
    return private_data_.set_interface(Name, pUnknown);
}

HRESULT Adapter::GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) {
    return private_data_.get(Name, pDataSize, pData);
}

HRESULT Adapter::GetParent(REFIID riid, void** ppParent) {
    if (ppParent == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    return parent_->QueryInterface(riid, ppParent);
}

HRESULT Adapter::EnumOutputs(UINT Output, IDXGIOutput** ppOutput) {
    if (ppOutput == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *ppOutput = nullptr;
    std::vector<backend::DisplayInfo> displays = gpu_->displays();
    if (Output >= displays.size()) {
        return DXGI_ERROR_NOT_FOUND;
    }
    *ppOutput = new dxgi::Output(this, std::move(displays[Output]));
    return S_OK;
}

HRESULT Adapter::GetDesc(DXGI_ADAPTER_DESC* pDesc) {
    if (pDesc == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    fill_common(*pDesc, *gpu_);
    return S_OK;
}

HRESULT Adapter::CheckInterfaceSupport(REFGUID, LARGE_INTEGER*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Adapter::GetDesc1(DXGI_ADAPTER_DESC1* pDesc) {
    if (pDesc == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    fill_common(*pDesc, *gpu_);
    pDesc->Flags = DXGI_ADAPTER_FLAG_NONE;
    return S_OK;
}

HRESULT Adapter::GetDesc2(DXGI_ADAPTER_DESC2* pDesc) {
    if (pDesc == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    fill_common(*pDesc, *gpu_);
    pDesc->Flags = DXGI_ADAPTER_FLAG_NONE;
    pDesc->GraphicsPreemptionGranularity = DXGI_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    pDesc->ComputePreemptionGranularity = DXGI_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
    return S_OK;
}

HRESULT Adapter::RegisterHardwareContentProtectionTeardownStatusEvent(HANDLE, DWORD*) {
    return DXGI_ERROR_UNSUPPORTED;
}

void Adapter::UnregisterHardwareContentProtectionTeardownStatus(DWORD) {}

namespace {

// A reservation and the budget notification registrations belong to the GPU, not to the adapter
// object, since a program asks the factory for the adapter more than once.
struct VideoMemoryState {
    UINT64 reservation = 0;
    std::map<DWORD, HANDLE> listeners;
    DWORD next_cookie = 1;
};

std::mutex& video_memory_mutex() {
    static std::mutex mutex;
    return mutex;
}

VideoMemoryState& video_memory_state(uint64_t gpu_id) {
    static std::map<uint64_t, VideoMemoryState> states;
    return states[gpu_id];
}

// The unified memory of an Apple GPU is shared with the CPU; half of the working set can be
// reserved for the program.
UINT64 available_for_reservation(const backend::GpuDevice& gpu) {
    return gpu.recommended_max_working_set() / 2;
}

} // namespace

HRESULT Adapter::QueryVideoMemoryInfo(UINT NodeIndex, DXGI_MEMORY_SEGMENT_GROUP MemorySegmentGroup,
                                      DXGI_QUERY_VIDEO_MEMORY_INFO* pVideoMemoryInfo) {
    if (pVideoMemoryInfo == nullptr || NodeIndex != 0 ||
        (MemorySegmentGroup != DXGI_MEMORY_SEGMENT_GROUP_LOCAL &&
         MemorySegmentGroup != DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL)) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pVideoMemoryInfo = {};
    if (MemorySegmentGroup == DXGI_MEMORY_SEGMENT_GROUP_LOCAL) {
        pVideoMemoryInfo->Budget = gpu_->recommended_max_working_set();
        pVideoMemoryInfo->CurrentUsage = gpu_->current_allocated_size();
        pVideoMemoryInfo->AvailableForReservation = available_for_reservation(*gpu_);
        const std::lock_guard<std::mutex> lock(video_memory_mutex());
        pVideoMemoryInfo->CurrentReservation = video_memory_state(gpu_->registry_id()).reservation;
    }
    return S_OK;
}

// Only the local segment group has memory; a reservation larger than what is available is refused.
HRESULT Adapter::SetVideoMemoryReservation(UINT NodeIndex,
                                           DXGI_MEMORY_SEGMENT_GROUP MemorySegmentGroup,
                                           UINT64 Reservation) {
    if (NodeIndex != 0 || (MemorySegmentGroup != DXGI_MEMORY_SEGMENT_GROUP_LOCAL &&
                           MemorySegmentGroup != DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL)) {
        return DXGI_ERROR_INVALID_CALL;
    }
    const UINT64 available = MemorySegmentGroup == DXGI_MEMORY_SEGMENT_GROUP_LOCAL
                                 ? available_for_reservation(*gpu_)
                                 : 0;
    if (Reservation > available) {
        return DXGI_ERROR_INVALID_CALL;
    }
    if (MemorySegmentGroup == DXGI_MEMORY_SEGMENT_GROUP_LOCAL) {
        const std::lock_guard<std::mutex> lock(video_memory_mutex());
        video_memory_state(gpu_->registry_id()).reservation = Reservation;
    }
    return S_OK;
}

// The budget of this GPU does not change while the program runs, so the event is remembered and
// never signaled.
HRESULT Adapter::RegisterVideoMemoryBudgetChangeNotificationEvent(HANDLE hEvent, DWORD* pdwCookie) {
    if (hEvent == nullptr || pdwCookie == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    const std::lock_guard<std::mutex> lock(video_memory_mutex());
    VideoMemoryState& state = video_memory_state(gpu_->registry_id());
    *pdwCookie = state.next_cookie++;
    state.listeners[*pdwCookie] = hEvent;
    return S_OK;
}

void Adapter::UnregisterVideoMemoryBudgetChangeNotification(DWORD dwCookie) {
    const std::lock_guard<std::mutex> lock(video_memory_mutex());
    video_memory_state(gpu_->registry_id()).listeners.erase(dwCookie);
}

} // namespace me::dxgi
