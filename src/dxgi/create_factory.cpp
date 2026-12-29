#include <dxgi1_4.h>

#include "core/backend.h"
#include "dxgi/factory.h"

namespace {

HRESULT create_factory(UINT flags, REFIID riid, void** ppFactory) {
    if (ppFactory == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *ppFactory = nullptr;
    auto* factory = new me::dxgi::Factory(flags, me::backend::enumerate_devices());
    const HRESULT hr = factory->QueryInterface(riid, ppFactory);
    factory->Release();
    return hr;
}

} // namespace

HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** ppFactory) {
    return create_factory(0, riid, ppFactory);
}

HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    return create_factory(0, riid, ppFactory);
}

HRESULT WINAPI CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    if ((Flags & ~static_cast<UINT>(DXGI_CREATE_FACTORY_DEBUG)) != 0) {
        return DXGI_ERROR_INVALID_CALL;
    }
    return create_factory(Flags, riid, ppFactory);
}

HRESULT WINAPI DXGIDeclareAdapterRemovalSupport(void) {
    // Adapters here are never removed from under a program, so there is nothing to opt in to.
    return S_OK;
}
