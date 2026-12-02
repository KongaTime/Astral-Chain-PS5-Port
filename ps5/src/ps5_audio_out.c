#include "audio_out.h"
#include "audren.h"
#include "host.h"
#include "platform/platform.h"
#include "ps5_platform.h"

static const uint64_t period_ns = (uint64_t)PS5_AUDIO_FRAMES * 1000000000u / PS5_AUDIO_RATE;
static PlatMutex info_lock = PLAT_MUTEX_INIT;
static AudioOutInfo info;

static struct {
    AudioOutFill fill;
    int mix;
    bool open;
} stream;

static int16_t sample_s16(float sample) {
    if (sample != sample) return 0;
    if (sample >= 1.f) return INT16_MAX;
    if (sample <= -1.f) return INT16_MIN;
    return (int16_t)(sample * 32768.f);
}

static void audio_worker(void *arg) {
    (void)arg;
    float frames[PS5_AUDIO_FRAMES * 2];
    int16_t pcm[PS5_AUDIO_FRAMES * 2];

    for (;;) {
        uint64_t deadline = plat_now_ns() + period_ns;
        stream.fill(frames, PS5_AUDIO_FRAMES, stream.mix, 2);
        if (stream.open) {
            for (size_t i = 0; i < sizeof pcm / sizeof pcm[0]; ++i)
                pcm[i] = sample_s16(frames[i]);
            if (ps5_audio_submit_pcm(pcm, PS5_AUDIO_FRAMES) < 0) {
                ps5_audio_shutdown();
                stream.open = false;
                plat_mutex_lock(&info_lock);
                info.open = 0;
                plat_mutex_unlock(&info_lock);
                rt_log("audout: AudioOut stopped accepting samples");
            }
        }

        uint64_t now = plat_now_ns();
        if (now < deadline) plat_sleep_ns(deadline - now);
    }
}

int audio_out_start(int channels, AudioOutFill fill) {
    if (!fill) return 0;
    plat_mutex_lock(&info_lock);
    if (info.started) {
        int mix = stream.mix;
        plat_mutex_unlock(&info_lock);
        return mix;
    }

    stream.fill = fill;
    stream.mix = channels == 6 ? 6 : 2;
    stream.open = ps5_audio_init();
    info = (AudioOutInfo){
        .started = 1,
        .open = stream.open,
        .device_channels = stream.open ? 2 : 0,
        .stream_channels = 2,
        .spatial = -1,
    };
    if (stream.open) strcpy(info.name, "PS5 AudioOut");
    audio_device_set_period(PS5_AUDIO_FRAMES, PS5_AUDIO_RATE);
    if (!plat_thread_spawn(audio_worker, NULL, "audio-out", 0)) {
        ps5_audio_shutdown();
        info = (AudioOutInfo){0};
        plat_mutex_unlock(&info_lock);
        return 0;
    }
    int mix = stream.mix;
    plat_mutex_unlock(&info_lock);
    return mix;
}

void audio_out_info(AudioOutInfo *out) {
    plat_mutex_lock(&info_lock);
    *out = info;
    plat_mutex_unlock(&info_lock);
}
