// The DXGI debug interfaces. DXGI here leaks nothing and has no messages of its own, so the live
// object report is empty and the information queue keeps the messages a program adds to it.
#include <dxgidebug.h>

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "core/com_util.h"
#include "core/refcount.h"

extern "C" {
const GUID DXGI_DEBUG_ALL = {
    0xe48ae283, 0xda80, 0x490b, {0x87, 0xe6, 0x43, 0xe9, 0xa9, 0xcf, 0xda, 0x08}};
const GUID DXGI_DEBUG_DX = {
    0x35cdd7fc, 0x13b2, 0x421d, {0xa5, 0xd7, 0x7e, 0x44, 0x51, 0x28, 0x7d, 0x64}};
const GUID DXGI_DEBUG_DXGI = {
    0x25cddaa4, 0xb1c6, 0x47e1, {0xac, 0x3e, 0x98, 0x87, 0x5b, 0x5a, 0x2e, 0x2a}};
const GUID DXGI_DEBUG_APP = {
    0x06cd6e01, 0x4219, 0x4ebd, {0x87, 0x09, 0x27, 0xed, 0x23, 0x36, 0x0c, 0x62}};
const IID IID_IDXGIDebug = {
    0x119e7452, 0xde9e, 0x40fe, {0x88, 0x06, 0x88, 0xf9, 0x0c, 0x12, 0xb4, 0x41}};
const IID IID_IDXGIDebug1 = {
    0xc5a05f0c, 0x16f2, 0x4adf, {0x9f, 0x4d, 0xa8, 0xc4, 0xd5, 0x8a, 0xc5, 0x50}};
const IID IID_IDXGIInfoQueue = {
    0xd67441c7, 0x672a, 0x476f, {0x9e, 0x82, 0xcd, 0x55, 0xb4, 0x49, 0x49, 0xce}};
}

