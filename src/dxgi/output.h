#pragma once

#include <dxgi1_4.h>

#include "core/backend.h"
#include "core/refcount.h"
#include "d3d12/private_data.h"

namespace me::dxgi {

// One display. Its modes are the ones the system lists for it; the swap chain draws into a window,
// so choosing one changes nothing on screen.
class Output final : public IDXGIOutput {
public:
    Output(IDXGIAdapter* parent, backend::DisplayInfo info);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override;
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override;
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) override;

    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_OUTPUT_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE GetDisplayModeList(DXGI_FORMAT EnumFormat, UINT Flags,
                                                 UINT* pNumModes, DXGI_MODE_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE FindClosestMatchingMode(const DXGI_MODE_DESC* pModeToMatch,
                                                      DXGI_MODE_DESC* pClosestMatch,
                                                      IUnknown* pConcernedDevice) override;
    HRESULT STDMETHODCALLTYPE WaitForVBlank() override;
    HRESULT STDMETHODCALLTYPE TakeOwnership(IUnknown*, BOOL) override;
    void STDMETHODCALLTYPE ReleaseOwnership() override;
    HRESULT STDMETHODCALLTYPE
    GetGammaControlCapabilities(DXGI_GAMMA_CONTROL_CAPABILITIES*) override;
    HRESULT STDMETHODCALLTYPE SetGammaControl(const DXGI_GAMMA_CONTROL*) override;
    HRESULT STDMETHODCALLTYPE GetGammaControl(DXGI_GAMMA_CONTROL*) override;
    HRESULT STDMETHODCALLTYPE SetDisplaySurface(IDXGISurface*) override;
    HRESULT STDMETHODCALLTYPE GetDisplaySurfaceData(IDXGISurface*) override;
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override;

private:
    ~Output();

    RefCount refs_;
    IDXGIAdapter* parent_;
    backend::DisplayInfo info_;
    d3d12::PrivateData private_data_;
};

} // namespace me::dxgi
