#include "ps5_launcher_canvas.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "third_party/imgui/imstb_truetype.h"
#pragma clang diagnostic pop

struct Ps5LauncherCanvas {
    uint32_t width, height;
    float scale;
    uint32_t *background, *pixels;
    unsigned char atlas[1024 * 512];
    stbtt_bakedchar glyphs[95];
};

static void blend(Ps5LauncherCanvas *c, int x, int y, uint32_t rgb, unsigned alpha) {
    if ((unsigned)x >= c->width || (unsigned)y >= c->height || !alpha) return;
    uint32_t *pixel = &c->pixels[(size_t)y * c->width + (unsigned)x];
    unsigned inverse = 255 - alpha;
    unsigned r = (((rgb >> 16) & 255) * alpha + ((*pixel >> 16) & 255) * inverse) / 255;
    unsigned g = (((rgb >> 8) & 255) * alpha + ((*pixel >> 8) & 255) * inverse) / 255;
    unsigned b = ((rgb & 255) * alpha + (*pixel & 255) * inverse) / 255;
    *pixel = 0xff000000u | r << 16 | g << 8 | b;
}

static void text(Ps5LauncherCanvas *c, float x, float y, const char *value, float height,
                 uint32_t color, bool italic) {
    float factor = height / 54.f;
    x *= c->scale;
    y = (y + height) * c->scale;
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        if (*p < 32 || *p > 126) continue;
        const stbtt_bakedchar *g = &c->glyphs[*p - 32];
        int width = (int)ceilf((g->x1 - g->x0) * factor * c->scale);
        int rows = (int)ceilf((g->y1 - g->y0) * factor * c->scale);
        float origin_x = x + g->xoff * factor * c->scale;
        float origin_y = y + g->yoff * factor * c->scale;
        for (int row = 0; row < rows; ++row) {
            unsigned sy = g->y0 + (unsigned)(row / (factor * c->scale));
            if (sy >= g->y1) continue;
            int shear = italic ? (int)((rows - row) * .18f) : 0;
            for (int col = 0; col < width; ++col) {
                unsigned sx = g->x0 + (unsigned)(col / (factor * c->scale));
                if (sx >= g->x1) continue;
                unsigned a = c->atlas[sy * 1024 + sx];
                blend(c, (int)origin_x + col + shear, (int)origin_y + row, color, a);
            }
        }
        x += g->xadvance * factor * c->scale;
    }
}

static void panel(Ps5LauncherCanvas *c, int y, const char *label, bool selected) {
    int top = (int)(y * c->scale);
    int height = (int)(64 * c->scale);
    int edge = (int)(2 * c->scale);
    for (int row = -5; row < height + 5; ++row) {
        float t = (float)row / height;
        int left = (int)((70 - 25 * t) * c->scale);
        int right = (int)((405 - 25 * t) * c->scale);
        for (int x = left - 5; x <= right + 5; ++x) {
            bool inside = row >= 0 && row < height && x >= left && x <= right;
            bool border = inside && (row < edge || row >= height - edge || x < left + edge || x > right - edge);
            if (inside) {
                blend(c, x, top + row, selected ? 0x042767 : 0x111a32, selected ? 205 : 175);
                if (border) blend(c, x, top + row, selected ? 0xb4f5ff : 0xadb4c7, selected ? 255 : 140);
            } else if (selected) {
                int dy = row < 0 ? -row : row >= height ? row - height + 1 : 0;
                int dx = x < left ? left - x : x > right ? x - right : 0;
                int distance = dx > dy ? dx : dy;
                if (distance <= 5) blend(c, x, top + row, 0x138fff, (unsigned)(6 - distance) * 25);
            }
        }
    }
    if (selected) text(c, 82, y + 8, ">", 40, 0xd2f6ff, false);
    text(c, 123, y + 8, label, 40, selected ? 0xffffff : 0xc1c7d5, true);
}

