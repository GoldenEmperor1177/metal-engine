#include "d3d12/info_queue.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "core/com_util.h"
#include "core/log.h"

namespace me::d3d12 {

namespace {

std::atomic<bool> g_debug_layer{false};

// ME_DEBUG_LAYER=1 asks for the checks without a change to the program.
bool asked_by_environment() {
    static const bool asked = [] {
        const char* value = std::getenv("ME_DEBUG_LAYER");
        return value != nullptr && std::strcmp(value, "1") == 0;
    }();
    return asked;
}

// Windows allows 24 filters on each stack.
constexpr size_t kMostFilters = 24;

const char* severity_name(D3D12_MESSAGE_SEVERITY severity) {
    switch (severity) {
    case D3D12_MESSAGE_SEVERITY_CORRUPTION:
        return "CORRUPTION";
    case D3D12_MESSAGE_SEVERITY_ERROR:
        return "ERROR";
    case D3D12_MESSAGE_SEVERITY_WARNING:
        return "WARNING";
    case D3D12_MESSAGE_SEVERITY_INFO:
        return "INFO";
    case D3D12_MESSAGE_SEVERITY_MESSAGE:
        return "MESSAGE";
    }
    return "MESSAGE";
}

template <typename T> bool contains(const std::vector<T>& list, T value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

template <typename T> std::vector<T> copy_list(const T* items, UINT count) {
    if (items == nullptr) {
        return {};
    }
    return std::vector<T>(items, items + count);
}

} // namespace

void set_debug_layer_enabled() {
    g_debug_layer.store(true);
}

bool debug_layer_enabled() {
    return g_debug_layer.load() || asked_by_environment();
}

bool InfoQueue::Entry::matches(const Message& m) const {
    return (categories.empty() || contains(categories, m.category)) &&
           (severities.empty() || contains(severities, m.severity)) &&
           (ids.empty() || contains(ids, m.id));
}

bool InfoQueue::Filter::passes(const Message& m) const {
    if (!allow.empty() && !allow.matches(m)) {
        return false;
    }
    return deny.empty() || !deny.matches(m);
}

InfoQueue::Entry InfoQueue::copy_of(const D3D12_INFO_QUEUE_FILTER_DESC& desc) {
    Entry entry;
    entry.categories = copy_list(desc.pCategoryList, desc.NumCategories);
    entry.severities = copy_list(desc.pSeverityList, desc.NumSeverities);
    entry.ids = copy_list(desc.pIDList, desc.NumIDs);
    return entry;
}

void InfoQueue::append(Entry* into, const Entry& from) {
    into->categories.insert(into->categories.end(), from.categories.begin(), from.categories.end());
    into->severities.insert(into->severities.end(), from.severities.begin(), from.severities.end());
    into->ids.insert(into->ids.end(), from.ids.begin(), from.ids.end());
}

HRESULT InfoQueue::add_entries(std::vector<Filter>* stack, const D3D12_INFO_QUEUE_FILTER* filter) {
    if (filter == nullptr) {
        return E_INVALIDARG;
    }
    append(&stack->back().allow, copy_of(filter->AllowList));
    append(&stack->back().deny, copy_of(filter->DenyList));
    return S_OK;
}

// The filter is written as the structure followed by its lists, as Windows does.
HRESULT InfoQueue::read_filter(const std::vector<Filter>& stack, D3D12_INFO_QUEUE_FILTER* out,
                               SIZE_T* size) {
    if (size == nullptr) {
        return E_INVALIDARG;
    }
    const Filter& top = stack.back();
    const SIZE_T needed = sizeof(D3D12_INFO_QUEUE_FILTER) +
                          (top.allow.categories.size() + top.deny.categories.size()) *
                              sizeof(D3D12_MESSAGE_CATEGORY) +
                          (top.allow.severities.size() + top.deny.severities.size()) *
                              sizeof(D3D12_MESSAGE_SEVERITY) +
                          (top.allow.ids.size() + top.deny.ids.size()) * sizeof(D3D12_MESSAGE_ID);
    if (out == nullptr || *size < needed) {
        *size = needed;
        return S_FALSE;
    }
    *size = needed;
    auto* cursor = reinterpret_cast<uint8_t*>(out + 1);
    auto place = [&cursor](const auto& list, auto** pointer, UINT* count) {
        using Item = typename std::remove_reference_t<decltype(list)>::value_type;
        *count = static_cast<UINT>(list.size());
        *pointer = list.empty() ? nullptr : reinterpret_cast<Item*>(cursor);
        if (!list.empty()) {
            std::memcpy(cursor, list.data(), list.size() * sizeof(Item));
            cursor += list.size() * sizeof(Item);
        }
    };
    auto fill = [&place](const Entry& entry, D3D12_INFO_QUEUE_FILTER_DESC* desc) {
        place(entry.categories, &desc->pCategoryList, &desc->NumCategories);
        place(entry.severities, &desc->pSeverityList, &desc->NumSeverities);
        place(entry.ids, &desc->pIDList, &desc->NumIDs);
    };
    fill(top.allow, &out->AllowList);
    fill(top.deny, &out->DenyList);
    return S_OK;
}

void InfoQueue::store(Message message) {
    std::string line;
    bool print = false;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!storage_.back().passes(message)) {
            ++denied_;
            return;
        }
        ++allowed_;
        print = !muted_;
        if (print) {
            line = std::string("D3D12 ") + severity_name(message.severity) + ": " + message.text;
        }
        if (messages_.size() >= limit_) {
            ++discarded_;
        } else {
            messages_.push_back(std::move(message));
        }
    }
    if (print) {
        me::log(line);
    }
}

