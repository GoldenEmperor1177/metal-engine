#pragma once

// prepare.sh makes MiniEngine narrow its file names with MeNarrow, which the Mac build's Windows.h
// stand-in supplies. On Windows itself it comes from here, ahead of every source file.

#include <windows.h>

// Microsoft's headers pull these in by themselves, and MiniEngine counts on it.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// GameInput.h declares one function for a console that names this type.
namespace Windows {
namespace System {
enum class VirtualKey;
}
} // namespace Windows

inline std::string MeNarrow(const wchar_t* text) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string out(size > 0 ? static_cast<size_t>(size) - 1 : 0, '\0');
    if (size > 1) {
        WideCharToMultiByte(CP_UTF8, 0, text, -1, &out[0], size, nullptr, nullptr);
    }
    return out;
}