static unsigned char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) || ftell(f) <= 0) { fclose(f); return NULL; }
    long bytes = ftell(f);
    if (bytes > 64 * 1024 * 1024 || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    unsigned char *data = malloc((size_t)bytes);
    if (!data || fread(data, 1, (size_t)bytes, f) != (size_t)bytes) {
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size = (size_t)bytes;
    return data;
}

Ps5LauncherCanvas *ps5_launcher_canvas_open(uint32_t width, uint32_t height,
                                          const char *background, const char *font) {
    if (!width || !height || width > 7680 || height > 4320) return NULL;
    Ps5LauncherCanvas *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->width = width;
    c->height = height;
    c->scale = width / 1672.f;
    size_t bytes;
    unsigned char *image = read_file(background, &bytes);
    uint32_t header[3] = {0};
    if (image && bytes >= sizeof header) memcpy(header, image, sizeof header);
    if (!image || header[0] != 0x47424341u || !header[1] || !header[2] ||
        (uint64_t)header[1] * header[2] * 4 + sizeof header != bytes) {
        free(image);
        ps5_launcher_canvas_close(c);
        return NULL;
    }
    c->background = malloc((size_t)width * height * 4);
    c->pixels = malloc((size_t)width * height * 4);
    if (!c->background || !c->pixels) {
        free(image);
        ps5_launcher_canvas_close(c);
        return NULL;
    }
    const uint32_t *source = (const uint32_t *)(image + sizeof header);
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
            c->background[(size_t)y * width + x] =
                source[(size_t)((uint64_t)y * header[2] / height) * header[1] +
                       (uint32_t)((uint64_t)x * header[1] / width)];
    free(image);
    unsigned char *ttf = read_file(font, &bytes);
    if (!ttf || stbtt_BakeFontBitmap(ttf, 0, 54, c->atlas, 1024, 512, 32, 95, c->glyphs) <= 0) {
        free(ttf);
        ps5_launcher_canvas_close(c);
        return NULL;
    }
    free(ttf);
    return c;
}

const uint32_t *ps5_launcher_canvas_draw(Ps5LauncherCanvas *c, const Ps5LauncherView *view) {
    memcpy(c->pixels, c->background, (size_t)c->width * c->height * 4);
    if (view->settings) {
        text(c, 65, 368, "RESOLUTION", 26, 0xd2f6ff, true);
        static const char *const choices[] = {"720p", "1080p", "1440p", "4K", "BACK"};
        for (int i = 0; i < 5; ++i) {
            panel(c, 414 + i * 82, choices[i], view->selection == i);
            if (i == view->resolution) text(c, 310, 435 + i * 82, "SET", 16, 0x7feaff, false);
        }
    } else {
        panel(c, 414, view->ready ? "PLAY" : "PREPARE GAME", view->selection == 0);
        if (view->ready) {
            panel(c, 496, "SETTINGS", view->selection == 1);
            panel(c, 578, "EXIT", view->selection == 2);
        } else {
            panel(c, 496, "EXIT", view->selection == 1);
            text(c, 65, 752, "PUT game.xci, update.nsp AND prod.keys IN:", 19, 0xc7e9ff, false);
            text(c, 65, 781, "/data/homebrew/PPSA99430/input/", 19, 0xc7e9ff, false);
        }
    }
    if (view->preparing) {
        int x0 = (int)(65 * c->scale), y0 = (int)(600 * c->scale);
        int width = (int)(330 * c->scale), height = (int)(4 * c->scale);
        float progress = fmaxf(0, fminf(view->progress, 1));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                blend(c, x0 + x, y0 + y, x < width * progress ? 0x7feaff : 0x18304c, 255);
    }
    if (view->status && *view->status) text(c, 65, view->settings ? 870 : 680, view->status, 19, 0xc7e9ff, false);
    return c->pixels;
}

void ps5_launcher_canvas_close(Ps5LauncherCanvas *c) {
    if (!c) return;
    free(c->background);
    free(c->pixels);
    free(c);
}
