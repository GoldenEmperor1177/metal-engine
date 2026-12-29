#include "d3d12/api.h"

#include <dxgi1_4.h>

#include "core/backend.h"
#include "core/com_util.h"
#include "core/log.h"
#include "core/refcount.h"
#include "d3d12/device.h"
#include "d3d12/info_queue.h"
#include "dxgi/adapter.h"

namespace {

bool is_known_feature_level(D3D_FEATURE_LEVEL level) {
    switch (level) {
    case D3D_FEATURE_LEVEL_1_0_CORE:
    case D3D_FEATURE_LEVEL_9_1:
    case D3D_FEATURE_LEVEL_9_2:
    case D3D_FEATURE_LEVEL_9_3:
    case D3D_FEATURE_LEVEL_10_0:
    case D3D_FEATURE_LEVEL_10_1:
    case D3D_FEATURE_LEVEL_11_0:
    case D3D_FEATURE_LEVEL_11_1:
    case D3D_FEATURE_LEVEL_12_0:
    case D3D_FEATURE_LEVEL_12_1:
    case D3D_FEATURE_LEVEL_12_2:
        return true;
    default:
        return false;
    }
}

// ID3D12Debug. D3D12's own debug layer is not reproduced; enabling it turns on Metal's API
// validation, which reports misuse of the GPU API.
class DebugInterface final : public ID3D12Debug {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (me::same_iid(riid, IID_IUnknown) || me::same_iid(riid, IID_ID3D12Debug)) {
            AddRef();
            *ppvObject = static_cast<ID3D12Debug*>(this);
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
    void STDMETHODCALLTYPE EnableDebugLayer() override {
        me::d3d12::set_debug_layer_enabled();
        if (!me::backend::enable_validation()) {
            me::log("EnableDebugLayer came too late: Metal's validation has to be enabled before "
                    "a window or a device is made. Call it first, or start the program with "
                    "MTL_DEBUG_LAYER=1.");
        }
    }

private:
    me::RefCount refs_;
};

// ID3D12DeviceFactory: a way to make devices that some programs use in place of D3D12CreateDevice,
// to choose the Agility SDK version they run against. There is one Direct3D 12 here, so the SDK
// version is accepted and nothing changes.
class DeviceFactory final : public ID3D12DeviceFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (me::same_iid(riid, IID_IUnknown) || me::same_iid(riid, IID_ID3D12DeviceFactory)) {
            AddRef();
            *ppvObject = static_cast<ID3D12DeviceFactory*>(this);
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
    HRESULT STDMETHODCALLTYPE InitializeFromGlobalState() override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ApplyToGlobalState() override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFlags(D3D12_DEVICE_FACTORY_FLAGS flags) override {
        flags_ = flags;
        return S_OK;
    }
    D3D12_DEVICE_FACTORY_FLAGS STDMETHODCALLTYPE GetFlags() override {
        return flags_;
    }
    HRESULT STDMETHODCALLTYPE GetConfigurationInterface(REFCLSID clsid, REFIID iid,
                                                        void** ppv) override {
        return D3D12GetInterface(clsid, iid, ppv);
    }
    HRESULT STDMETHODCALLTYPE EnableExperimentalFeatures(UINT NumFeatures, const IID* pIIDs, void*,
                                                         UINT*) override {
        return NumFeatures == 0 ? S_OK : (pIIDs == nullptr ? E_INVALIDARG : E_NOINTERFACE);
    }
    HRESULT STDMETHODCALLTYPE CreateDevice(IUnknown* adapter, D3D_FEATURE_LEVEL level, REFIID riid,
                                           void** ppvDevice) override {
        return D3D12CreateDevice(adapter, level, riid, ppvDevice);
    }

private:
    me::RefCount refs_;
    D3D12_DEVICE_FACTORY_FLAGS flags_ = D3D12_DEVICE_FACTORY_FLAG_NONE;
};

// ID3D12SDKConfiguration and 1: the Agility SDK version a program asks for is taken as given.
class SdkConfiguration final : public ID3D12SDKConfiguration1 {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (me::same_iid(riid, IID_IUnknown) || me::same_iid(riid, IID_ID3D12SDKConfiguration) ||
            me::same_iid(riid, IID_ID3D12SDKConfiguration1)) {
            AddRef();
            *ppvObject = static_cast<ID3D12SDKConfiguration1*>(this);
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
    HRESULT STDMETHODCALLTYPE SetSDKVersion(UINT, LPCSTR) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateDeviceFactory(UINT, LPCSTR, REFIID riid,
                                                  void** ppvFactory) override {
        if (ppvFactory == nullptr) {
            return E_POINTER;
        }
        *ppvFactory = nullptr;
        auto* factory = new DeviceFactory();
        const HRESULT hr = factory->QueryInterface(riid, ppvFactory);
        factory->Release();
        return hr;
    }
    void STDMETHODCALLTYPE FreeUnusedSDKs() override {}

private:
    me::RefCount refs_;
};

} // namespace

HRESULT WINAPI D3D12CreateDevice(IUnknown* pAdapter, D3D_FEATURE_LEVEL MinimumFeatureLevel,
                                 REFIID riid, void** ppDevice) {
    if (!is_known_feature_level(MinimumFeatureLevel)) {
        return E_INVALIDARG;
    }
    if (MinimumFeatureLevel > D3D_FEATURE_LEVEL_12_0) {
        return DXGI_ERROR_UNSUPPORTED;
    }

    std::shared_ptr<me::backend::GpuDevice> gpu;
    if (pAdapter != nullptr) {
        auto* adapter = dynamic_cast<me::dxgi::Adapter*>(pAdapter);
        if (adapter == nullptr) {
            return E_INVALIDARG;
        }
        gpu = adapter->gpu();
    } else {
        auto gpus = me::backend::enumerate_devices();
        if (!gpus.empty()) {
            gpu = gpus.front();
        }
    }
    if (gpu == nullptr) {
        return DXGI_ERROR_UNSUPPORTED;
    }
    if (ppDevice == nullptr) {
        return S_FALSE;
    }

    auto* device = new me::d3d12::Device(std::move(gpu));
    const HRESULT hr = device->QueryInterface(riid, ppDevice);
    device->Release();
    return hr;
}

// Only ID3D12Debug is offered: its EnableDebugLayer turns on Metal's own validation.
HRESULT WINAPI D3D12GetDebugInterface(REFIID riid, void** ppvDebug) {
    if (ppvDebug == nullptr) {
        return me::same_iid(riid, IID_ID3D12Debug) ? S_FALSE : E_NOINTERFACE;
    }
    *ppvDebug = nullptr;
    if (!me::same_iid(riid, IID_ID3D12Debug)) {
        return E_NOINTERFACE;
    }
    auto* debug = new DebugInterface();
    const HRESULT hr = debug->QueryInterface(riid, ppvDebug);
    debug->Release();
    return hr;
}

// The configuration objects a program reaches by class: the debug interface, the SDK configuration
// and the device factory. The others (tools, removed-device data, ...) are not offered.
HRESULT WINAPI D3D12GetInterface(REFCLSID rclsid, REFIID riid, void** ppvDebug) {
    if (ppvDebug == nullptr) {
        return E_POINTER;
    }
    *ppvDebug = nullptr;
    IUnknown* made = nullptr;
    if (me::same_iid(rclsid, CLSID_D3D12Debug)) {
        return D3D12GetDebugInterface(riid, ppvDebug);
    }
    if (me::same_iid(rclsid, CLSID_D3D12DeviceRemovedExtendedData)) {
        return me::d3d12::make_dred_settings(riid, ppvDebug);
    }
    if (me::same_iid(rclsid, CLSID_D3D12SDKConfiguration)) {
        made = new SdkConfiguration();
    } else if (me::same_iid(rclsid, CLSID_D3D12DeviceFactory)) {
        made = new DeviceFactory();
    } else {
        return E_NOINTERFACE;
    }
    const HRESULT hr = made->QueryInterface(riid, ppvDebug);
    made->Release();
    return hr;
}

// Enabling nothing succeeds, as on Windows. No experimental feature is known.
HRESULT WINAPI D3D12EnableExperimentalFeatures(UINT NumFeatures, const IID*, void*, UINT*) {
    return NumFeatures == 0 ? S_OK : E_NOINTERFACE;
}
