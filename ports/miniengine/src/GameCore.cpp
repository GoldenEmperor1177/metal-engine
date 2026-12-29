// The application loop, in place of MiniEngine's Win32 one. It renders into an offscreen window, or
// with -window 1 into one on the screen.
//
// Options besides MiniEngine's own:
//   -frames N       stop after N frames (default 300, or never with a window)
//   -window 1       show the viewer on screen: W A S D to move, Q and E down and up, drag the mouse
//                   to look, left Shift to slow down, Escape to quit
//   -vsync 0|1      with a window: present every frame with the sync interval 1 (the default) or 0
//   -capture FILE   save the last frame as a PNG
//   -benchmark 1    report frame times, leaving out the first frames
//   -flythrough 1   move the camera through the scene over the run
//   -sequence DIR   save every frame as DIR/frame00000.png and so on, without the text on screen

#include "pch.h"

#include "BufferManager.h"
#include "Camera.h"
#include "CommandContext.h"
#include "Display.h"
#include "GameCore.h"
#include "GameInput.h"
#include "GraphicsCore.h"
#include "PortWindow.h"
#include "PostEffects.h"
#include "SystemTime.h"
#include "Util/CommandLineArg.h"

#include <metal_engine.h>

#include <algorithm>

namespace Graphics {
extern IDXGISwapChain1* s_SwapChain1;
}

// Added to Display.cpp: makes MiniEngine time its frames instead of taking each as 1/60 s.
void MePortMeasureFrames(bool vsync); // namespace Graphics

namespace {

// How far through the flight the current frame is, or negative without one.
float s_Flight = -1.0f;

// Off while saving every frame: the timings on screen would be those of the saving.
bool s_ShowText = true;

} // namespace

// ModelViewer calls this in place of its camera controller when it returns true. The flight goes
// down the length of Sponza's atrium, sinking towards the floor and passing beside the curtain
// that hangs in the middle.
bool MePortCamera(Math::Camera& camera) {
    if (s_Flight < 0.0f) {
        return false;
    }
    const float eased = s_Flight * s_Flight * (3.0f - 2.0f * s_Flight);
    const float x = 800.0f - 1750.0f * eased;
    const float y = 450.0f - 230.0f * eased;
    const float z = -40.0f + 210.0f * sinf(eased * 3.1415927f);
    const Math::Vector3 eye(x, y, z);
    const Math::Vector3 at(x - 600.0f, y - 90.0f, -40.0f + (z + 40.0f) * 0.2f);
    camera.SetEyeAtUp(eye, at, Math::Vector3(Math::kYUnitVector));
    camera.Update();
    return true;
}

