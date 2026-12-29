#include "dxgi/swapchain.h"

#include "core/com_util.h"
#include "core/raw.h"

namespace me::dxgi {
namespace {

bool format_supported(DXGI_FORMAT format) {
    switch (format) {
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

} // namespace

HRESULT SwapChain::create(d3d12::CommandQueue* queue, const DXGI_SWAP_CHAIN_DESC1& desc,
                          HWND window, IDXGISwapChain1** out) {
    if (queue == nullptr || out == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *out = nullptr;
    const uint32_t effect = raw(desc.SwapEffect);
    const bool flip =
        effect == DXGI_SWAP_EFFECT_FLIP_DISCARD || effect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    if (!flip || desc.BufferCount < 2 || desc.BufferCount > DXGI_MAX_SWAP_CHAIN_BUFFERS ||
        desc.SampleDesc.Count != 1 || desc.Stereo || !format_supported(desc.Format)) {
        return DXGI_ERROR_INVALID_CALL;
    }
    auto backend = queue->device().gpu().create_swapchain(
        {desc.Width, desc.Height, desc.BufferCount, static_cast<uint32_t>(desc.Format),
         static_cast<uint32_t>(window)});
    if (backend == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    constexpr UINT kKnownFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                                 DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING |
                                 DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    if ((desc.Flags & ~kKnownFlags) != 0) {
        return DXGI_ERROR_INVALID_CALL;
    }
    auto* chain = new SwapChain(queue, desc, window, std::move(backend));
    if ((desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0) {
        chain->latency_ = 1;
        chain->waitable_ = std::make_shared<Counter>(1, 16);
    }
    chain->desc_.Width = chain->backend_->width();
    chain->desc_.Height = chain->backend_->height();
    chain->make_buffers();
    *out = chain;
    return S_OK;
}

SwapChain::SwapChain(d3d12::CommandQueue* queue, const DXGI_SWAP_CHAIN_DESC1& desc, HWND window,
                     std::unique_ptr<backend::GpuSwapChain> backend)
    : queue_(queue), desc_(desc), window_(window), backend_(std::move(backend)) {
    queue_->AddRef();
}

SwapChain::~SwapChain() {
    drop_buffers();
    queue_->Release();
}

void SwapChain::make_buffers() {
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = desc_.Width;
    rd.Height = desc_.Height;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = desc_.Format;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    for (UINT i = 0; i < backend_->buffer_count(); ++i) {
        buffers_.push_back(new d3d12::Resource(&queue_->device(), rd, backend_->buffer(i)));
    }
}

void SwapChain::drop_buffers() {
    for (auto* buffer : buffers_) {
        buffer->Release();
    }
    buffers_.clear();
}

HRESULT SwapChain::save_last_frame(const char* path) {
    if (path == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    const UINT count = static_cast<UINT>(buffers_.size());
    const UINT index = present_count_ > 0 ? (backend_->current_index() + count - 1) % count
                                          : backend_->current_index();
    return backend_->save_png(index, path) ? S_OK : E_FAIL;
}

HRESULT SwapChain::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr) {
        return kEPointer;
    }
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDXGIObject) ||
        same_iid(riid, IID_IDXGIDeviceSubObject) || same_iid(riid, IID_IDXGISwapChain) ||
        same_iid(riid, IID_IDXGISwapChain1) || same_iid(riid, IID_IDXGISwapChain2) ||
        same_iid(riid, IID_IDXGISwapChain3)) {
        AddRef();
        *ppvObject = static_cast<IDXGISwapChain3*>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG SwapChain::AddRef() {
    return refs_.add();
}

ULONG SwapChain::Release() {
    const ULONG remaining = refs_.release();
    if (remaining == 0) {
        delete this;
    }
    return remaining;
}

HRESULT SwapChain::SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) {
    HRESULT result = S_OK;
    private_data_.set(Name, DataSize, pData, &result);
    return result;
}

HRESULT SwapChain::SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) {
    return private_data_.set_interface(Name, pUnknown);
}

HRESULT SwapChain::GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) {
    return private_data_.get(Name, pDataSize, pData);
}

HRESULT SwapChain::GetParent(REFIID, void** ppParent) {
    if (ppParent != nullptr) {
        *ppParent = nullptr;
    }
    return E_NOINTERFACE;
}

HRESULT SwapChain::GetDevice(REFIID riid, void** ppDevice) {
    return queue_->QueryInterface(riid, ppDevice) == S_OK
               ? S_OK
               : queue_->device().QueryInterface(riid, ppDevice);
}

HRESULT SwapChain::Present(UINT SyncInterval, UINT Flags) {
    if ((Flags & DXGI_PRESENT_ALLOW_TEARING) != 0 &&
        ((desc_.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) == 0 || SyncInterval != 0)) {
        return DXGI_ERROR_INVALID_CALL; // tearing needs the chain made for it, and no waiting
    }
    if (SyncInterval > 4) {
        return DXGI_ERROR_INVALID_CALL;
    }
    if ((Flags & DXGI_PRESENT_TEST) != 0) {
        return S_OK;
    }
    const HRESULT removed = queue_->device().GetDeviceRemovedReason();
    if (FAILED(removed)) {
        return removed; // the GPU failed: nothing more is shown
    }
    // An interval above one waits for one refresh here.
    backend_->set_vsync(SyncInterval != 0);
    backend_->present(queue_->backend());
    ++present_count_;
    if (waitable_ != nullptr) {
        // The frame is given back to the program once the GPU has finished it.
        if (frame_fence_ == nullptr) {
            frame_fence_ = queue_->device().gpu().create_fence(0);
        }
        const uint64_t serial = ++frame_serial_;
        queue_->backend().signal(*frame_fence_, serial);
        frame_fence_->notify(serial, [counter = waitable_] { counter->add(1); });
    }
    return S_OK;
}

HRESULT SwapChain::Present1(UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS*) {
    return Present(SyncInterval, PresentFlags);
}

HRESULT SwapChain::GetBuffer(UINT Buffer, REFIID riid, void** ppSurface) {
    if (ppSurface == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *ppSurface = nullptr;
    if (Buffer >= buffers_.size()) {
        return DXGI_ERROR_INVALID_CALL;
    }
    return buffers_[Buffer]->QueryInterface(riid, ppSurface);
}

HRESULT SwapChain::SetFullscreenState(BOOL Fullscreen, IDXGIOutput*) {
    return Fullscreen ? DXGI_ERROR_UNSUPPORTED : S_OK;
}

HRESULT SwapChain::GetFullscreenState(BOOL* pFullscreen, IDXGIOutput** ppTarget) {
    if (pFullscreen != nullptr) {
        *pFullscreen = FALSE;
    }
    if (ppTarget != nullptr) {
        *ppTarget = nullptr;
    }
    return S_OK;
}

HRESULT SwapChain::GetDesc(DXGI_SWAP_CHAIN_DESC* pDesc) {
    if (pDesc == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pDesc = {};
    pDesc->BufferDesc.Width = desc_.Width;
    pDesc->BufferDesc.Height = desc_.Height;
    pDesc->BufferDesc.Format = desc_.Format;
    pDesc->SampleDesc = desc_.SampleDesc;
    pDesc->BufferUsage = desc_.BufferUsage;
    pDesc->BufferCount = desc_.BufferCount;
    pDesc->OutputWindow = window_;
    pDesc->Windowed = TRUE;
    pDesc->SwapEffect = desc_.SwapEffect;
    pDesc->Flags = desc_.Flags;
    return S_OK;
}

// The application must have released every buffer it got from GetBuffer first, as in DXGI. The
// buffers are then replaced; a size of 0 takes the window's size, a count of 0 keeps the count and
// an unknown format keeps the format.
HRESULT SwapChain::resize(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat) {
    const uint32_t format = raw(NewFormat);
    if ((BufferCount != 0 && (BufferCount < 2 || BufferCount > DXGI_MAX_SWAP_CHAIN_BUFFERS)) ||
        (format != DXGI_FORMAT_UNKNOWN && !format_supported(NewFormat))) {
        return DXGI_ERROR_INVALID_CALL;
    }
    for (d3d12::Resource* buffer : buffers_) {
        buffer->AddRef();
        if (buffer->Release() > 1) {
            return DXGI_ERROR_INVALID_CALL; // the application still holds this buffer
        }
    }
    if (!backend_->resize(Width, Height, BufferCount, format)) {
        return DXGI_ERROR_INVALID_CALL;
    }
    drop_buffers();
    desc_.Width = backend_->width();
    desc_.Height = backend_->height();
    desc_.BufferCount = backend_->buffer_count();
    if (format != DXGI_FORMAT_UNKNOWN) {
        desc_.Format = NewFormat;
    }
    make_buffers();
    return S_OK;
}

HRESULT SwapChain::ResizeBuffers(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat,
                                 UINT) {
    return resize(BufferCount, Width, Height, NewFormat);
}

HRESULT SwapChain::ResizeBuffers1(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT Format,
                                  UINT, const UINT*, IUnknown* const* ppPresentQueue) {
    // Every buffer is presented on the queue the chain was made with.
    if (ppPresentQueue != nullptr) {
        for (UINT i = 0; i < (BufferCount != 0 ? BufferCount : desc_.BufferCount); ++i) {
            if (ppPresentQueue[i] != static_cast<IUnknown*>(queue_)) {
                return DXGI_ERROR_INVALID_CALL;
            }
        }
    }
    return resize(BufferCount, Width, Height, Format);
}

HRESULT SwapChain::ResizeTarget(const DXGI_MODE_DESC*) {
    return S_OK;
}

HRESULT SwapChain::GetContainingOutput(IDXGIOutput** ppOutput) {
    if (ppOutput != nullptr) {
        *ppOutput = nullptr;
    }
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT SwapChain::GetFrameStatistics(DXGI_FRAME_STATISTICS*) {
    return DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
}

HRESULT SwapChain::GetLastPresentCount(UINT* pLastPresentCount) {
    if (pLastPresentCount == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pLastPresentCount = present_count_;
    return S_OK;
}

HRESULT SwapChain::GetDesc1(DXGI_SWAP_CHAIN_DESC1* pDesc) {
    if (pDesc == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pDesc = desc_;
    return S_OK;
}

HRESULT SwapChain::GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc) {
    if (pDesc == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pDesc = {};
    pDesc->Windowed = TRUE;
    return S_OK;
}

HRESULT SwapChain::GetHwnd(HWND* pHwnd) {
    if (pHwnd == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pHwnd = window_;
    return S_OK;
}

HRESULT SwapChain::GetCoreWindow(REFIID, void** ppUnk) {
    if (ppUnk != nullptr) {
        *ppUnk = nullptr;
    }
    return DXGI_ERROR_INVALID_CALL;
}

BOOL SwapChain::IsTemporaryMonoSupported() {
    return FALSE;
}

HRESULT SwapChain::GetRestrictToOutput(IDXGIOutput** ppRestrictToOutput) {
    if (ppRestrictToOutput != nullptr) {
        *ppRestrictToOutput = nullptr;
    }
    return S_OK;
}

HRESULT SwapChain::SetBackgroundColor(const DXGI_RGBA*) {
    return S_OK;
}

HRESULT SwapChain::GetBackgroundColor(DXGI_RGBA* pColor) {
    if (pColor == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pColor = {};
    return S_OK;
}

HRESULT SwapChain::SetRotation(DXGI_MODE_ROTATION Rotation) {
    return Rotation == DXGI_MODE_ROTATION_IDENTITY || Rotation == DXGI_MODE_ROTATION_UNSPECIFIED
               ? S_OK
               : DXGI_ERROR_UNSUPPORTED;
}

HRESULT SwapChain::GetRotation(DXGI_MODE_ROTATION* pRotation) {
    if (pRotation == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pRotation = DXGI_MODE_ROTATION_IDENTITY;
    return S_OK;
}

HRESULT SwapChain::SetSourceSize(UINT Width, UINT Height) {
    // The source region is the part of the back buffer that is shown; it cannot be larger than the
    // buffer. Presentation scales the whole buffer, so the size is only recorded.
    if (Width == 0 || Height == 0 || Width > desc_.Width || Height > desc_.Height) {
        return DXGI_ERROR_INVALID_CALL;
    }
    source_width_ = Width;
    source_height_ = Height;
    return S_OK;
}

HRESULT SwapChain::GetSourceSize(UINT* pWidth, UINT* pHeight) {
    if (pWidth == nullptr || pHeight == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pWidth = source_width_ != 0 ? source_width_ : desc_.Width;
    *pHeight = source_height_ != 0 ? source_height_ : desc_.Height;
    return S_OK;
}

HRESULT SwapChain::SetMaximumFrameLatency(UINT MaxLatency) {
    if (MaxLatency == 0 || MaxLatency > 16 || waitable_ == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    waitable_->add(static_cast<int64_t>(MaxLatency) - latency_);
    latency_ = MaxLatency;
    return S_OK;
}

HRESULT SwapChain::GetMaximumFrameLatency(UINT* pMaxLatency) {
    if (pMaxLatency == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pMaxLatency = latency_;
    return S_OK;
}

HANDLE SwapChain::GetFrameLatencyWaitableObject() {
    if (waitable_ == nullptr) {
        return nullptr;
    }
    return new Event(waitable_); // each call is a handle of its own; ME_CloseHandle ends it
}

HRESULT SwapChain::SetMatrixTransform(const DXGI_MATRIX_3X2_F*) {
    return DXGI_ERROR_UNSUPPORTED;
}

HRESULT SwapChain::GetMatrixTransform(DXGI_MATRIX_3X2_F*) {
    return DXGI_ERROR_UNSUPPORTED;
}

UINT SwapChain::GetCurrentBackBufferIndex() {
    return backend_->current_index();
}

HRESULT SwapChain::CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE ColorSpace,
                                          UINT* pColorSpaceSupport) {
    if (pColorSpaceSupport == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    *pColorSpaceSupport = ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                              ? DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT
                              : 0;
    return S_OK;
}

HRESULT SwapChain::SetColorSpace1(DXGI_COLOR_SPACE_TYPE ColorSpace) {
    return ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ? S_OK : E_INVALIDARG;
}

} // namespace me::dxgi
