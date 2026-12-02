#include "ps5_launcher.h"
#include "ps5_launcher_canvas.h"
#include "ps5_launcher_video.h"
#include "ps5_platform.h"
#include "ps5_preparer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *const resolutions[] = {
    "1280x720", "1920x1080", "2560x1440", "3840x2160"
};

/* Rewrite only these display keys; preserve the player's other settings. */
static bool save_resolution(int index) {
    const char *path = AC_PS5_BASE_DIR "/astralchain.ini";
    const char *temp = AC_PS5_BASE_DIR "/astralchain.ini.launcher-tmp";
    FILE *input = fopen(path, "r");
    FILE *output = fopen(temp, "w");
    if (!output) { if (input) fclose(input); return false; }
    char line[4096], key[128];
    bool ok = true;
    while (input && fgets(line, sizeof line, input)) {
        if (sscanf(line, " %127[^= \t]", key) == 1 &&
            (!strcmp(key, "output_res") || !strcmp(key, "render_scale"))) continue;
        if (fputs(line, output) == EOF) ok = false;
    }
    if (input) { if (ferror(input)) ok = false; fclose(input); }
    if (fprintf(output, "\n[display]\noutput_res = %s\nrender_scale = 100\n", resolutions[index]) < 0)
        ok = false;
    if (fflush(output) || fsync(fileno(output))) ok = false;
    if (fclose(output)) ok = false;
    if (ok && rename(temp, path) == 0) return true;
    unlink(temp);
    return false;
}

static int load_resolution(void) {
    FILE *file = fopen(AC_PS5_BASE_DIR "/astralchain.ini", "r");
    if (!file) return 0;
    char line[4096], value[128];
    int result = 0;
    while (fgets(line, sizeof line, file))
        if (sscanf(line, " output_res = %127s", value) == 1)
            for (int i = 0; i < 4; ++i) if (!strcmp(value, resolutions[i])) result = i;
    fclose(file);
    return result;
}

#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
/* Development builds only. A one-shot local command drives the same menu
 * actions as Cross, allowing a hardware smoke test without a virtual pad. */
static int test_command(void) {
    static unsigned frame;
    if (++frame % 30) return 0;
    const char *path = AC_PS5_BASE_DIR "/.launcher-test-command";
    FILE *file = fopen(path, "r");
    if (!file) return 0;
    char command[32] = {0};
    bool ok = fgets(command, sizeof command, file) != NULL;
    fclose(file);
    unlink(path);
    if (!ok) return 0;
    command[strcspn(command, "\r\n")] = 0;
    if (!strcmp(command, "prepare")) return 1;
    if (!strcmp(command, "play")) return 2;
    if (!strcmp(command, "exit")) return 3;
    return 0;
}
#endif

int ps5_launcher_run(void) {
    Ps5LauncherVideo *video = ps5_launcher_video_open();
    if (!video) { ps5_log("[LAUNCHER] Could not initialize the display"); return -1; }
    Ps5LauncherCanvas *canvas = ps5_launcher_canvas_open(
        ps5_launcher_video_width(video), ps5_launcher_video_height(video),
        AC_PS5_BASE_DIR "/assets/launcher-background.bgra",
        AC_PS5_BASE_DIR "/assets/launcher-font.ttf");
    if (!canvas || !ps5_input_init()) {
        ps5_log("[LAUNCHER] Could not load assets or initialize the controller");
        ps5_launcher_canvas_close(canvas);
        ps5_launcher_video_close(video);
        return -1;
    }
    Ps5LauncherView view = {.ready = ps5_preparer_is_ready(), .resolution = load_resolution()};
    uint32_t previous = UINT32_MAX;
    int result = 0;
    ps5_log("[LAUNCHER] Ready; prepared=%d, resolution=%s", view.ready, resolutions[view.resolution]);
    for (;;) {
        if (view.preparing) {
            int state = ps5_preparer_poll(&view.progress, &view.status);
            if (state >= 2) {
                view.preparing = false;
                view.ready = state == 2 && ps5_preparer_is_ready();
                view.selection = 0;
            }
        }
        Ps5PadState pad = {.ly = 128};
        bool connected = ps5_input_poll(&pad);
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
        int command = test_command();
        if (command && !view.preparing && ((command == 1 && !view.ready) || (command == 2 && view.ready) || command == 3)) {
            view.settings = false;
            view.selection = command == 3 ? (view.ready ? 2 : 1) : 0;
            pad = (Ps5PadState){.buttons = 0x4000, .ly = 128};
            previous = 0;
            connected = true;
        }
#endif
        if (connected) {
            uint32_t buttons = pad.buttons;
            if (pad.ly < 64) buttons |= 0x10;
            if (pad.ly > 192) buttons |= 0x40;
            uint32_t pressed = buttons & ~previous;
            previous = buttons;
            int count = view.settings ? 5 : view.ready ? 3 : 2;
            if (view.preparing) pressed = 0;
            if (pressed & 0x10) view.selection = (view.selection + count - 1) % count;
            if (pressed & 0x40) view.selection = (view.selection + 1) % count;
            if ((pressed & 0x2000) && view.settings) {
                view.settings = false;
                view.selection = 1;
                view.status = NULL;
            } else if (pressed & 0x4000) {
                if (view.settings) {
                    if (view.selection == 4) {
                        view.settings = false;
                        view.selection = 1;
                        view.status = NULL;
                    } else if (save_resolution(view.selection)) {
                        view.resolution = view.selection;
                        view.status = "SAVED - APPLIES WHEN YOU PRESS PLAY";
                        ps5_log("[LAUNCHER] Saved resolution %s", resolutions[view.resolution]);
                    } else view.status = "COULD NOT SAVE SETTINGS - TRY AGAIN";
                } else if (view.ready && view.selection == 0) {
                    result = 1;
                    break;
                } else if (view.ready && view.selection == 1) {
                    view.settings = true;
                    view.selection = view.resolution;
                    view.status = NULL;
                } else if (view.selection == count - 1) break;
                else {
                    if (ps5_preparer_start()) {
                        view.preparing = true;
                        view.progress = 0;
                        view.status = "CHECKING INPUT FILES";
                    }
                    else view.status = "COULD NOT START PREPARATION - TRY AGAIN";
                }
            }
        } else previous = UINT32_MAX;
        if (!ps5_launcher_video_present(video, ps5_launcher_canvas_draw(canvas, &view))) {
            ps5_log("[LAUNCHER] Presentation failed");
            result = -1;
            break;
        }
    }
    ps5_input_shutdown();
    ps5_launcher_canvas_close(canvas);
    ps5_launcher_video_close(video);
    ps5_log("[LAUNCHER] Closed; action=%d", result);
    return result;
}
