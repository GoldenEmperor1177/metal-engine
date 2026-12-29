// The comparison renders offscreen only: there is no window and no input on Windows.
#include "PortWindow.h"

namespace PortWindow {

void* Open(unsigned, unsigned, const char*) {
    return nullptr;
}
void SetTitle(const char*) {}
bool Pump() {
    return false;
}
void Close() {}
bool IsDown(Key) {
    return false;
}
void TakeMouseMovement(float* right, float* up) {
    *right = 0.0f;
    *up = 0.0f;
}

} // namespace PortWindow
