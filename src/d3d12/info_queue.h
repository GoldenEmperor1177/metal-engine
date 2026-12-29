#pragma once

#include "d3d12/api.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace me::d3d12 {

// Whether the program asked for the debug layer. Devices made afterwards check their calls and
// keep the messages; devices made before it do not, as on Windows.
void set_debug_layer_enabled();
bool debug_layer_enabled();

// ID3D12InfoQueue: the messages the layer's own checks produce. A device owns one and hands out
// references to itself, so the queue lives as long as the device does.
class InfoQueue final : public ID3D12InfoQueue {
public:
    explicit InfoQueue(IUnknown* owner) : owner_(owner) {}

    // Adds a message from the layer itself. Returns quickly when nothing is listening.
    void report(D3D12_MESSAGE_CATEGORY category, D3D12_MESSAGE_SEVERITY severity,
                D3D12_MESSAGE_ID id, const std::string& text);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE SetMessageCountLimit(UINT64 MessageCountLimit) override;
    void STDMETHODCALLTYPE ClearStoredMessages() override;
    HRESULT STDMETHODCALLTYPE GetMessage(UINT64 MessageIndex, D3D12_MESSAGE* pMessage,
                                         SIZE_T* pMessageByteLength) override;
    UINT64 STDMETHODCALLTYPE GetNumMessagesAllowedByStorageFilter() override;
    UINT64 STDMETHODCALLTYPE GetNumMessagesDeniedByStorageFilter() override;
    UINT64 STDMETHODCALLTYPE GetNumStoredMessages() override;
    UINT64 STDMETHODCALLTYPE GetNumStoredMessagesAllowedByRetrievalFilter() override;
    UINT64 STDMETHODCALLTYPE GetNumMessagesDiscardedByMessageCountLimit() override;
    UINT64 STDMETHODCALLTYPE GetMessageCountLimit() override;
    HRESULT STDMETHODCALLTYPE AddStorageFilterEntries(D3D12_INFO_QUEUE_FILTER* pFilter) override;
    HRESULT STDMETHODCALLTYPE GetStorageFilter(D3D12_INFO_QUEUE_FILTER* pFilter,
                                               SIZE_T* pFilterByteLength) override;
    void STDMETHODCALLTYPE ClearStorageFilter() override;
    HRESULT STDMETHODCALLTYPE PushEmptyStorageFilter() override;
    HRESULT STDMETHODCALLTYPE PushCopyOfStorageFilter() override;
    HRESULT STDMETHODCALLTYPE PushStorageFilter(D3D12_INFO_QUEUE_FILTER* pFilter) override;
    void STDMETHODCALLTYPE PopStorageFilter() override;
    UINT STDMETHODCALLTYPE GetStorageFilterStackSize() override;
    HRESULT STDMETHODCALLTYPE AddRetrievalFilterEntries(D3D12_INFO_QUEUE_FILTER* pFilter) override;
    HRESULT STDMETHODCALLTYPE GetRetrievalFilter(D3D12_INFO_QUEUE_FILTER* pFilter,
                                                 SIZE_T* pFilterByteLength) override;
    void STDMETHODCALLTYPE ClearRetrievalFilter() override;
    HRESULT STDMETHODCALLTYPE PushEmptyRetrievalFilter() override;
    HRESULT STDMETHODCALLTYPE PushCopyOfRetrievalFilter() override;
    HRESULT STDMETHODCALLTYPE PushRetrievalFilter(D3D12_INFO_QUEUE_FILTER* pFilter) override;
    void STDMETHODCALLTYPE PopRetrievalFilter() override;
    UINT STDMETHODCALLTYPE GetRetrievalFilterStackSize() override;
    HRESULT STDMETHODCALLTYPE AddMessage(D3D12_MESSAGE_CATEGORY Category,
                                         D3D12_MESSAGE_SEVERITY Severity, D3D12_MESSAGE_ID ID,
                                         LPCSTR pDescription) override;
    HRESULT STDMETHODCALLTYPE AddApplicationMessage(D3D12_MESSAGE_SEVERITY Severity,
                                                    LPCSTR pDescription) override;
    HRESULT STDMETHODCALLTYPE SetBreakOnCategory(D3D12_MESSAGE_CATEGORY Category,
                                                 BOOL bEnable) override;
    HRESULT STDMETHODCALLTYPE SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY Severity,
                                                 BOOL bEnable) override;
    HRESULT STDMETHODCALLTYPE SetBreakOnID(D3D12_MESSAGE_ID ID, BOOL bEnable) override;
    BOOL STDMETHODCALLTYPE GetBreakOnCategory(D3D12_MESSAGE_CATEGORY Category) override;
    BOOL STDMETHODCALLTYPE GetBreakOnSeverity(D3D12_MESSAGE_SEVERITY Severity) override;
    BOOL STDMETHODCALLTYPE GetBreakOnID(D3D12_MESSAGE_ID ID) override;
    void STDMETHODCALLTYPE SetMuteDebugOutput(BOOL bMute) override;
    BOOL STDMETHODCALLTYPE GetMuteDebugOutput() override;

private:
    struct Message {
        D3D12_MESSAGE_CATEGORY category;
        D3D12_MESSAGE_SEVERITY severity;
        D3D12_MESSAGE_ID id;
        std::string text;
    };
    // One filter: a message matches when it is in every list that is not empty.
    struct Entry {
        std::vector<D3D12_MESSAGE_CATEGORY> categories;
        std::vector<D3D12_MESSAGE_SEVERITY> severities;
        std::vector<D3D12_MESSAGE_ID> ids;
        bool empty() const {
            return categories.empty() && severities.empty() && ids.empty();
        }
        bool matches(const Message& m) const;
    };
    struct Filter {
        Entry allow;
        Entry deny;
        // Stored when allowed (or no allow list) and not denied.
        bool passes(const Message& m) const;
    };

    static Entry copy_of(const D3D12_INFO_QUEUE_FILTER_DESC& desc);
    static void append(Entry* into, const Entry& from);
    static HRESULT add_entries(std::vector<Filter>* stack, const D3D12_INFO_QUEUE_FILTER* filter);
    static HRESULT read_filter(const std::vector<Filter>& stack, D3D12_INFO_QUEUE_FILTER* out,
                               SIZE_T* size);
    void store(Message message);
    std::vector<const Message*> visible() const; // Needs mutex_ held.

    IUnknown* owner_;
    mutable std::mutex mutex_;
    std::vector<Message> messages_;
    std::vector<Filter> storage_{Filter{}};
    std::vector<Filter> retrieval_{Filter{}};
    uint64_t limit_ = D3D12_INFO_QUEUE_DEFAULT_MESSAGE_COUNT_LIMIT;
    uint64_t allowed_ = 0;
    uint64_t denied_ = 0;
    uint64_t discarded_ = 0;
    std::set<D3D12_MESSAGE_CATEGORY> break_categories_;
    std::set<D3D12_MESSAGE_SEVERITY> break_severities_;
    std::set<D3D12_MESSAGE_ID> break_ids_;
    bool muted_ = false;
};

} // namespace me::d3d12
