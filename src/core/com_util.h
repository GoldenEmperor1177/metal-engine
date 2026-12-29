#pragma once

#include <wsl/winadapter.h>

#include <cstring>

namespace me {

constexpr HRESULT kEPointer = static_cast<HRESULT>(0x80004003);

inline bool same_iid(REFIID a, REFIID b) {
    return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}

} // namespace me
