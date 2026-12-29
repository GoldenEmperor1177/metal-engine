#include "dxgi/output.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/com_util.h"
#include "core/raw.h"

namespace me::dxgi {

namespace {

// The formats a display mode can be asked for in: those a swap chain can present.
bool presentable(DXGI_FORMAT format) {
    switch (raw(format)) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return true;
    default:
        return false;
    }
}

DXGI_MODE_DESC mode_desc(const backend::DisplayMode& mode, DXGI_FORMAT format) {
    DXGI_MODE_DESC desc{};
    desc.Width = mode.width;
    desc.Height = mode.height;
    desc.RefreshRate = {mode.refresh_millihertz, 1000};
    desc.Format = format;
    desc.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
    desc.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
    return desc;
}

uint32_t millihertz(const DXGI_RATIONAL& rate) {
    return rate.Denominator == 0
               ? 0
               : static_cast<uint32_t>(uint64_t{rate.Numerator} * 1000 / rate.Denominator);
}

// The mode nearest what was asked for: by size first, then by refresh rate. A width, height or
// rate of 0 asks for the display's own.
const backend::DisplayMode* closest(const backend::DisplayInfo& display, uint32_t width,
                                    uint32_t height, uint32_t rate) {
    const uint32_t want_width = width != 0 ? width : static_cast<uint32_t>(display.width);
    const uint32_t want_height = height != 0 ? height : static_cast<uint32_t>(display.height);
    const backend::DisplayMode* best = nullptr;
    uint64_t best_size = 0;
    uint64_t best_rate = 0;
    for (const backend::DisplayMode& mode : display.modes) {
        const auto off = [](uint32_t a, uint32_t b) {
            return static_cast<uint64_t>(std::abs(static_cast<int64_t>(a) - b));
        };
        const uint64_t size = off(mode.width, want_width) + off(mode.height, want_height);
        // With no rate asked for, the highest wins.
        const uint64_t refresh =
            rate != 0 ? off(mode.refresh_millihertz, rate) : UINT32_MAX - mode.refresh_millihertz;
        if (best == nullptr || size < best_size || (size == best_size && refresh < best_rate)) {
            best = &mode;
            best_size = size;
            best_rate = refresh;
        }
    }
    return best;
}

HRESULT list_modes(const backend::DisplayInfo& display, DXGI_FORMAT format, UINT* count,
                   DXGI_MODE_DESC* out) {
    if (count == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    const UINT total = presentable(format) ? static_cast<UINT>(display.modes.size()) : 0;
    if (out == nullptr) {
        *count = total;
        return S_OK;
    }
    const UINT written = std::min(*count, total);
    for (UINT i = 0; i < written; ++i) {
        out[i] = mode_desc(display.modes[i], format);
    }
    const bool cut = *count < total;
    *count = written;
    return cut ? DXGI_ERROR_MORE_DATA : S_OK;
}

void fill_desc(const backend::DisplayInfo& display, DXGI_OUTPUT_DESC& desc) {
    desc = {};
    for (size_t i = 0; i < display.name.size() && i + 1 < std::size(desc.DeviceName); ++i) {
        desc.DeviceName[i] = static_cast<WCHAR>(static_cast<unsigned char>(display.name[i]));
    }
    desc.DesktopCoordinates = {display.x, display.y, display.x + display.width,
                               display.y + display.height};
    desc.AttachedToDesktop = TRUE;
    desc.Rotation = DXGI_MODE_ROTATION_IDENTITY;
}

} // namespace

Output::Output(IDXGIAdapter* parent, backend::DisplayInfo info)
    : parent_(parent), info_(std::move(info)) {
    parent_->AddRef();
}

Output::~Output() {
    parent_->Release();
}

HRESULT Output::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr) {
        return kEPointer;
    }
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDXGIObject) ||
        same_iid(riid, IID_IDXGIOutput)) {
        AddRef();
        *ppvObject = static_cast<IDXGIOutput*>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG Output::AddRef() {
    return refs_.add();
}

ULONG Output::Release() {
    const ULONG remaining = refs_.release();
    if (remaining == 0) {
        delete this;
    }
    return remaining;
}

HRESULT Output::SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) {
    HRESULT result = S_OK;
    private_data_.set(Name, DataSize, pData, &result);
    return result;
}

HRESULT Output::SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) {
    return private_data_.set_interface(Name, pUnknown);
}

HRESULT Output::GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) {
    return private_data_.get(Name, pDataSize, pData);
}

HRESULT Output::GetParent(REFIID riid, void** ppParent) {
    if (ppParent == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    return parent_->QueryInterface(riid, ppParent);
}

HRESULT Output::GetDesc(DXGI_OUTPUT_DESC* pDesc) {
    if (pDesc == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    fill_desc(info_, *pDesc);
    return S_OK;
}

HRESULT Output::GetDisplayModeList(DXGI_FORMAT EnumFormat, UINT, UINT* pNumModes,
                                   DXGI_MODE_DESC* pDesc) {
    return list_modes(info_, EnumFormat, pNumModes, pDesc);
}

HRESULT Output::FindClosestMatchingMode(const DXGI_MODE_DESC* pModeToMatch,
                                        DXGI_MODE_DESC* pClosestMatch, IUnknown*) {
    if (pModeToMatch == nullptr || pClosestMatch == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    const backend::DisplayMode* mode = closest(info_, pModeToMatch->Width, pModeToMatch->Height,
                                               millihertz(pModeToMatch->RefreshRate));
    if (mode == nullptr) {
        return DXGI_ERROR_NOT_FOUND;
    }
    *pClosestMatch = mode_desc(*mode, raw(pModeToMatch->Format) == DXGI_FORMAT_UNKNOWN
                                          ? DXGI_FORMAT_R8G8B8A8_UNORM
                                          : pModeToMatch->Format);
    return S_OK;
}

// The rest asks for a display the program owns: gamma ramps, overlays and screen capture, which a
// window on a desktop does not have.
HRESULT Output::WaitForVBlank() {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Output::TakeOwnership(IUnknown*, BOOL) {
    return DXGI_ERROR_UNSUPPORTED;
}

void Output::ReleaseOwnership() {}

HRESULT Output::GetGammaControlCapabilities(DXGI_GAMMA_CONTROL_CAPABILITIES*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Output::SetGammaControl(const DXGI_GAMMA_CONTROL*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Output::GetGammaControl(DXGI_GAMMA_CONTROL*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Output::SetDisplaySurface(IDXGISurface*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Output::GetDisplaySurfaceData(IDXGISurface*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT Output::GetFrameStatistics(DXGI_FRAME_STATISTICS*) {
    return DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
}

} // namespace me::dxgi