void InfoQueue::report(D3D12_MESSAGE_CATEGORY category, D3D12_MESSAGE_SEVERITY severity,
                       D3D12_MESSAGE_ID id, const std::string& text) {
    store(Message{category, severity, id, text});
}

HRESULT InfoQueue::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr) {
        return E_POINTER;
    }
    if (me::same_iid(riid, IID_IUnknown) || me::same_iid(riid, IID_ID3D12InfoQueue)) {
        AddRef();
        *ppvObject = static_cast<ID3D12InfoQueue*>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG InfoQueue::AddRef() {
    return owner_->AddRef();
}

ULONG InfoQueue::Release() {
    return owner_->Release();
}

HRESULT InfoQueue::SetMessageCountLimit(UINT64 MessageCountLimit) {
    if (MessageCountLimit == 0) {
        return E_INVALIDARG;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    limit_ = MessageCountLimit;
    if (messages_.size() > limit_) {
        discarded_ += messages_.size() - limit_;
        messages_.erase(messages_.begin(),
                        messages_.begin() + static_cast<std::ptrdiff_t>(messages_.size() - limit_));
    }
    return S_OK;
}

void InfoQueue::ClearStoredMessages() {
    const std::lock_guard<std::mutex> lock(mutex_);
    messages_.clear();
    allowed_ = 0;
    denied_ = 0;
    discarded_ = 0;
}

std::vector<const InfoQueue::Message*> InfoQueue::visible() const {
    std::vector<const Message*> list;
    for (const Message& message : messages_) {
        if (retrieval_.back().passes(message)) {
            list.push_back(&message);
        }
    }
    return list;
}

// The message is written as the structure with its text right after it.
HRESULT InfoQueue::GetMessage(UINT64 MessageIndex, D3D12_MESSAGE* pMessage,
                              SIZE_T* pMessageByteLength) {
    if (pMessageByteLength == nullptr) {
        return E_INVALIDARG;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto list = visible();
    if (MessageIndex >= list.size()) {
        return E_INVALIDARG;
    }
    const Message& message = *list[MessageIndex];
    const SIZE_T needed = sizeof(D3D12_MESSAGE) + message.text.size() + 1;
    if (pMessage == nullptr || *pMessageByteLength < needed) {
        *pMessageByteLength = needed;
        return S_FALSE;
    }
    *pMessageByteLength = needed;
    auto* text = reinterpret_cast<char*>(pMessage + 1);
    std::memcpy(text, message.text.c_str(), message.text.size() + 1);
    pMessage->Category = message.category;
    pMessage->Severity = message.severity;
    pMessage->ID = message.id;
    pMessage->pDescription = text;
    pMessage->DescriptionByteLength = message.text.size() + 1;
    return S_OK;
}

UINT64 InfoQueue::GetNumMessagesAllowedByStorageFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return allowed_;
}

UINT64 InfoQueue::GetNumMessagesDeniedByStorageFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return denied_;
}

UINT64 InfoQueue::GetNumStoredMessages() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return messages_.size();
}

UINT64 InfoQueue::GetNumStoredMessagesAllowedByRetrievalFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return visible().size();
}

UINT64 InfoQueue::GetNumMessagesDiscardedByMessageCountLimit() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return discarded_;
}

UINT64 InfoQueue::GetMessageCountLimit() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return limit_;
}

HRESULT InfoQueue::AddStorageFilterEntries(D3D12_INFO_QUEUE_FILTER* pFilter) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return add_entries(&storage_, pFilter);
}

HRESULT InfoQueue::GetStorageFilter(D3D12_INFO_QUEUE_FILTER* pFilter, SIZE_T* pFilterByteLength) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return read_filter(storage_, pFilter, pFilterByteLength);
}

void InfoQueue::ClearStorageFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    storage_.back() = Filter{};
}

HRESULT InfoQueue::PushEmptyStorageFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (storage_.size() >= kMostFilters) {
        return E_OUTOFMEMORY;
    }
    storage_.emplace_back();
    return S_OK;
}

HRESULT InfoQueue::PushCopyOfStorageFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (storage_.size() >= kMostFilters) {
        return E_OUTOFMEMORY;
    }
    storage_.push_back(storage_.back());
    return S_OK;
}

