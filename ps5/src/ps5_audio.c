#include "ps5_platform.h"

#include <errno.h>

#ifdef __PROSPERO__
extern int32_t sceAudioOutInit(void);
extern int32_t sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index, uint32_t frames, uint32_t rate,
                               uint32_t format);
extern int32_t sceAudioOutOutput(int32_t handle, const void *samples);
extern int32_t sceAudioOutClose(int32_t handle);
extern int32_t sceAudioOutSetVolume(int32_t handle, int32_t mask, const int32_t *volume);
enum { AUDIO_USER_SYSTEM = 0xff, AUDIO_PORT_MAIN = 0, AUDIO_FORMAT_S16_STEREO = 1 };
static int32_t audio_handle = -1;
#endif

bool ps5_audio_init(void) {
#ifdef __PROSPERO__
    if (audio_handle >= 0) return true;
    sceAudioOutInit();
    audio_handle = sceAudioOutOpen(AUDIO_USER_SYSTEM, AUDIO_PORT_MAIN, 0,
                                   PS5_AUDIO_FRAMES, PS5_AUDIO_RATE, AUDIO_FORMAT_S16_STEREO);
    if (audio_handle < 0) {
        ps5_log("[AUDIO] sceAudioOutOpen failed: 0x%08x", (unsigned)audio_handle);
        return false;
    }
    int32_t volume[2] = {32768, 32768};
    sceAudioOutSetVolume(audio_handle, 3, volume);
    return true;
#else
    return false;
#endif
}

void ps5_audio_shutdown(void) {
#ifdef __PROSPERO__
    if (audio_handle >= 0) {
        sceAudioOutClose(audio_handle);
        audio_handle = -1;
    }
#endif
}

int ps5_audio_submit_pcm(const int16_t *samples, size_t frame_count) {
    if (!samples || frame_count != PS5_AUDIO_FRAMES) return -EINVAL;
#ifdef __PROSPERO__
    if (audio_handle < 0) return -ENODEV;
    int result = sceAudioOutOutput(audio_handle, samples);
    return result < 0 ? result : PS5_AUDIO_FRAMES;
#else
    return -ENODEV;
#endif
}
