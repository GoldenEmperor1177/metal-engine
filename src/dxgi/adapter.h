#pragma once

#include <dxgi1_4.h>

#include <memory>

#include "core/backend.h"
#include "core/refcount.h"
#include "d3d12/private_data.h"

namespace me::dxgi {

class Adapter final : public IDXGIAdapter3 {
public:
    Adapter(IDXGIFactory4* parent, std::shared_ptr<backend::GpuDevice> gpu);

    const std::shared_ptr<backend::GpuDevice>& gpu() const {
        return gpu_;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID Name, UINT DataSize,
                                             const void* pData) override;
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID Name,
                                                      const IUnknown* pUnknown) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) override;
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) override;

    HRESULT STDMETHODCALLTYPE EnumOutputs(UINT Output, IDXGIOutput** ppOutput) override;
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE CheckInterfaceSupport(REFGUID InterfaceName,
                                                    LARGE_INTEGER* pUMDVersion) override;
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_ADAPTER_DESC1* pDesc) override;
    HRESULT STDMETHODCALLTYPE GetDesc2(DXGI_ADAPTER_DESC2* pDesc) override;

    HRESULT STDMETHODCALLTYPE
    RegisterHardwareContentProtectionTeardownStatusEvent(HANDLE hEvent, DWORD* pdwCookie) override;
    void STDMETHODCALLTYPE
    UnregisterHardwareContentProtectionTeardownStatus(DWORD dwCookie) override;
    HRESULT STDMETHODCALLTYPE
    QueryVideoMemoryInfo(UINT NodeIndex, DXGI_MEMORY_SEGMENT_GROUP MemorySegmentGroup,
                         DXGI_QUERY_VIDEO_MEMORY_INFO* pVideoMemoryInfo) override;
    HRESULT STDMETHODCALLTYPE SetVideoMemoryReservation(
        UINT NodeIndex, DXGI_MEMORY_SEGMENT_GROUP MemorySegmentGroup, UINT64 Reservation) override;
    HRESULT STDMETHODCALLTYPE
    RegisterVideoMemoryBudgetChangeNotificationEvent(HANDLE hEvent, DWORD* pdwCookie) override;
    void STDMETHODCALLTYPE UnregisterVideoMemoryBudgetChangeNotification(DWORD dwCookie) override;

private:
    ~Adapter();

    RefCount refs_;
    IDXGIFactory4* parent_;
    std::shared_ptr<backend::GpuDevice> gpu_;
    d3d12::PrivateData private_data_;
};

LUID adapter_luid(const backend::GpuDevice& gpu);

} // namespace me::dxgi
