/* SDL3 gamepad subset used by runtime/input.c on the PS5 target. */
#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>

#include "input.h"
#include "input_wsys.h"
#include "platform/platform.h"
#include "ps5_platform.h"

struct SDL_Gamepad {
    Ps5PadState sample;
    unsigned opens;
    bool connected;
    unsigned sensors;
    uint64_t rumble_until;
};

static SDL_Gamepad dualsense;

bool SDLCALL SDL_InitSubSystem(SDL_InitFlags flags) { return flags == SDL_INIT_GAMEPAD; }
bool SDLCALL SDL_Init(SDL_InitFlags flags) { return SDL_InitSubSystem(flags); }
const char *SDLCALL SDL_GetError(void) { return "PS5 gamepad subsystem"; }
void SDLCALL SDL_free(void *mem) { free(mem); }

void SDLCALL SDL_UpdateGamepads(void) {
    if (!dualsense.opens) return;
    dualsense.connected = ps5_input_poll(&dualsense.sample);
    if (dualsense.rumble_until && (!dualsense.connected || plat_now_ms() >= dualsense.rumble_until)) {
        ps5_input_set_rumble(0, 0);
        dualsense.rumble_until = 0;
    }
}

SDL_JoystickID *SDLCALL SDL_GetGamepads(int *count) {
    SDL_JoystickID *ids = calloc(2, sizeof *ids);
    if (count) *count = ids ? 1 : 0;
    if (ids) ids[0] = 1;
    return ids;
}

SDL_Gamepad *SDLCALL SDL_OpenGamepad(SDL_JoystickID id) {
    if (id != 1) return NULL;
    if (dualsense.opens) {
        if (!dualsense.connected) return NULL;
        ++dualsense.opens;
        return &dualsense;
    }
    if (!ps5_input_init()) return NULL;
    if (!ps5_input_poll(&dualsense.sample)) {
        ps5_input_shutdown();
        return NULL;
    }
    dualsense.connected = true;
    dualsense.opens = 1;
    return &dualsense;
}

void SDLCALL SDL_CloseGamepad(SDL_Gamepad *gamepad) {
    if (gamepad != &dualsense || !dualsense.opens) return;
    if (--dualsense.opens == 0) {
        if (dualsense.rumble_until) ps5_input_set_rumble(0, 0);
        ps5_input_shutdown();
        dualsense = (SDL_Gamepad){0};
    }
}

bool SDLCALL SDL_GamepadConnected(SDL_Gamepad *gamepad) {
    return gamepad == &dualsense && dualsense.connected;
}

SDL_JoystickID SDLCALL SDL_GetGamepadID(SDL_Gamepad *gamepad) { return gamepad == &dualsense ? 1 : 0; }

const char *SDLCALL SDL_GetGamepadName(SDL_Gamepad *gamepad) {
    return gamepad == &dualsense ? "DualSense Wireless Controller" : NULL;
}

SDL_GamepadType SDLCALL SDL_GetGamepadType(SDL_Gamepad *gamepad) {
    return gamepad == &dualsense ? SDL_GAMEPAD_TYPE_PS5 : SDL_GAMEPAD_TYPE_UNKNOWN;
}

SDL_PropertiesID SDLCALL SDL_GetGamepadProperties(SDL_Gamepad *gamepad) { return gamepad == &dualsense ? 1 : 0; }

bool SDLCALL SDL_GetBooleanProperty(SDL_PropertiesID props, const char *name, bool fallback) {
    return props == 1 && name && !strcmp(name, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN) ? true : fallback;
}

