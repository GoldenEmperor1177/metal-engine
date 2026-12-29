#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "d3d12/api.h"

namespace me::d3d12 {

// What ID3D12Object keeps for a program: data and interface pointers filed under a GUID, and the
// object's name. A name can arrive three ways: SetName, or SetPrivateData with the debug object
// name GUID in its narrow or wide form. All of them end up as one UTF-8 name.
class PrivateData {
public:
    ~PrivateData() {
        for (auto& [key, entry] : entries_) {
            if (entry.object != nullptr) {
                entry.object->Release();
            }
        }
    }

    // Returns true when the object's name changed.
    bool set(REFGUID guid, UINT size, const void* data, HRESULT* result) {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool narrow = same(guid, WKPDID_D3DDebugObjectName);
        const bool wide = same(guid, WKPDID_D3DDebugObjectNameW);
        if (data == nullptr && size != 0) {
            *result = E_INVALIDARG;
            return false;
        }
        *result = S_OK;
        erase(guid);
        if (size != 0) {
            Entry entry;
            entry.bytes.assign(static_cast<const uint8_t*>(data),
                               static_cast<const uint8_t*>(data) + size);
            entries_[key_of(guid)] = std::move(entry);
        }
        if (narrow || wide) {
            name_ = size == 0 ? std::string()
                              : (narrow ? from_narrow(data, size) : from_wide(data, size));
            return true;
        }
        return false;
    }

    HRESULT set_interface(REFGUID guid, const IUnknown* object) {
        std::lock_guard<std::mutex> lock(mutex_);
        erase(guid);
        if (object != nullptr) {
            auto* held = const_cast<IUnknown*>(object);
            held->AddRef();
            Entry entry;
            entry.object = held;
            entries_[key_of(guid)] = std::move(entry);
        }
        return S_OK;
    }

    HRESULT get(REFGUID guid, UINT* size, void* data) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (size == nullptr) {
            return E_INVALIDARG;
        }
        const auto found = entries_.find(key_of(guid));
        if (found == entries_.end()) {
            *size = 0;
            return DXGI_ERROR_NOT_FOUND;
        }
        const Entry& entry = found->second;
        const UINT stored = entry.object != nullptr ? static_cast<UINT>(sizeof(IUnknown*))
                                                    : static_cast<UINT>(entry.bytes.size());
        const UINT room = *size;
        *size = stored;
        if (data == nullptr) {
            return S_OK;
        }
        if (room < stored) {
            return DXGI_ERROR_MORE_DATA;
        }
        if (entry.object != nullptr) {
            entry.object->AddRef();
            std::memcpy(data, static_cast<const void*>(&entry.object), sizeof(IUnknown*));
        } else if (stored != 0) {
            std::memcpy(data, entry.bytes.data(), stored);
        }
        return S_OK;
    }

    // SetName: wide text to UTF-8.
    void set_name(LPCWSTR name) {
        std::lock_guard<std::mutex> lock(mutex_);
        name_ = name == nullptr ? std::string() : from_wide(name, 0);
    }

    std::string name() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return name_;
    }

private:
    struct Entry {
        std::vector<uint8_t> bytes;
        IUnknown* object = nullptr;
    };

    static bool same(REFGUID a, REFGUID b) {
        return std::memcmp(&a, &b, sizeof(GUID)) == 0;
    }
    static std::string key_of(REFGUID guid) {
        return std::string(reinterpret_cast<const char*>(&guid), sizeof(GUID));
    }
    void erase(REFGUID guid) {
        const auto found = entries_.find(key_of(guid));
        if (found != entries_.end()) {
            if (found->second.object != nullptr) {
                found->second.object->Release();
            }
            entries_.erase(found);
        }
    }

    static std::string from_narrow(const void* data, UINT size) {
        const char* text = static_cast<const char*>(data);
        return std::string(text, strnlen(text, size));
    }

    // The text of a wide string as UTF-8. A size of zero means the text ends at its terminator;
    // otherwise it is a count of bytes. The units are wchar_t, as the program that built it has
    // them.
    static std::string from_wide(const void* data, UINT bytes) {
        const wchar_t* text = static_cast<const wchar_t*>(data);
        size_t count = 0;
        const size_t limit = bytes == 0 ? SIZE_MAX : bytes / sizeof(wchar_t);
        while (count < limit && text[count] != 0) {
            ++count;
        }
        std::string out;
        for (size_t i = 0; i < count; ++i) {
            append_utf8(out, static_cast<uint32_t>(text[i]));
        }
        return out;
    }

    static void append_utf8(std::string& out, uint32_t c) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x110000) {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += '?';
        }
    }

    mutable std::mutex mutex_;
    std::map<std::string, Entry> entries_;
    std::string name_;
};

} // namespace me::d3d12
