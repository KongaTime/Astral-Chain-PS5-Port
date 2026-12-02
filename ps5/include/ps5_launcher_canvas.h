#ifndef AC_PS5_LAUNCHER_CANVAS_H
#define AC_PS5_LAUNCHER_CANVAS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct Ps5LauncherCanvas Ps5LauncherCanvas;
typedef struct {
    bool ready;
    bool preparing;
    bool settings;
    int selection;
    int resolution;
    float progress;
    const char *status;
} Ps5LauncherView;

Ps5LauncherCanvas *ps5_launcher_canvas_open(uint32_t width, uint32_t height,
                                          const char *background, const char *font);
const uint32_t *ps5_launcher_canvas_draw(Ps5LauncherCanvas *canvas, const Ps5LauncherView *view);
void ps5_launcher_canvas_close(Ps5LauncherCanvas *canvas);

#endif