namespace {

class Debug final : public IDXGIDebug1 {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (me::same_iid(riid, IID_IUnknown) || me::same_iid(riid, IID_IDXGIDebug) ||
            me::same_iid(riid, IID_IDXGIDebug1)) {
            AddRef();
            *ppvObject = static_cast<IDXGIDebug1*>(this);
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
    HRESULT STDMETHODCALLTYPE ReportLiveObjects(GUID, DXGI_DEBUG_RLO_FLAGS) override {
        return S_OK; // nothing is alive that DXGI knows of
    }
    void STDMETHODCALLTYPE EnableLeakTrackingForThread() override {
        tracking_ = true;
    }
    void STDMETHODCALLTYPE DisableLeakTrackingForThread() override {
        tracking_ = false;
    }
    BOOL STDMETHODCALLTYPE IsLeakTrackingEnabledForThread() override {
        return tracking_ ? TRUE : FALSE;
    }

private:
    me::RefCount refs_;
    bool tracking_ = false;
};

// Messages by producer are not kept apart: one list serves them all, which is all a program that
// only adds its own messages can tell.
class InfoQueue final : public IDXGIInfoQueue {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (me::same_iid(riid, IID_IUnknown) || me::same_iid(riid, IID_IDXGIInfoQueue)) {
            AddRef();
            *ppvObject = static_cast<IDXGIInfoQueue*>(this);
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
    HRESULT STDMETHODCALLTYPE SetMessageCountLimit(DXGI_DEBUG_ID, UINT64 limit) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        limit_ = limit;
        return S_OK;
    }
    void STDMETHODCALLTYPE ClearStoredMessages(DXGI_DEBUG_ID) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        messages_.clear();
        discarded_ = 0;
    }
    HRESULT STDMETHODCALLTYPE GetMessage(DXGI_DEBUG_ID, UINT64 index,
                                         DXGI_INFO_QUEUE_MESSAGE* pMessage,
                                         SIZE_T* pMessageByteLength) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (pMessageByteLength == nullptr || index >= messages_.size()) {
            return E_INVALIDARG;
        }
        const Stored& stored = messages_[static_cast<size_t>(index)];
        const SIZE_T needed = sizeof(DXGI_INFO_QUEUE_MESSAGE) + stored.text.size() + 1;
        if (pMessage == nullptr || *pMessageByteLength < needed) {
            *pMessageByteLength = needed; // the caller asks how much room there has to be
            return pMessage == nullptr ? S_OK : S_FALSE;
        }
        char* text = reinterpret_cast<char*>(pMessage + 1);
        std::memcpy(text, stored.text.c_str(), stored.text.size() + 1);
        *pMessage = {stored.producer,   stored.category, stored.severity, stored.id, text,
                     stored.text.size()};
        *pMessageByteLength = needed;
        return S_OK;
    }
    UINT64 STDMETHODCALLTYPE GetNumStoredMessagesAllowedByRetrievalFilters(DXGI_DEBUG_ID) override {
        return count();
    }
    UINT64 STDMETHODCALLTYPE GetNumStoredMessages(DXGI_DEBUG_ID) override {
        return count();
    }
    UINT64 STDMETHODCALLTYPE GetNumMessagesDiscardedByMessageCountLimit(DXGI_DEBUG_ID) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return discarded_;
    }
    UINT64 STDMETHODCALLTYPE GetMessageCountLimit(DXGI_DEBUG_ID) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return limit_;
    }
    UINT64 STDMETHODCALLTYPE GetNumMessagesAllowedByStorageFilter(DXGI_DEBUG_ID) override {
        return count();
    }
    UINT64 STDMETHODCALLTYPE GetNumMessagesDeniedByStorageFilter(DXGI_DEBUG_ID) override {
        return 0;
    }
    // Filters are accepted and do nothing: every message a program adds is kept.
    HRESULT STDMETHODCALLTYPE AddStorageFilterEntries(DXGI_DEBUG_ID,
                                                      DXGI_INFO_QUEUE_FILTER* pFilter) override {
        return pFilter == nullptr ? E_INVALIDARG : S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStorageFilter(DXGI_DEBUG_ID, DXGI_INFO_QUEUE_FILTER* pFilter,
                                               SIZE_T* pFilterByteLength) override {
        if (pFilterByteLength == nullptr) {
            return E_INVALIDARG;
        }
        if (pFilter != nullptr && *pFilterByteLength >= sizeof(DXGI_INFO_QUEUE_FILTER)) {
            *pFilter = {};
        }
        *pFilterByteLength = sizeof(DXGI_INFO_QUEUE_FILTER);
        return S_OK;
    }
    void STDMETHODCALLTYPE ClearStorageFilter(DXGI_DEBUG_ID) override {}
    HRESULT STDMETHODCALLTYPE PushEmptyStorageFilter(DXGI_DEBUG_ID) override {
        return push(&storage_depth_);
    }
    HRESULT STDMETHODCALLTYPE PushDenyAllStorageFilter(DXGI_DEBUG_ID) override {
        return push(&storage_depth_);
    }
    HRESULT STDMETHODCALLTYPE PushCopyOfStorageFilter(DXGI_DEBUG_ID) override {
        return push(&storage_depth_);
    }
    HRESULT STDMETHODCALLTYPE PushStorageFilter(DXGI_DEBUG_ID, DXGI_INFO_QUEUE_FILTER*) override {
        return push(&storage_depth_);
    }
    void STDMETHODCALLTYPE PopStorageFilter(DXGI_DEBUG_ID) override {
        pop(&storage_depth_);
    }
    UINT STDMETHODCALLTYPE GetStorageFilterStackSize(DXGI_DEBUG_ID) override {
        return depth(&storage_depth_);
    }
    HRESULT STDMETHODCALLTYPE AddRetrievalFilterEntries(DXGI_DEBUG_ID,
                                                        DXGI_INFO_QUEUE_FILTER* pFilter) override {
        return pFilter == nullptr ? E_INVALIDARG : S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRetrievalFilter(DXGI_DEBUG_ID, DXGI_INFO_QUEUE_FILTER* pFilter,
                                                 SIZE_T* pFilterByteLength) override {
        return GetStorageFilter({}, pFilter, pFilterByteLength);
    }
    void STDMETHODCALLTYPE ClearRetrievalFilter(DXGI_DEBUG_ID) override {}
    HRESULT STDMETHODCALLTYPE PushEmptyRetrievalFilter(DXGI_DEBUG_ID) override {
        return push(&retrieval_depth_);
    }
    HRESULT STDMETHODCALLTYPE PushDenyAllRetrievalFilter(DXGI_DEBUG_ID) override {
        return push(&retrieval_depth_);
    }
    HRESULT STDMETHODCALLTYPE PushCopyOfRetrievalFilter(DXGI_DEBUG_ID) override {
        return push(&retrieval_depth_);
    }
    HRESULT STDMETHODCALLTYPE PushRetrievalFilter(DXGI_DEBUG_ID, DXGI_INFO_QUEUE_FILTER*) override {
        return push(&retrieval_depth_);
    }
    void STDMETHODCALLTYPE PopRetrievalFilter(DXGI_DEBUG_ID) override {
        pop(&retrieval_depth_);
    }
    UINT STDMETHODCALLTYPE GetRetrievalFilterStackSize(DXGI_DEBUG_ID) override {
        return depth(&retrieval_depth_);
    }
    HRESULT STDMETHODCALLTYPE AddMessage(DXGI_DEBUG_ID producer,
                                         DXGI_INFO_QUEUE_MESSAGE_CATEGORY category,
                                         DXGI_INFO_QUEUE_MESSAGE_SEVERITY severity,
                                         DXGI_INFO_QUEUE_MESSAGE_ID id,
                                         LPCSTR pDescription) override {
        if (pDescription == nullptr) {
            return E_INVALIDARG;
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        if (messages_.size() >= limit_) {
            ++discarded_;
            return S_OK;
        }
        messages_.push_back({producer, category, severity, id, pDescription});
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE AddApplicationMessage(DXGI_INFO_QUEUE_MESSAGE_SEVERITY severity,
                                                    LPCSTR pDescription) override {
        return AddMessage(DXGI_DEBUG_APP, DXGI_INFO_QUEUE_MESSAGE_CATEGORY_MISCELLANEOUS, severity,
                          DXGI_INFO_QUEUE_MESSAGE_ID_STRING_FROM_APPLICATION, pDescription);
    }
    // A break is a debugger's affair; nothing here breaks.
    HRESULT STDMETHODCALLTYPE SetBreakOnCategory(DXGI_DEBUG_ID, DXGI_INFO_QUEUE_MESSAGE_CATEGORY,
                                                 BOOL) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetBreakOnSeverity(DXGI_DEBUG_ID, DXGI_INFO_QUEUE_MESSAGE_SEVERITY,
                                                 BOOL) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetBreakOnID(DXGI_DEBUG_ID, DXGI_INFO_QUEUE_MESSAGE_ID,
                                           BOOL) override {
        return S_OK;
    }
    BOOL STDMETHODCALLTYPE GetBreakOnCategory(DXGI_DEBUG_ID,
                                              DXGI_INFO_QUEUE_MESSAGE_CATEGORY) override {
        return FALSE;
    }
    BOOL STDMETHODCALLTYPE GetBreakOnSeverity(DXGI_DEBUG_ID,
                                              DXGI_INFO_QUEUE_MESSAGE_SEVERITY) override {
        return FALSE;
    }
    BOOL STDMETHODCALLTYPE GetBreakOnID(DXGI_DEBUG_ID, DXGI_INFO_QUEUE_MESSAGE_ID) override {
        return FALSE;
    }
    void STDMETHODCALLTYPE SetMuteDebugOutput(DXGI_DEBUG_ID, BOOL bMute) override {
        muted_ = bMute != FALSE;
    }
    BOOL STDMETHODCALLTYPE GetMuteDebugOutput(DXGI_DEBUG_ID) override {
        return muted_ ? TRUE : FALSE;
    }

private:
    struct Stored {
        GUID producer;
        DXGI_INFO_QUEUE_MESSAGE_CATEGORY category;
        DXGI_INFO_QUEUE_MESSAGE_SEVERITY severity;
        DXGI_INFO_QUEUE_MESSAGE_ID id;
        std::string text;
    };
    UINT64 count() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return messages_.size();
    }
    HRESULT push(UINT* stack) {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++*stack;
        return S_OK;
    }
    void pop(UINT* stack) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (*stack > 0) {
            --*stack;
        }
    }
    UINT depth(const UINT* stack) {
        const std::lock_guard<std::mutex> lock(mutex_);
        return *stack;
    }

    me::RefCount refs_;
    std::mutex mutex_;
    std::vector<Stored> messages_;
    UINT64 limit_ = DXGI_INFO_QUEUE_DEFAULT_MESSAGE_COUNT_LIMIT;
    UINT64 discarded_ = 0;
    UINT storage_depth_ = 0;
    UINT retrieval_depth_ = 0;
    bool muted_ = false;
};

} // namespace

HRESULT WINAPI DXGIGetDebugInterface1(UINT Flags, REFIID riid, void** pDebug) {
    if (pDebug == nullptr) {
        return E_INVALIDARG;
    }
    *pDebug = nullptr;
    if (Flags != 0) {
        return E_INVALIDARG;
    }
    // One information queue serves the whole process, as the one on Windows does.
    static InfoQueue* queue = new InfoQueue();
    if (me::same_iid(riid, IID_IDXGIInfoQueue)) {
        return queue->QueryInterface(riid, pDebug);
    }
    IUnknown* made = new Debug();
    const HRESULT hr = made->QueryInterface(riid, pDebug);
    made->Release();
    return hr;
}
