#include <metal_engine.h>

#include "core/event.h"
#include "core/log.h"
#include "dxgi/swapchain.h"

extern "C" {

HANDLE ME_CreateEvent(BOOL manual_reset, BOOL initially_set) {
    return new me::Event(manual_reset != FALSE, initially_set != FALSE);
}

BOOL ME_SetEvent(HANDLE event) {
    if (event == nullptr) {
        return FALSE;
    }
    static_cast<me::Event*>(event)->set();
    return TRUE;
}

BOOL ME_ResetEvent(HANDLE event) {
    if (event == nullptr) {
        return FALSE;
    }
    static_cast<me::Event*>(event)->reset();
    return TRUE;
}

DWORD ME_WaitForSingleObject(HANDLE event, DWORD milliseconds) {
    if (event == nullptr) {
        return ME_WAIT_TIMEOUT;
    }
    return static_cast<me::Event*>(event)->wait(milliseconds) ? ME_WAIT_OBJECT_0 : ME_WAIT_TIMEOUT;
}

BOOL ME_CloseHandle(HANDLE event) {
    delete static_cast<me::Event*>(event);
    return TRUE;
}

void ME_SetLogCallback(void (*callback)(const char* message)) {
    me::set_log_callback(callback);
}

HRESULT ME_SaveBackBufferPNG(IDXGISwapChain* swap_chain, const char* path) {
    auto* chain = dynamic_cast<me::dxgi::SwapChain*>(swap_chain);
    if (chain == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }
    return chain->save_last_frame(path);
}
}
