// Device removed extended data (DRED). The settings are taken as given, and there are no
// breadcrumbs or page faults to report: what a program can learn is whether the device was
// removed, and that it hung.
#include <dxgi1_4.h>

#include "core/com_util.h"
#include "core/refcount.h"
#include "d3d12/api.h"
#include "d3d12/device.h"

namespace me::d3d12 {
namespace {

class DredSettings final : public ID3D12DeviceRemovedExtendedDataSettings2 {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (same_iid(riid, IID_IUnknown) ||
            same_iid(riid, IID_ID3D12DeviceRemovedExtendedDataSettings) ||
            same_iid(riid, IID_ID3D12DeviceRemovedExtendedDataSettings1) ||
            same_iid(riid, IID_ID3D12DeviceRemovedExtendedDataSettings2)) {
            AddRef();
            *ppvObject = static_cast<ID3D12DeviceRemovedExtendedDataSettings2*>(this);
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.add();
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = refs_.release();
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }
    void STDMETHODCALLTYPE SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT) override {}
    void STDMETHODCALLTYPE SetPageFaultEnablement(D3D12_DRED_ENABLEMENT) override {}
    void STDMETHODCALLTYPE SetWatsonDumpEnablement(D3D12_DRED_ENABLEMENT) override {}
    void STDMETHODCALLTYPE SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT) override {}
    void STDMETHODCALLTYPE UseMarkersOnlyAutoBreadcrumbs(BOOL) override {}

private:
    RefCount refs_;
};

class DredData final : public ID3D12DeviceRemovedExtendedData2 {
public:
    explicit DredData(ID3D12Device* device) : device_(device) {
        device_->AddRef();
    }
    ~DredData() {
        device_->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_ID3D12DeviceRemovedExtendedData) ||
            same_iid(riid, IID_ID3D12DeviceRemovedExtendedData1) ||
            same_iid(riid, IID_ID3D12DeviceRemovedExtendedData2)) {
            AddRef();
            *ppvObject = static_cast<ID3D12DeviceRemovedExtendedData2*>(this);
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.add();
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = refs_.release();
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }
    // The output of a device that was not removed is not available, as on Windows. One that was
    // removed has no breadcrumb or page fault records here: the lists are empty.
    HRESULT STDMETHODCALLTYPE
    GetAutoBreadcrumbsOutput(D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT* pOutput) override {
        return output(pOutput);
    }
    HRESULT STDMETHODCALLTYPE
    GetPageFaultAllocationOutput(D3D12_DRED_PAGE_FAULT_OUTPUT* pOutput) override {
        return output(pOutput);
    }
    HRESULT STDMETHODCALLTYPE
    GetAutoBreadcrumbsOutput1(D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1* pOutput) override {
        return output(pOutput);
    }
    HRESULT STDMETHODCALLTYPE
    GetPageFaultAllocationOutput1(D3D12_DRED_PAGE_FAULT_OUTPUT1* pOutput) override {
        return output(pOutput);
    }
    HRESULT STDMETHODCALLTYPE
    GetPageFaultAllocationOutput2(D3D12_DRED_PAGE_FAULT_OUTPUT2* pOutput) override {
        return output(pOutput);
    }
    D3D12_DRED_DEVICE_STATE STDMETHODCALLTYPE GetDeviceState() override {
        return FAILED(device_->GetDeviceRemovedReason()) ? D3D12_DRED_DEVICE_STATE_HUNG
                                                         : D3D12_DRED_DEVICE_STATE_UNKNOWN;
    }

private:
    template <typename T> HRESULT output(T* out) {
        if (out == nullptr) {
            return E_INVALIDARG;
        }
        *out = {};
        return FAILED(device_->GetDeviceRemovedReason()) ? S_OK
                                                         : DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
    }

    RefCount refs_;
    ID3D12Device* device_;
};

} // namespace

HRESULT make_dred_settings(REFIID riid, void** ppv) {
    auto* made = new DredSettings();
    const HRESULT hr = made->QueryInterface(riid, ppv);
    made->Release();
    return hr;
}

HRESULT make_dred_data(ID3D12Device* device, REFIID riid, void** ppv) {
    auto* made = new DredData(device);
    const HRESULT hr = made->QueryInterface(riid, ppv);
    made->Release();
    return hr;
}

} // namespace me::d3d12
