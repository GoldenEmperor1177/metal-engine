#pragma once

// PIX is a Windows profiler, but its event markers have a use here: they are passed on to the
// command list, and Metal Engine turns them into debug groups that Xcode's GPU tools show.

#include <Windows.h>
#include <d3d12.h>

#include <cstring>
#include <cwchar>

inline void PIXBeginEvent(ID3D12GraphicsCommandList* list, UINT64, const wchar_t* text) {
    list->BeginEvent(0, text, static_cast<UINT>((std::wcslen(text) + 1) * sizeof(wchar_t)));
}
inline void PIXBeginEvent(ID3D12GraphicsCommandList* list, UINT64, const char* text) {
    list->BeginEvent(1, text, static_cast<UINT>(std::strlen(text) + 1));
}
inline void PIXEndEvent(ID3D12GraphicsCommandList* list) {
    list->EndEvent();
}
inline void PIXSetMarker(ID3D12GraphicsCommandList* list, UINT64, const wchar_t* text) {
    list->SetMarker(0, text, static_cast<UINT>((std::wcslen(text) + 1) * sizeof(wchar_t)));
}
inline void PIXSetMarker(ID3D12GraphicsCommandList* list, UINT64, const char* text) {
    list->SetMarker(1, text, static_cast<UINT>(std::strlen(text) + 1));
}

// Any other form, such as a command queue or a format string with arguments, does nothing.
template <typename... Arguments> void PIXBeginEvent(Arguments...) {}
template <typename... Arguments> void PIXEndEvent(Arguments...) {}
template <typename... Arguments> void PIXSetMarker(Arguments...) {}
