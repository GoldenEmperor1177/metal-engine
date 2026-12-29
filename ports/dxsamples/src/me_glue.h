#pragma once
// Force-included into every translation unit of a sample. The few Windows calls the samples make
// that the harness replaces, so that the same patched source builds on the Mac and on Windows.

#include <algorithm>
#include <cstddef>
#include <cstdint>

// MSVC has these as macros; the compilers used here do not.
using std::max;
using std::min;

#ifndef ME_NATIVE_D3D12
// The samples only show a message box before they quit because the GPU lacks a feature.
#define MB_OK 0
#define WS_OVERLAPPEDWINDOW 0x00CF0000
template <class Window, class Text, class Title>
inline int MessageBox(Window, Text, Title, unsigned) {
    return 0;
}
inline void PostQuitMessage(int) {}
#endif

struct IDXGISwapChain;

// Implemented in harness.cpp.
void MeRegisterSwapChain(IDXGISwapChain* swap_chain);
long MeReadFile(const wchar_t* name, unsigned char** data, unsigned* size);
unsigned MeModulePath(wchar_t* path, unsigned size);
wchar_t* MeLastSlash(wchar_t* path);

// The samples' entry point is renamed so that harness.cpp can supply main().
#define WinMain MeWinMain

// A fixed pseudo-random sequence in [0, 1], the same on every platform.
inline float MeRandom01() {
    static uint32_t state = 12345;
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(state >> 8) / 16777215.0f;
}

#ifndef _WIN32
#include <wchar.h>
#include <wctype.h>
#define _wcsnicmp wcsncasecmp
typedef intptr_t LRESULT;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define WINAPI
#define CALLBACK
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#define SetWindowText(window, text) ((void)(window), (void)(text))
template <size_t N, typename... Arguments>
inline int swprintf_s(wchar_t (&buffer)[N], const wchar_t* format, Arguments... arguments) {
    return swprintf(buffer, N, format, arguments...);
}
#include <thread>
#define __stdcall
inline unsigned long WaitForMultipleObjects(unsigned long count, const HANDLE* handles, BOOL,
                                            unsigned long milliseconds) {
    // Waiting for all of them: in turn is the same, since none is given back.
    for (unsigned long i = 0; i < count; ++i) {
        if (ME_WaitForSingleObject(handles[i], milliseconds) != ME_WAIT_OBJECT_0) {
            return ME_WAIT_TIMEOUT;
        }
    }
    return ME_WAIT_OBJECT_0;
}
// The handle of a thread is an event that is set when the thread ends.
inline uintptr_t _beginthreadex(void*, unsigned, unsigned(__stdcall* function)(void*),
                                void* argument, unsigned, unsigned*) {
    HANDLE ended = ME_CreateEvent(TRUE, FALSE);
    std::thread([=] {
        function(argument);
        ME_SetEvent(ended);
    }).detach();
    return reinterpret_cast<uintptr_t>(ended);
}
// CreateThread: the thread starts at once, which is also what ResumeThread asks for.
using LPTHREAD_START_ROUTINE = unsigned long (*)(void*);
#define CREATE_SUSPENDED 4
inline HANDLE CreateThread(void*, size_t, LPTHREAD_START_ROUTINE function, void* argument,
                           unsigned long, unsigned long*) {
    HANDLE ended = ME_CreateEvent(TRUE, FALSE);
    std::thread([=] {
        function(argument);
        ME_SetEvent(ended);
    }).detach();
    return ended;
}
inline unsigned long ResumeThread(HANDLE) {
    return 0;
}
// The interlocked operations, on 32-bit and 64-bit values.
template <typename T> struct MeSame {
    using type = T;
};
template <typename T> inline T InterlockedExchange(volatile T* target, typename MeSame<T>::type v) {
    return __atomic_exchange_n(target, v, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T InterlockedCompareExchange(volatile T* target, typename MeSame<T>::type exchange,
                                    typename MeSame<T>::type comparand) {
    __atomic_compare_exchange_n(target, &comparand, exchange, false, __ATOMIC_SEQ_CST,
                                __ATOMIC_SEQ_CST);
    return comparand;
}
template <typename T> inline T InterlockedIncrement(volatile T* target) {
    return __atomic_add_fetch(target, 1, __ATOMIC_SEQ_CST);
}
inline unsigned long GetLastError() {
    return 0;
}
inline unsigned long WaitForSingleObjectEx(HANDLE handle, unsigned long milliseconds, BOOL) {
    return ME_WaitForSingleObject(handle, milliseconds);
}
#endif

#ifdef ME_NATIVE_D3D12
// MinGW's DXGI headers predate this call; it is in DXGI itself.
#include <windows.h>
inline HRESULT DXGIDeclareAdapterRemovalSupport() {
    using Function = HRESULT(WINAPI*)();
    HMODULE module = LoadLibraryA("dxgi.dll");
    Function function = module ? reinterpret_cast<Function>(reinterpret_cast<void*>(
                                     GetProcAddress(module, "DXGIDeclareAdapterRemovalSupport")))
                               : nullptr;
    return function ? function() : S_OK;
}
#endif
