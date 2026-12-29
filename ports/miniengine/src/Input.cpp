// Keyboard and mouse for the windowed viewer. There is no gamepad, and without a window nothing is
// ever pressed.

#include "pch.h"

#include "GameInput.h"
#include "PortWindow.h"

namespace GameInput {

namespace {

struct Binding {
    DigitalInput input;
    PortWindow::Key key;
};

constexpr Binding kBindings[] = {
    {kKey_escape, PortWindow::kEscape}, {kKey_w, PortWindow::kW},
    {kKey_a, PortWindow::kA},           {kKey_s, PortWindow::kS},
    {kKey_d, PortWindow::kD},           {kKey_q, PortWindow::kQ},
    {kKey_e, PortWindow::kE},           {kKey_lshift, PortWindow::kShift},
    {kKey_return, PortWindow::kReturn}, {kKey_back, PortWindow::kBackspace},
    {kKey_left, PortWindow::kLeft},     {kKey_right, PortWindow::kRight},
    {kKey_up, PortWindow::kUp},         {kKey_down, PortWindow::kDown},
};

// MiniEngine's scale from mouse counts to radians.
constexpr float kMouseScale = 0.0018f;

bool s_Pressed[kNumDigitalInputs];
bool s_Before[kNumDigitalInputs];
float s_Held[kNumDigitalInputs];
float s_Analog[kNumAnalogInputs];

} // namespace

void Initialize() {}
void Shutdown() {}

void Update(float frameDelta) {
    memcpy(s_Before, s_Pressed, sizeof(s_Pressed));
    for (const Binding& binding : kBindings) {
        const bool down = PortWindow::IsDown(binding.key);
        s_Pressed[binding.input] = down;
        s_Held[binding.input] =
            down && s_Before[binding.input] ? s_Held[binding.input] + frameDelta : 0.0f;
    }
    float right = 0.0f;
    float up = 0.0f;
    PortWindow::TakeMouseMovement(&right, &up);
    s_Analog[kAnalogMouseX] = right * kMouseScale;
    s_Analog[kAnalogMouseY] = up * kMouseScale;
}

bool IsAnyPressed(void) {
    for (const Binding& binding : kBindings) {
        if (s_Pressed[binding.input]) {
            return true;
        }
    }
    return false;
}
bool IsPressed(DigitalInput input) {
    return s_Pressed[input];
}
bool IsFirstPressed(DigitalInput input) {
    return s_Pressed[input] && !s_Before[input];
}
bool IsReleased(DigitalInput input) {
    return !s_Pressed[input];
}
bool IsFirstReleased(DigitalInput input) {
    return !s_Pressed[input] && s_Before[input];
}
float GetDurationPressed(DigitalInput input) {
    return s_Held[input];
}
float GetAnalogInput(AnalogInput input) {
    return s_Analog[input];
}
float GetTimeCorrectedAnalogInput(AnalogInput) {
    return 0.0f; // only gamepad sticks and triggers are read this way
}

} // namespace GameInput
