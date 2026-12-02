#ifndef AC_PS5_LAUNCHER_VIDEO_H
#define AC_PS5_LAUNCHER_VIDEO_H

#include <stdbool.h>
#include <stdint.h>

typedef struct Ps5LauncherVideo Ps5LauncherVideo;

Ps5LauncherVideo *ps5_launcher_video_open(void);
uint32_t ps5_launcher_video_width(const Ps5LauncherVideo *video);
uint32_t ps5_launcher_video_height(const Ps5LauncherVideo *video);
bool ps5_launcher_video_present(Ps5LauncherVideo *video, const uint32_t *bgra);
void ps5_launcher_video_close(Ps5LauncherVideo *video);

#endif
