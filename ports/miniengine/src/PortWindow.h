#pragma once

// A macOS window with keyboard and mouse state, for the windowed viewer. Plain C++ types only:
// AppKit's headers and the Windows ones both define BOOL, so this is all the two sides share.

namespace PortWindow {

// The keys MiniEngine's viewer and its settings menu use.
enum Key {
    kEscape,
    kW,
    kA,
    kS,
    kD,
    kQ,
    kE,
    kShift,
    kReturn,
    kBackspace,
    kLeft,
    kRight,
    kUp,
    kDown,
    kKeyCount
};

// Opens a window showing width by height pixels and returns its view, or null if there is no
// desktop to open it on.
void* Open(unsigned width, unsigned height, const char* title);
void SetTitle(const char* title);
// Handles pending events. Returns false once the window has been closed.
bool Pump();
void Close();

bool IsDown(Key key);
// Mouse movement with a button held since the last call, in points; up is positive.
void TakeMouseMovement(float* right, float* up);

} // namespace PortWindow
