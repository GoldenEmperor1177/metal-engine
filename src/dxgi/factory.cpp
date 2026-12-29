#include "dxgi/factory.h"

#include <algorithm>

#include "core/com_util.h"
#include "core/raw.h"
#include "d3d12/objects.h"
#include "dxgi/adapter.h"
#include "dxgi/swapchain.h"

namespace me::dxgi {

Factory::Factory(UINT flags, std::vector<std::shared_ptr<backend::GpuDevice>> gpus)
    : flags_(flags), gpus_(std::move(gpus)) {}

HRESULT Factory::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr) {
        return kEPointer;
    }
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDXGIObject) ||
        same_iid(riid, IID_IDXGIFactory) || same_iid(riid, IID_IDXGIFactory1) ||
        same_iid(riid, IID_IDXGIFactory2) || same_iid(riid, IID_IDXGIFactory3) ||
        same_iid(riid, IID_IDXGIFactory4) || same_iid(riid, IID_IDXGIFactory5) ||
        same_iid(riid, IID_IDXGIFactory6)) {
        AddRef();
        *ppvObject = static_cast<IDXGIFactory6*>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG Factory::AddRef() {
    return refs_.add();
}

ULONG Factory::Release() {
    const ULONG remaining = refs_.release();
    if (remaining == 0) {
        delete this;
    }
    return remaining;
}

HRESULT Factory::SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) {
    HRESULT result = S_OK;
    private_data_.set(Name, DataSize, pData, &result);
    return result;
}

HRESULT Factory::SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) {
    return private_data_.set_interface(Name, pUnknown);
}

HRESULT Factory::GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) {
    return private_data_.get(Name, pDataSize, pData);
}

HRESULT Factory::GetParent(REFIID, void** ppParent) {
    if (ppParent != nullptr) {
        *ppParent = nullptr;
    }
    return E_NOINTERFACE;
}

