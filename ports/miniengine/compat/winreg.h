#pragma once

// MiniEngine reads the registry only to ask whether Windows developer mode is on.

#include <Windows.h>

typedef void* HKEY;
typedef LONG LSTATUS;
#define HKEY_LOCAL_MACHINE nullptr
#define KEY_READ 0
#define ERROR_SUCCESS 0

inline LSTATUS RegOpenKeyEx(HKEY, const wchar_t*, DWORD, DWORD, HKEY*) {
    return 2;
}
inline LSTATUS RegQueryValueEx(HKEY, const wchar_t*, DWORD*, DWORD*, byte*, DWORD*) {
    return 2;
}
inline LSTATUS RegCloseKey(HKEY) {
    return ERROR_SUCCESS;
}
