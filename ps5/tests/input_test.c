#include <SDL3/SDL.h>
#include "platform/platform.h"
#include "ps5_platform.h"
#include <assert.h>

static bool connected;
static unsigned shuts, motion_commands, rumble_commands;
static uint64_t clock_ns = 1000000;
static uint8_t small, large;

uint64_t plat_now_ns(void) { return clock_ns; }
bool ps5_input_init(void) { return true; }
void ps5_input_shutdown(void) { ++shuts; }
bool ps5_input_poll(Ps5PadState *out) {
    *out = (Ps5PadState){.buttons = 0x4000, .lx = 0, .ly = 128, .rx = 255, .r2 = 255,
                         .accel = {1.0f, 0.0f, 0.0f}, .gyro = {0.0f, 1.0f, 0.0f}};
    return connected;
}
bool ps5_input_set_motion(bool enabled) {
    assert(enabled == (motion_commands == 0));
    motion_commands++;
    return true;
}
bool ps5_input_set_rumble(uint8_t hi, uint8_t lo) {
    small = hi;
    large = lo;
    ++rumble_commands;
    return true;
}
int main(void) {
    assert(!SDL_OpenGamepad(1) && shuts == 1);
    connected = true;
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    assert(ids && n == 1 && ids[0] == 1 && ids[1] == 0);
    SDL_Gamepad *pad = SDL_OpenGamepad(ids[0]);
    SDL_free(ids);
    assert(pad && SDL_OpenGamepad(1) == pad && !SDL_OpenGamepad(2));
    SDL_CloseGamepad(pad);
    assert(SDL_GamepadConnected(pad) && shuts == 1);
    assert(SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5);
    assert(SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH));
    assert(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST));
    assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) == -32768);
    assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) == 0);
    assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX) == 32767);
    assert(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 32767);
    assert(SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_ACCEL, true));
    assert(SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, true));
    assert(motion_commands == 1);
    float values[3];
    assert(SDL_GetGamepadSensorData(pad, SDL_SENSOR_ACCEL, values, 3) && values[0] == SDL_STANDARD_GRAVITY);
    assert(SDL_GetGamepadSensorData(pad, SDL_SENSOR_GYRO, values, 3) && values[1] == 1.0f);
    assert(SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_ACCEL, false) && motion_commands == 1);
    assert(SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, false) && motion_commands == 2);
    assert(SDL_RumbleGamepad(pad, 0xff00, 0xaa00, 10) && small == 0xaa && large == 0xff);
    clock_ns += 10000000;
    SDL_UpdateGamepads();
    assert(rumble_commands == 2 && small == 0 && large == 0);
    connected = false;
    SDL_UpdateGamepads();
    assert(!SDL_GamepadConnected(pad) && !SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH));
    SDL_CloseGamepad(pad);
    assert(shuts == 2);
    return 0;
}
