#include "ps5_platform.h"

#include <string.h>

#ifdef __PROSPERO__
/*
 * ScePadData layout adapted from Cloudiny / PS5 TOTK Recomp Contributors
 * (MIT), ps5/sdl3_ps5.c at 4244c16445dd787943f9828e7847ee623cda093b.
 * The license is in licenses/totk-ps5-recomp.txt.
 */
typedef struct {
    uint32_t buttons;
    uint8_t lx, ly, rx, ry, l2, r2;
    uint8_t reserved0[2];
    float orientation[4];
    float acceleration[3];
    float angular_velocity[3];
    uint8_t touch_data[24];
    uint8_t connected;
    uint8_t reserved1[64];
} ScePadSample;

_Static_assert(offsetof(ScePadSample, acceleration) == 0x1c, "ScePadData.acceleration ABI");
_Static_assert(offsetof(ScePadSample, angular_velocity) == 0x28, "ScePadData.angularVelocity ABI");
_Static_assert(offsetof(ScePadSample, connected) == 0x4c, "ScePadData.connected ABI");

extern int32_t sceUserServiceInitialize(const void *params);
extern int32_t sceUserServiceGetInitialUser(int32_t *user_id);
extern int32_t scePadInit(void);
extern int32_t scePadOpen(int32_t user_id, int32_t type, int32_t index, const void *param);
extern int32_t scePadClose(int32_t handle);
extern int32_t scePadReadState(int32_t handle, void *data);
extern int32_t scePadSetVibration(int32_t handle, const void *param);
extern int32_t scePadSetMotionSensorState(int32_t handle, bool enable);

static int32_t pad_handle = -1;
#endif

bool ps5_input_init(void) {
#ifdef __PROSPERO__
    if (pad_handle >= 0) return true;
    int32_t rc = sceUserServiceInitialize(NULL);
    if (rc < 0 && (uint32_t)rc != 0x80960003u) return false;
    int32_t user_id;
    if (sceUserServiceGetInitialUser(&user_id) < 0) return false;
    rc = scePadInit();
    if (rc < 0 && (uint32_t)rc != 0x80920001u) return false;
    pad_handle = scePadOpen(user_id, 0, 0, NULL);
    return pad_handle >= 0;
#else
    return false;
#endif
}

void ps5_input_shutdown(void) {
#ifdef __PROSPERO__
    if (pad_handle >= 0) {
        scePadClose(pad_handle);
        pad_handle = -1;
    }
#endif
}

bool ps5_input_poll(Ps5PadState *out) {
    if (!out) return false;
    *out = (Ps5PadState){0};
#ifdef __PROSPERO__
    if (pad_handle < 0) return false;
    _Alignas(8) ScePadSample sample = {0};
    if (scePadReadState(pad_handle, &sample) < 0 || !sample.connected) return false;
    out->buttons = sample.buttons;
    out->lx = sample.lx;
    out->ly = sample.ly;
    out->rx = sample.rx;
    out->ry = sample.ry;
    out->l2 = sample.l2;
    out->r2 = sample.r2;
    memcpy(out->accel, sample.acceleration, sizeof out->accel);
    memcpy(out->gyro, sample.angular_velocity, sizeof out->gyro);
    return true;
#else
    return false;
#endif
}

bool ps5_input_set_motion(bool enabled) {
#ifdef __PROSPERO__
    return pad_handle >= 0 && scePadSetMotionSensorState(pad_handle, enabled) >= 0;
#else
    (void)enabled;
    return false;
#endif
}

bool ps5_input_set_rumble(uint8_t small_motor, uint8_t large_motor) {
#ifdef __PROSPERO__
    const uint8_t motors[] = {large_motor, small_motor};
    return pad_handle >= 0 && scePadSetVibration(pad_handle, motors) >= 0;
#else
    (void)small_motor;
    (void)large_motor;
    return false;
#endif
}
