#ifndef AC_PS5_PLATFORM_H
#define AC_PS5_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef AC_PS5_TITLE_ID
#define AC_PS5_TITLE_ID "PPSA99430"
#endif

#ifndef AC_PS5_BASE_DIR
#define AC_PS5_BASE_DIR "/data/homebrew/PPSA99430"
#endif

#define AC_PS5_DATA_DIR      AC_PS5_BASE_DIR "/data"
#define AC_PS5_EXEFS_DIR     AC_PS5_DATA_DIR "/exefs"
#define AC_PS5_ROMFS_DIR     AC_PS5_DATA_DIR "/romfs"
#define AC_PS5_SHADER_DIR    AC_PS5_DATA_DIR "/shaders"
#define AC_PS5_PROFILE_DIR   AC_PS5_BASE_DIR "/profile"
#define AC_PS5_LOG_PATH      AC_PS5_BASE_DIR "/astralchain_ps5.log"

/* --- Logging & System Setup --- */
void ps5_log_init(void);
void ps5_log(const char *fmt, ...);
void ps5_fp_ieee(void);
bool ps5_path_exists(const char *path);
int  ps5_mkdir_public(const char *path);
void ps5_chmod_public(const char *path);

/* --- Direct Memory & Write-Watch (ps5_memory.c) --- */
typedef struct {
    void     *base;
    size_t    size;
    int64_t   phys_offset;
    bool      is_direct;
} Ps5MemRegion;

bool ps5_alloc_direct_memory(size_t size, size_t alignment, bool executable, Ps5MemRegion *out);
void ps5_free_direct_memory(Ps5MemRegion *region);

bool ps5_writewatch_init(void *guest_base, size_t guest_size);
void ps5_writewatch_shutdown(void);
void ps5_writewatch_protect_range(uintptr_t guest_offset, size_t len);
bool ps5_writewatch_consume_dirty_page(size_t page_index);
void ps5_writewatch_flush_all_dirty(void (*cb)(uintptr_t offset, size_t len, void *ctx), void *ctx);

/* --- DualSense Input (ps5_input.c) --- */
typedef struct {
    uint32_t buttons;               /* raw ScePad button mask */
    uint8_t lx, ly, rx, ry, l2, r2;  /* sticks center at 128, triggers at 0 */
    float gyro[3];                   /* rad/s */
    float accel[3];                  /* g */
} Ps5PadState;

bool ps5_input_init(void);
void ps5_input_shutdown(void);
bool ps5_input_poll(Ps5PadState *out_state);
bool ps5_input_set_motion(bool enabled);
bool ps5_input_set_rumble(uint8_t small_motor, uint8_t large_motor);

/* --- Audio Output (ps5_audio.c) --- */
enum { PS5_AUDIO_RATE = 48000, PS5_AUDIO_FRAMES = 256 };
bool ps5_audio_init(void);
void ps5_audio_shutdown(void);
int  ps5_audio_submit_pcm(const int16_t *samples, size_t frame_count);

/* --- Upstream runtime entry point --- */
extern int ac_runtime_main(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif /* AC_PS5_PLATFORM_H */
