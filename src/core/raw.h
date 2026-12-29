#pragma once

#include <cstdint>
#include <cstring>

namespace me {

// Reads an enumeration from memory the caller filled in, without assuming that it holds one of
// the enumerators. Loading an out-of-range value as the enumeration type is undefined behavior.
template <typename E> uint32_t raw(const E& value) {
    static_assert(sizeof(E) == sizeof(uint32_t));
    uint32_t out;
    std::memcpy(&out, &value, sizeof out);
    return out;
}

} // namespace me