bool SDLCALL SDL_GetGamepadButton(SDL_Gamepad *gamepad, SDL_GamepadButton button) {
    /* ScePad physical-position bits. The upstream runtime applies the game's bindings. */
    static const uint32_t masks[SDL_GAMEPAD_BUTTON_COUNT] = {
        [SDL_GAMEPAD_BUTTON_SOUTH] = 0x4000, [SDL_GAMEPAD_BUTTON_EAST] = 0x2000,
        [SDL_GAMEPAD_BUTTON_WEST] = 0x8000, [SDL_GAMEPAD_BUTTON_NORTH] = 0x1000,
        [SDL_GAMEPAD_BUTTON_BACK] = 0x0001, [SDL_GAMEPAD_BUTTON_START] = 0x0008,
        [SDL_GAMEPAD_BUTTON_LEFT_STICK] = 0x0002, [SDL_GAMEPAD_BUTTON_RIGHT_STICK] = 0x0004,
        [SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = 0x0400, [SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = 0x0800,
        [SDL_GAMEPAD_BUTTON_DPAD_UP] = 0x0010, [SDL_GAMEPAD_BUTTON_DPAD_DOWN] = 0x0040,
        [SDL_GAMEPAD_BUTTON_DPAD_LEFT] = 0x0080, [SDL_GAMEPAD_BUTTON_DPAD_RIGHT] = 0x0020,
        [SDL_GAMEPAD_BUTTON_TOUCHPAD] = 0x100000,
    };
    return SDL_GamepadConnected(gamepad) && (unsigned)button < SDL_GAMEPAD_BUTTON_COUNT &&
           (gamepad->sample.buttons & masks[button]) != 0;
}

static Sint16 stick_axis(uint8_t value) {
    int centered = (int)value - 128;
    return (Sint16)(centered < 0 ? centered * 256 : centered * 32767 / 127);
}

Sint16 SDLCALL SDL_GetGamepadAxis(SDL_Gamepad *gamepad, SDL_GamepadAxis axis) {
    if (!SDL_GamepadConnected(gamepad)) return 0;
    const Ps5PadState *s = &gamepad->sample;
    switch (axis) {
    case SDL_GAMEPAD_AXIS_LEFTX: return stick_axis(s->lx);
    case SDL_GAMEPAD_AXIS_LEFTY: return stick_axis(s->ly);
    case SDL_GAMEPAD_AXIS_RIGHTX: return stick_axis(s->rx);
    case SDL_GAMEPAD_AXIS_RIGHTY: return stick_axis(s->ry);
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return (Sint16)(s->l2 * 32767 / 255);
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return (Sint16)(s->r2 * 32767 / 255);
    default: return 0;
    }
}

SDL_GamepadButtonLabel SDLCALL SDL_GetGamepadButtonLabel(SDL_Gamepad *gamepad, SDL_GamepadButton button) {
    if (gamepad != &dualsense) return SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return SDL_GAMEPAD_BUTTON_LABEL_CROSS;
    case SDL_GAMEPAD_BUTTON_EAST: return SDL_GAMEPAD_BUTTON_LABEL_CIRCLE;
    case SDL_GAMEPAD_BUTTON_WEST: return SDL_GAMEPAD_BUTTON_LABEL_SQUARE;
    case SDL_GAMEPAD_BUTTON_NORTH: return SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE;
    default: return SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
    }
}

static unsigned sensor_bit(SDL_SensorType type) {
    return type == SDL_SENSOR_ACCEL ? 1 : type == SDL_SENSOR_GYRO ? 2 : 0;
}

bool SDLCALL SDL_GamepadHasSensor(SDL_Gamepad *gamepad, SDL_SensorType type) {
    return gamepad == &dualsense && sensor_bit(type) != 0;
}

bool SDLCALL SDL_SetGamepadSensorEnabled(SDL_Gamepad *gamepad, SDL_SensorType type, bool enabled) {
    if (!SDL_GamepadConnected(gamepad) || !sensor_bit(type)) return false;
    unsigned old = gamepad->sensors;
    unsigned next = enabled ? old | sensor_bit(type) : old & ~sensor_bit(type);
    if (!!old != !!next && !ps5_input_set_motion(next != 0)) return false;
    gamepad->sensors = next;
    return true;
}

float SDLCALL SDL_GetGamepadSensorDataRate(SDL_Gamepad *gamepad, SDL_SensorType type) {
    (void)gamepad;
    (void)type;
    return 0.0f; /* The ScePad polling API does not report a sampling rate. */
}

bool SDLCALL SDL_GetGamepadSensorData(SDL_Gamepad *gamepad, SDL_SensorType type, float *data, int count) {
    if (!SDL_GamepadConnected(gamepad) || !data || count < 3 || !(gamepad->sensors & sensor_bit(type))) return false;
    const float *source = type == SDL_SENSOR_ACCEL ? gamepad->sample.accel : gamepad->sample.gyro;
    float scale = type == SDL_SENSOR_ACCEL ? SDL_STANDARD_GRAVITY : 1.0f;
    for (int i = 0; i < 3; ++i) data[i] = source[i] * scale;
    return true;
}

bool SDLCALL SDL_RumbleGamepad(SDL_Gamepad *gamepad, Uint16 low, Uint16 high, Uint32 duration_ms) {
    if (!SDL_GamepadConnected(gamepad)) return false;
    if (!duration_ms) low = high = 0;
    if (!ps5_input_set_rumble((uint8_t)(high >> 8), (uint8_t)(low >> 8))) return false;
    gamepad->rumble_until = low || high ? plat_now_ms() + duration_ms : 0;
    return true;
}

bool SDLCALL SDL_RumbleGamepadTriggers(SDL_Gamepad *gamepad, Uint16 left, Uint16 right, Uint32 duration_ms) {
    (void)gamepad;
    (void)left;
    (void)right;
    (void)duration_ms;
    return false;
}

int ikb_foreground(void) { return 1; }
int ikb_down(int key) { (void)key; return 0; }
int ikb_escape(void) { return 0; }
int ikb_captured(void) { return 0; }
void ikb_mouse_take(int32_t *dx, int32_t *dy) { *dx = *dy = 0; }
void ikb_cursor_update(void) {}
void ikb_menu_closed(void) {}
uint32_t input_key_char(int key) { (void)key; return 0; }
int input_flight_key(void) { return 0; }
void input_cursor_suspend(int on) { (void)on; }
int input_cursor_released(void) { return 0; }
