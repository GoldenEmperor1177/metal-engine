#include "d3d12/blob.h"

#include "core/com_util.h"

namespace me::d3d12 {

HRESULT Blob::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr) {
        return kEPointer;
    }
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_ID3D10Blob)) {
        AddRef();
        *ppvObject = static_cast<ID3DBlob*>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG Blob::Release() {
    const ULONG remaining = refs_.release();
    if (remaining == 0) {
        delete this;
    }
    return remaining;
}

} // namespace me::d3d12
