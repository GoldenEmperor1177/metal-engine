// The window and message loop of a sample, in place of Microsoft's Win32Application. It runs a
// fixed number of frames on a window that is never shown, then saves the last presented frame.
// The sample's precompiled header has to come first, so the formatter must not reorder these.
// clang-format off
#include "stdafx.h"
#include "DXSample.h"
#include "Win32Application.h"
// clang-format on
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <metal_engine.h>
#include <string>

int WINAPI MeWinMain(HINSTANCE, HINSTANCE, LPSTR, int);

static IDXGISwapChain* g_swap_chain = nullptr;
static int g_argc = 0;
static char** g_argv = nullptr;

void MeRegisterSwapChain(IDXGISwapChain* swap_chain) {
    g_swap_chain = swap_chain;
}

long MeReadFile(const wchar_t* name, unsigned char** data, unsigned* size) {
    std::string narrow;
    for (const wchar_t* c = name; *c; ++c)
        narrow.push_back(static_cast<char>(*c));
    FILE* file = fopen(narrow.c_str(), "rb");
    if (!file)
        throw std::exception();
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    *data = static_cast<unsigned char*>(malloc(static_cast<size_t>(length)));
    *size = static_cast<unsigned>(length);
    size_t got = fread(*data, 1, static_cast<size_t>(length), file);
    fclose(file);
    if (got != static_cast<size_t>(length))
        throw std::exception();
    return 0;
}

unsigned MeModulePath(wchar_t* path, unsigned size) {
    // The folder of the program, where the .cso files are put next to it.
    std::string narrow = g_argv[0];
    if (narrow.size() + 1 > size)
        return size;
    for (size_t i = 0; i <= narrow.size(); ++i)
        path[i] = static_cast<wchar_t>(narrow[i]);
    return static_cast<unsigned>(narrow.size());
}

wchar_t* MeLastSlash(wchar_t* path) {
    wchar_t* last = nullptr;
    for (wchar_t* c = path; *c; ++c)
        if (*c == L'/' || *c == L'\\')
            last = c;
    return last;
}

HWND Win32Application::m_hwnd = HWND();

LRESULT CALLBACK Win32Application::WindowProc(HWND, UINT, WPARAM, LPARAM) {
    return 0;
}

int Win32Application::Run(DXSample* sample, HINSTANCE, int) {
    int frames = 60;
    const char* capture = nullptr;
    std::vector<std::wstring> wide;
    for (int i = 0; i < g_argc; ++i) {
        std::string a = g_argv[i];
        if (a == "-frames" && i + 1 < g_argc) {
            frames = atoi(g_argv[++i]);
            continue;
        }
        if (a == "-capture" && i + 1 < g_argc) {
            capture = g_argv[++i];
            continue;
        }
        wide.emplace_back(a.begin(), a.end());
    }
    std::vector<wchar_t*> pointers;
    for (auto& w : wide)
        pointers.push_back(&w[0]);
    sample->ParseCommandLineArgs(pointers.data(), static_cast<int>(pointers.size()));

    m_hwnd = ME_CreateOffscreenWindow(sample->GetWidth(), sample->GetHeight());
    sample->OnInit();
    for (int i = 0; i < frames; ++i) {
        sample->OnUpdate();
        sample->OnRender();
        if (getenv("ME_TRACE") && g_swap_chain) {
            IDXGISwapChain3* chain = nullptr;
            if (SUCCEEDED(g_swap_chain->QueryInterface(IID_PPV_ARGS(&chain)))) {
                fprintf(stderr, "frame %d: back buffer %u\n", i,
                        chain->GetCurrentBackBufferIndex());
                chain->Release();
            }
        }
    }
    // OnDestroy waits for the GPU to finish, so the picture is of the last frame and not of one
    // that is still being drawn.
    sample->OnDestroy();
    int result = 0;
    if (capture && g_swap_chain) {
        if (FAILED(ME_SaveBackBufferPNG(g_swap_chain, capture))) {
            fprintf(stderr, "could not save %s\n", capture);
            result = 1;
        }
    }
    ME_ReleaseWindow(m_hwnd);
    printf("%s: %d frames\n", g_argv[0], frames);
    return result;
}

static void print_log(const char* message) {
    fprintf(stderr, "%s\n", message);
}

int main(int argc, char** argv) {
    ME_SetLogCallback(print_log);
    g_argc = argc;
    g_argv = argv;
    return MeWinMain(nullptr, nullptr, nullptr, 1);
}
