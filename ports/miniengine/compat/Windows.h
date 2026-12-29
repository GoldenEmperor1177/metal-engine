#pragma once

// The part of the Windows API that MiniEngine uses, for building it on macOS. This is not a
// general replacement: a function appears here only because the port needs it.

#include <wsl/winadapter.h>

#include <dxgi1_4.h>
#include <metal_engine.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <glob.h>
#include <string>
#include <strings.h>
#include <sys/stat.h>

typedef unsigned char byte;
typedef void* HINSTANCE;
typedef void* HMODULE;

#define MAX_PATH 260
#define CP_ACP 0
#define CP_UTF8 65001
#define MB_PRECOMPOSED 1
#define ERROR_INVALID_DATA 13
#define ERROR_HANDLE_EOF 38
#define ERROR_NOT_SUPPORTED 50
#define INFINITE ME_INFINITE
#define WAIT_OBJECT_0 ME_WAIT_OBJECT_0
#define HRESULT_FROM_WIN32(code)                                                                   \
    (static_cast<HRESULT>((static_cast<uint32_t>(code) & 0xFFFFu) | 0x80070000u))
#define _In_z_
#define _Outptr_opt_
#define ARRAYSIZE(array) _countof(array)
#define ZeroMemory(destination, size) memset((destination), 0, (size))
#ifndef _countof
#define _countof(array) (sizeof(array) / sizeof((array)[0]))
#endif

inline void OutputDebugStringA(const char* text) {
    fputs(text, stderr);
}
inline void OutputDebugStringW(const wchar_t* text) {
    fprintf(stderr, "%ls", text);
}
#define OutputDebugString OutputDebugStringW

inline int _stricmp(const char* a, const char* b) {
    return strcasecmp(a, b);
}
inline double _wtof(const wchar_t* text) {
    return wcstod(text, nullptr);
}

inline int vsprintf_s(char* buffer, size_t size, const char* format, va_list arguments) {
    return vsnprintf(buffer, size, format, arguments);
}
inline int sprintf_s(char* buffer, size_t size, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const int written = vsnprintf(buffer, size, format, arguments);
    va_end(arguments);
    return written;
}
template <size_t Size, typename... Arguments>
int sprintf_s(char (&buffer)[Size], const char* format, Arguments... arguments) {
    return snprintf(buffer, Size, format, arguments...);
}
// MiniEngine reads strings with this, passing a size that the standard fscanf does not take.
// The port turns settings loading off, so reaching it is a mistake.
inline int fscanf_s(FILE*, const char*, ...) {
    fputs("fscanf_s is not supported by the MiniEngine port\n", stderr);
    abort();
}

// Wide text is UTF-32 here and file names are UTF-8.
inline std::string MeNarrow(const wchar_t* text) {
    std::string out;
    for (; *text != L'\0'; ++text) {
        const uint32_t c = static_cast<uint32_t>(*text);
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

// MiniEngine passes -1 as the source length and a destination of MAX_PATH, and treats zero as
// failure. Only ASCII is converted: its names are ASCII.
inline int MultiByteToWideChar(UINT, DWORD, const char* source, int, wchar_t* out, int size) {
    int i = 0;
    for (; source[i] != '\0'; ++i) {
        if (i + 1 >= size || static_cast<unsigned char>(source[i]) >= 0x80) {
            return 0;
        }
        out[i] = static_cast<wchar_t>(source[i]);
    }
    out[i] = L'\0';
    return i + 1;
}
inline int WideCharToMultiByte(UINT, DWORD, const wchar_t* source, int, char* out, int size,
                               const char*, BOOL*) {
    const std::string narrow = MeNarrow(source);
    if (static_cast<int>(narrow.size()) >= size) {
        return 0;
    }
    memcpy(out, narrow.c_str(), narrow.size() + 1);
    return static_cast<int>(narrow.size()) + 1;
}

// `struct _stat64` has the fields MiniEngine reads in `struct stat`.
#define _stat64 stat
inline int _wstat64(const wchar_t* name, struct stat* out) {
    return stat(MeNarrow(name).c_str(), out) == 0 && S_ISREG(out->st_mode) ? 0 : -1;
}

inline HANDLE CreateEvent(void*, BOOL manual_reset, BOOL initially_set, const wchar_t*) {
    return ME_CreateEvent(manual_reset, initially_set);
}
inline BOOL SetEvent(HANDLE event) {
    return ME_SetEvent(event);
}
inline DWORD WaitForSingleObject(HANDLE event, DWORD milliseconds) {
    return ME_WaitForSingleObject(event, milliseconds);
}
inline BOOL CloseHandle(HANDLE event) {
    return ME_CloseHandle(event);
}

// The counter is in nanoseconds.
inline BOOL QueryPerformanceFrequency(LARGE_INTEGER* frequency) {
    frequency->QuadPart = 1000000000;
    return TRUE;
}
inline BOOL QueryPerformanceCounter(LARGE_INTEGER* count) {
    count->QuadPart = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
    return TRUE;
}

#define _malloca(size) malloc(size)
#define _freea(memory) free(memory)

template <size_t Size> int strcpy_s(char (&destination)[Size], const char* source) {
    if (strlen(source) >= Size) {
        destination[0] = '\0';
        return 34; // ERANGE
    }
    strcpy(destination, source);
    return 0;
}

// The port's window keeps its size; resizing the swap chain is enough.
#define SWP_NOMOVE 0x2
#define SWP_NOZORDER 0x4
#define SWP_NOACTIVATE 0x10
inline BOOL SetWindowPos(HWND, HWND, int, int, int, int, UINT) {
    return TRUE;
}

// Directory listing, for the environment maps.
#define INVALID_HANDLE_VALUE (reinterpret_cast<HANDLE>(-1))
#define FILE_ATTRIBUTE_DIRECTORY 0x10
struct WIN32_FIND_DATA {
    DWORD dwFileAttributes;
    wchar_t cFileName[MAX_PATH];
};
struct MeFind {
    glob_t matches;
    size_t next;
};

inline BOOL FindNextFile(HANDLE handle, WIN32_FIND_DATA* data) {
    MeFind* find = static_cast<MeFind*>(handle);
    while (find->next < find->matches.gl_pathc) {
        const char* path = find->matches.gl_pathv[find->next++];
        const char* slash = strrchr(path, '/');
        struct stat info = {};
        data->dwFileAttributes =
            stat(path, &info) == 0 && S_ISDIR(info.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0;
        if (MultiByteToWideChar(CP_UTF8, 0, slash == nullptr ? path : slash + 1, -1,
                                data->cFileName, MAX_PATH) != 0) {
            return TRUE;
        }
    }
    return FALSE;
}
inline BOOL FindClose(HANDLE handle) {
    if (handle == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    MeFind* find = static_cast<MeFind*>(handle);
    globfree(&find->matches);
    delete find;
    return TRUE;
}
inline HANDLE FindFirstFile(const wchar_t* pattern, WIN32_FIND_DATA* data) {
    MeFind* find = new MeFind{};
    if (glob(MeNarrow(pattern).c_str(), 0, nullptr, &find->matches) != 0 ||
        !FindNextFile(find, data)) {
        globfree(&find->matches);
        delete find;
        return INVALID_HANDLE_VALUE;
    }
    return find;
}
