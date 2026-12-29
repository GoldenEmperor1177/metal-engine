#pragma once

// Functions that stand in for the Windows window, event and capture calls a D3D12 program needs.

#include <dxgi1_4.h>

#define ME_INFINITE 0xFFFFFFFFu
#define ME_WAIT_OBJECT_0 0u
#define ME_WAIT_TIMEOUT 258u

extern "C" {

// Creates an event for ID3D12Fence::SetEventOnCompletion. Close it with ME_CloseHandle.
HANDLE ME_CreateEvent(BOOL manual_reset, BOOL initially_set);
BOOL ME_SetEvent(HANDLE event);
BOOL ME_ResetEvent(HANDLE event);
DWORD ME_WaitForSingleObject(HANDLE event, DWORD milliseconds);
BOOL ME_CloseHandle(HANDLE event);

// Returns a window handle that CreateSwapChainForHwnd accepts, or 0 on failure.
// An offscreen window has no screen presence; frames are rendered and can be saved as images.
HWND ME_CreateOffscreenWindow(UINT width, UINT height);
// Wraps an existing NSView. The view gets a CAMetalLayer.
HWND ME_RegisterNativeView(void* ns_view);
void ME_ReleaseWindow(HWND window);

// Receives diagnostics such as shader conversion failures. Pass null to stop.
void ME_SetLogCallback(void (*callback)(const char* message));

// Records a GPU trace of everything the program submits until ME_EndGpuCapture, for Xcode's Metal
// tools. The path must end in .gputrace and must not exist yet. The program has to be started with
// the environment variable MTL_CAPTURE_ENABLED=1, or Metal refuses to capture and this fails.
// Names the program gives to objects (SetName) and to stretches of commands (BeginEvent) show up
// in the trace.
HRESULT ME_BeginGpuCapture(const char* path);
void ME_EndGpuCapture(void);

// Whether the GPU is an Apple silicon one (family Apple 7, the M1, or later), which this library is
// made for. Other GPUs, such as the virtual one of a hosted build machine, lack some things (a
// mirrored clamp to the edge, a transparent black border, ray tracing) and fewer texture slots. A
// program that needs them can check this and skip.
BOOL ME_GpuIsAppleSilicon(void);

// Writes the current back buffer of a swap chain created by this library to a PNG file.
HRESULT ME_SaveBackBufferPNG(IDXGISwapChain* swap_chain, const char* path);
}