HRESULT InfoQueue::PushStorageFilter(D3D12_INFO_QUEUE_FILTER* pFilter) {
    if (pFilter == nullptr) {
        return E_INVALIDARG;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    if (storage_.size() >= kMostFilters) {
        return E_OUTOFMEMORY;
    }
    storage_.emplace_back();
    return add_entries(&storage_, pFilter);
}

void InfoQueue::PopStorageFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (storage_.size() > 1) {
        storage_.pop_back();
    }
}

UINT InfoQueue::GetStorageFilterStackSize() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<UINT>(storage_.size());
}

HRESULT InfoQueue::AddRetrievalFilterEntries(D3D12_INFO_QUEUE_FILTER* pFilter) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return add_entries(&retrieval_, pFilter);
}

HRESULT InfoQueue::GetRetrievalFilter(D3D12_INFO_QUEUE_FILTER* pFilter, SIZE_T* pFilterByteLength) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return read_filter(retrieval_, pFilter, pFilterByteLength);
}

void InfoQueue::ClearRetrievalFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    retrieval_.back() = Filter{};
}

HRESULT InfoQueue::PushEmptyRetrievalFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (retrieval_.size() >= kMostFilters) {
        return E_OUTOFMEMORY;
    }
    retrieval_.emplace_back();
    return S_OK;
}

HRESULT InfoQueue::PushCopyOfRetrievalFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (retrieval_.size() >= kMostFilters) {
        return E_OUTOFMEMORY;
    }
    retrieval_.push_back(retrieval_.back());
    return S_OK;
}

HRESULT InfoQueue::PushRetrievalFilter(D3D12_INFO_QUEUE_FILTER* pFilter) {
    if (pFilter == nullptr) {
        return E_INVALIDARG;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    if (retrieval_.size() >= kMostFilters) {
        return E_OUTOFMEMORY;
    }
    retrieval_.emplace_back();
    return add_entries(&retrieval_, pFilter);
}

void InfoQueue::PopRetrievalFilter() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (retrieval_.size() > 1) {
        retrieval_.pop_back();
    }
}

UINT InfoQueue::GetRetrievalFilterStackSize() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<UINT>(retrieval_.size());
}

HRESULT InfoQueue::AddMessage(D3D12_MESSAGE_CATEGORY Category, D3D12_MESSAGE_SEVERITY Severity,
                              D3D12_MESSAGE_ID ID, LPCSTR pDescription) {
    if (pDescription == nullptr || Category < D3D12_MESSAGE_CATEGORY_APPLICATION_DEFINED ||
        Category > D3D12_MESSAGE_CATEGORY_STATE_OBJECT_DATABASE ||
        Severity < D3D12_MESSAGE_SEVERITY_CORRUPTION || Severity > D3D12_MESSAGE_SEVERITY_MESSAGE) {
        return E_INVALIDARG;
    }
    store(Message{Category, Severity, ID, pDescription});
    return S_OK;
}

HRESULT InfoQueue::AddApplicationMessage(D3D12_MESSAGE_SEVERITY Severity, LPCSTR pDescription) {
    return AddMessage(D3D12_MESSAGE_CATEGORY_APPLICATION_DEFINED, Severity,
                      D3D12_MESSAGE_ID_UNKNOWN, pDescription);
}

// Nothing here stops a debugger, so the break settings are kept and reported back only.
HRESULT InfoQueue::SetBreakOnCategory(D3D12_MESSAGE_CATEGORY Category, BOOL bEnable) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (bEnable != 0) {
        break_categories_.insert(Category);
    } else {
        break_categories_.erase(Category);
    }
    return S_OK;
}

HRESULT InfoQueue::SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY Severity, BOOL bEnable) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (bEnable != 0) {
        break_severities_.insert(Severity);
    } else {
        break_severities_.erase(Severity);
    }
    return S_OK;
}

HRESULT InfoQueue::SetBreakOnID(D3D12_MESSAGE_ID ID, BOOL bEnable) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (bEnable != 0) {
        break_ids_.insert(ID);
    } else {
        break_ids_.erase(ID);
    }
    return S_OK;
}

BOOL InfoQueue::GetBreakOnCategory(D3D12_MESSAGE_CATEGORY Category) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return break_categories_.count(Category) != 0 ? TRUE : FALSE;
}

BOOL InfoQueue::GetBreakOnSeverity(D3D12_MESSAGE_SEVERITY Severity) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return break_severities_.count(Severity) != 0 ? TRUE : FALSE;
}

BOOL InfoQueue::GetBreakOnID(D3D12_MESSAGE_ID ID) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return break_ids_.count(ID) != 0 ? TRUE : FALSE;
}

void InfoQueue::SetMuteDebugOutput(BOOL bMute) {
    const std::lock_guard<std::mutex> lock(mutex_);
    muted_ = bMute != 0;
}

BOOL InfoQueue::GetMuteDebugOutput() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return muted_ ? TRUE : FALSE;
}

} // namespace me::d3d12