HRESULT Factory::adapter_at(size_t index, REFIID riid, void** ppvAdapter) {
    if (ppvAdapter == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *ppvAdapter = nullptr;
    if (index >= gpus_.size()) {
        return DXGI_ERROR_NOT_FOUND;
    }
    auto* adapter = new Adapter(this, gpus_[index]);
    const HRESULT hr = adapter->QueryInterface(riid, ppvAdapter);
    adapter->Release();
    return hr;
}

HRESULT Factory::EnumAdapters(UINT Adapter, IDXGIAdapter** ppAdapter) {
    return adapter_at(Adapter, IID_IDXGIAdapter, reinterpret_cast<void**>(ppAdapter));
}

HRESULT Factory::EnumAdapters1(UINT Adapter, IDXGIAdapter1** ppAdapter) {
    return adapter_at(Adapter, IID_IDXGIAdapter1, reinterpret_cast<void**>(ppAdapter));
}

HRESULT Factory::MakeWindowAssociation(HWND WindowHandle, UINT Flags) {
    if ((Flags & ~static_cast<UINT>(DXGI_MWA_VALID)) != 0) {
        return DXGI_ERROR_INVALID_CALL;
    }
    window_ = WindowHandle;
    return S_OK;
}

HRESULT Factory::GetWindowAssociation(HWND* pWindowHandle) {
    if (pWindowHandle == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pWindowHandle = window_;
    return S_OK;
}

HRESULT Factory::CreateSwapChain(IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc,
                                 IDXGISwapChain** ppSwapChain) {
    if (pDesc == nullptr || ppSwapChain == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = pDesc->BufferDesc.Width;
    desc.Height = pDesc->BufferDesc.Height;
    desc.Format = pDesc->BufferDesc.Format;
    desc.SampleDesc = pDesc->SampleDesc;
    desc.BufferUsage = pDesc->BufferUsage;
    desc.BufferCount = pDesc->BufferCount;
    desc.SwapEffect = pDesc->SwapEffect;
    desc.Flags = pDesc->Flags;
    IDXGISwapChain1* chain = nullptr;
    const HRESULT hr =
        CreateSwapChainForHwnd(pDevice, pDesc->OutputWindow, &desc, nullptr, nullptr, &chain);
    *ppSwapChain = chain;
    return hr;
}

HRESULT Factory::CreateSoftwareAdapter(HMODULE, IDXGIAdapter**) {
    return DXGI_ERROR_UNSUPPORTED;
}

BOOL Factory::IsCurrent() {
    return TRUE;
}

BOOL Factory::IsWindowedStereoEnabled() {
    return FALSE;
}

HRESULT Factory::CreateSwapChainForHwnd(IUnknown* pDevice, HWND hWnd,
                                        const DXGI_SWAP_CHAIN_DESC1* pDesc,
                                        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*,
                                        IDXGISwapChain1** ppSwapChain) {
    if (pDesc == nullptr || ppSwapChain == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *ppSwapChain = nullptr;
    auto* queue = dynamic_cast<d3d12::CommandQueue*>(pDevice);
    if (queue == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    return SwapChain::create(queue, *pDesc, hWnd, ppSwapChain);
}

HRESULT Factory::CreateSwapChainForCoreWindow(IUnknown*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                              IDXGIOutput*, IDXGISwapChain1**) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Factory::GetSharedResourceAdapterLuid(HANDLE, LUID*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Factory::RegisterStereoStatusWindow(HWND, UINT, DWORD*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Factory::RegisterStereoStatusEvent(HANDLE, DWORD*) {
    return DXGI_ERROR_UNSUPPORTED;
}

void Factory::UnregisterStereoStatus(DWORD) {}

HRESULT Factory::RegisterOcclusionStatusWindow(HWND, UINT, DWORD* pdwCookie) {
    // Windows here are never occluded, so nothing is ever sent; the cookie only has to be unique.
    if (pdwCookie == nullptr) {
        return E_INVALIDARG;
    }
    *pdwCookie = next_cookie_.fetch_add(1);
    return S_OK;
}

HRESULT Factory::RegisterOcclusionStatusEvent(HANDLE hEvent, DWORD* pdwCookie) {
    if (pdwCookie == nullptr || hEvent == nullptr) {
        return E_INVALIDARG;
    }
    *pdwCookie = next_cookie_.fetch_add(1);
    return S_OK;
}

void Factory::UnregisterOcclusionStatus(DWORD) {}

HRESULT Factory::CreateSwapChainForComposition(IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                               IDXGIOutput*, IDXGISwapChain1**) {
    return DXGI_ERROR_UNSUPPORTED;
}

UINT Factory::GetCreationFlags() {
    return flags_;
}

HRESULT Factory::EnumAdapterByLuid(LUID AdapterLuid, REFIID riid, void** ppvAdapter) {
    for (size_t i = 0; i < gpus_.size(); ++i) {
        const LUID luid = adapter_luid(*gpus_[i]);
        if (luid.LowPart == AdapterLuid.LowPart && luid.HighPart == AdapterLuid.HighPart) {
            return adapter_at(i, riid, ppvAdapter);
        }
    }
    if (ppvAdapter != nullptr) {
        *ppvAdapter = nullptr;
    }
    return DXGI_ERROR_NOT_FOUND;
}

HRESULT Factory::CheckFeatureSupport(DXGI_FEATURE Feature, void* pFeatureSupportData,
                                     UINT FeatureSupportDataSize) {
    if (pFeatureSupportData == nullptr || raw(Feature) != DXGI_FEATURE_PRESENT_ALLOW_TEARING ||
        FeatureSupportDataSize != sizeof(BOOL)) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *static_cast<BOOL*>(pFeatureSupportData) = TRUE; // a frame can be shown without waiting
    return S_OK;
}

HRESULT Factory::EnumAdapterByGpuPreference(UINT Adapter, DXGI_GPU_PREFERENCE GpuPreference,
                                            REFIID riid, void** ppvAdapter) {
    const uint32_t preference = raw(GpuPreference);
    if (preference > DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE) {
        return DXGI_ERROR_INVALID_CALL;
    }
    // The GPUs in the order asked for; those that tie keep the order they are listed in.
    std::vector<size_t> order(gpus_.size());
    for (size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    if (preference != DXGI_GPU_PREFERENCE_UNSPECIFIED) {
        const bool low_first = preference == DXGI_GPU_PREFERENCE_MINIMUM_POWER;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return (gpus_[a]->low_power() == low_first) && (gpus_[b]->low_power() != low_first);
        });
    }
    if (Adapter >= order.size()) {
        if (ppvAdapter != nullptr) {
            *ppvAdapter = nullptr;
        }
        return DXGI_ERROR_NOT_FOUND;
    }
    return adapter_at(order[Adapter], riid, ppvAdapter);
}

HRESULT Factory::EnumWarpAdapter(REFIID, void** ppvAdapter) {
    if (ppvAdapter != nullptr) {
        *ppvAdapter = nullptr;
    }
    return DXGI_ERROR_NOT_FOUND;
}

} // namespace me::dxgi