namespace GameCore {

bool gIsSupending = false;
HWND g_hWnd = 0;

bool IGameApp::IsDone(void) {
    return GameInput::IsFirstPressed(GameInput::kKey_escape);
}

namespace {

void Log(const char* message) {
    fprintf(stderr, "metal-engine: %s\n", message);
}

void Frame(IGameApp& game) {
    using namespace Graphics;

    EngineProfiling::Update();
    const float delta = Graphics::GetFrameTime();
    GameInput::Update(delta);
    EngineTuning::Update(delta);

    game.Update(delta);
    game.RenderScene();
    PostEffects::Render();

    GraphicsContext& ui = GraphicsContext::Begin(L"Render UI");
    ui.TransitionResource(g_OverlayBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, true);
    ui.ClearColor(g_OverlayBuffer);
    ui.SetRenderTarget(g_OverlayBuffer.GetRTV());
    ui.SetViewportAndScissor(0, 0, g_OverlayBuffer.GetWidth(), g_OverlayBuffer.GetHeight());
    game.RenderUI(ui);

    ui.SetRenderTarget(g_OverlayBuffer.GetRTV());
    ui.SetViewportAndScissor(0, 0, g_OverlayBuffer.GetWidth(), g_OverlayBuffer.GetHeight());
    if (s_ShowText) {
        EngineTuning::Display(ui, 10.0f, 40.0f, 1900.0f, 1040.0f);
    }
    ui.Finish();

    Display::Present();
}

// Frame times after the warm-up, which covers loading and the first use of every shader.
void ReportFrameTimes(std::vector<double> milliseconds) {
    const size_t warmup = std::min<size_t>(120, milliseconds.size() / 5);
    milliseconds.erase(milliseconds.begin(), milliseconds.begin() + warmup);
    if (milliseconds.empty()) {
        return;
    }
    double total = 0.0;
    for (const double time : milliseconds) {
        total += time;
    }
    std::sort(milliseconds.begin(), milliseconds.end());
    const size_t count = milliseconds.size();
    const double average = total / static_cast<double>(count);
    printf("benchmark: %zu frames after %zu of warm-up\n", count, warmup);
    printf("  average %.2f ms (%.1f frames a second)\n", average, 1000.0 / average);
    printf("  median %.2f ms, 99th percentile %.2f ms, slowest %.2f ms\n", milliseconds[count / 2],
           milliseconds[count * 99 / 100], milliseconds[count - 1]);
}

} // namespace

int RunPortApplication(IGameApp& game, int argc, char** argv) {
    ME_SetLogCallback(Log);

    std::vector<std::wstring> arguments;
    for (int i = 0; i < argc; ++i) {
        arguments.push_back(Utility::UTF8ToWideString(argv[i]));
    }
    std::vector<wchar_t*> pointers;
    for (std::wstring& argument : arguments) {
        pointers.push_back(&argument[0]);
    }
    CommandLineArgs::Initialize(argc, pointers.data());

    uint32_t window = 0;
    CommandLineArgs::GetInteger(L"window", window);
    uint32_t frames = window != 0 ? UINT32_MAX : 300;
    CommandLineArgs::GetInteger(L"frames", frames);
    std::wstring capture;
    CommandLineArgs::GetString(L"capture", capture);
    uint32_t benchmark = 0;
    CommandLineArgs::GetInteger(L"benchmark", benchmark);
    uint32_t vsync = 1;
    CommandLineArgs::GetInteger(L"vsync", vsync);
    uint32_t flythrough = 0;
    CommandLineArgs::GetInteger(L"flythrough", flythrough);
    std::wstring sequence;
    CommandLineArgs::GetString(L"sequence", sequence);
    s_ShowText = sequence.empty();

    if (window != 0) {
        void* view =
            PortWindow::Open(Graphics::g_DisplayWidth, Graphics::g_DisplayHeight, "Metal Engine");
        if (view == nullptr) {
            fputs("there is no screen to open a window on\n", stderr);
            return 1;
        }
        g_hWnd = ME_RegisterNativeView(view);
    } else {
        g_hWnd = ME_CreateOffscreenWindow(Graphics::g_DisplayWidth, Graphics::g_DisplayHeight);
    }
    if (g_hWnd == 0) {
        fputs("could not create a window\n", stderr);
        return 1;
    }

    Graphics::Initialize(game.RequiresRaytracingSupport());
    SystemTime::Initialize();
    GameInput::Initialize();
    EngineTuning::Initialize();
    game.Startup();

    const int64_t start = SystemTime::GetCurrentTick();
    uint32_t rendered = 0;
    std::vector<double> times;
    int64_t previous = start;
    int result = 0;
    int64_t titled = start;
    uint32_t titled_frames = 0;
    while (rendered < frames && !game.IsDone() && result == 0) {
        if (window != 0) {
            if (!PortWindow::Pump()) {
                break;
            }
            const double elapsed =
                SystemTime::TimeBetweenTicks(titled, SystemTime::GetCurrentTick());
            if (elapsed >= 1.0) {
                char title[64];
                snprintf(title, sizeof(title), "Metal Engine  %.0f frames a second, vsync %s",
                         (rendered - titled_frames) / elapsed, vsync != 0 ? "on" : "off");
                PortWindow::SetTitle(title);
                titled = SystemTime::GetCurrentTick();
                titled_frames = rendered;
            }
        }
        if (flythrough != 0) {
            s_Flight = static_cast<float>(rendered) / static_cast<float>(std::max(frames - 1, 1u));
        }
        Frame(game);
        // With VSync set MiniEngine takes every frame to last a sixtieth of a second, which holds
        // for saved frames. On a screen of any refresh rate it has to measure, from the second
        // frame on: before the first has been presented there is no time to measure from.
        if (window != 0 && rendered == 0) {
            MePortMeasureFrames(vsync != 0);
        }
        if (!sequence.empty()) {
            char name[32];
            snprintf(name, sizeof(name), "/frame%05u.png", rendered);
            const std::string path = MeNarrow(sequence.c_str()) + name;
            if (FAILED(ME_SaveBackBufferPNG(Graphics::s_SwapChain1, path.c_str()))) {
                fprintf(stderr, "could not save %s\n", path.c_str());
                result = 1;
            }
        }
        const int64_t now = SystemTime::GetCurrentTick();
        times.push_back(SystemTime::TimeBetweenTicks(previous, now) * 1000.0);
        previous = now;
        ++rendered;
    }
    Graphics::g_CommandManager.IdleGPU();
    const double seconds = SystemTime::TimeBetweenTicks(start, SystemTime::GetCurrentTick());
    printf("%u frames in %.2f s\n", rendered, seconds);
    if (benchmark != 0) {
        ReportFrameTimes(times);
    }

    if (!capture.empty()) {
        // MiniEngine's WideStringToUTF8 returns nothing on Windows itself.
        const std::string path = MeNarrow(capture.c_str());
        if (FAILED(ME_SaveBackBufferPNG(Graphics::s_SwapChain1, path.c_str()))) {
            fprintf(stderr, "could not save %s\n", path.c_str());
            result = 1;
        }
    }

    game.Cleanup();
    GameInput::Shutdown();
    Graphics::Shutdown();
    ME_ReleaseWindow(g_hWnd);
    if (window != 0) {
        PortWindow::Close();
    }
    return result;
}

} // namespace GameCore
