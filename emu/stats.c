/*
 * stats.c - M4 telemetry sidebar renderer (pure C11, no SDL2_ttf).
 *
 * Draws a dark-themed 320x540 panel using the shared 8x16 bitmap font.
 * Pixel format: 0xAABBGGRR (matches SDL_PIXELFORMAT_ABGR8888 byte order).
 */
#include "stats.h"

#include <stdio.h>
#include <string.h>

#include "font8x16.h"

/* ---- 0xAABBGGRR color helpers ---- */
#define RGBA(r, g, b) ((0xFFu << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))

static const uint32_t COL_BG      = RGBA(16, 18, 24);
static const uint32_t COL_ACCENT  = RGBA(70, 190, 220);
static const uint32_t COL_TITLE   = RGBA(120, 220, 240);
static const uint32_t COL_LABEL   = RGBA(150, 160, 175);
static const uint32_t COL_VALUE   = RGBA(230, 235, 240);
static const uint32_t COL_HINT    = RGBA(110, 120, 135);
static const uint32_t COL_RULE    = RGBA(60, 65, 80);

#define STRIDE (SIDEBAR_WIDTH * 4)

static void fill_rect(uint8_t *buf, int x, int y, int w, int h, uint32_t color) {
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > SIDEBAR_WIDTH) {
        w = SIDEBAR_WIDTH - x;
    }
    if (y + h > SIDEBAR_HEIGHT) {
        h = SIDEBAR_HEIGHT - y;
    }
    if (w <= 0 || h <= 0) {
        return;
    }
    for (int row = 0; row < h; row++) {
        uint8_t *line = buf + (size_t)(y + row) * STRIDE + (size_t)x * 4;
        for (int col = 0; col < w; col++) {
            uint32_t c = color;
            line[col * 4 + 0] = (uint8_t)(c & 0xFFu);
            line[col * 4 + 1] = (uint8_t)((c >> 8) & 0xFFu);
            line[col * 4 + 2] = (uint8_t)((c >> 16) & 0xFFu);
            line[col * 4 + 3] = (uint8_t)((c >> 24) & 0xFFu);
        }
    }
}

static void draw_char(uint8_t *buf, int x, int y, char c, uint32_t color) {
    const uint8_t *glyph = font8x16_glyph((uint8_t)c);
    for (int row = 0; row < FONT8X16_HEIGHT; row++) {
        int py = y + row;
        if (py < 0 || py >= SIDEBAR_HEIGHT) {
            continue;
        }
        uint8_t bits = glyph[row];
        if (bits == 0) {
            continue;
        }
        uint8_t *line = buf + (size_t)py * STRIDE;
        for (int col = 0; col < FONT8X16_WIDTH; col++) {
            int px = x + col;
            if (px < 0 || px >= SIDEBAR_WIDTH) {
                continue;
            }
            if ((bits & (0x80u >> col)) != 0u) {
                uint8_t *p = line + (size_t)px * 4;
                p[0] = (uint8_t)(color & 0xFFu);
                p[1] = (uint8_t)((color >> 8) & 0xFFu);
                p[2] = (uint8_t)((color >> 16) & 0xFFu);
                p[3] = (uint8_t)((color >> 24) & 0xFFu);
            }
        }
    }
}

static void draw_str(uint8_t *buf, int x, int y, const char *s, uint32_t color) {
    for (int i = 0; s[i] != '\0'; i++) {
        draw_char(buf, x + i * FONT8X16_WIDTH, y, s[i], color);
    }
}

void emu_stats_render_sidebar(uint8_t *rgba_buf, const EmuStatsSnapshot *snap) {
    if (rgba_buf == NULL) {
        return;
    }
    EmuStatsSnapshot zero;
    if (snap == NULL) {
        memset(&zero, 0, sizeof(zero));
        snap = &zero;
    }

    /* Background */
    for (int y = 0; y < SIDEBAR_HEIGHT; y++) {
        uint8_t *line = rgba_buf + (size_t)y * STRIDE;
        for (int x = 0; x < SIDEBAR_WIDTH; x++) {
            uint8_t *p = line + (size_t)x * 4;
            p[0] = (uint8_t)(COL_BG & 0xFFu);
            p[1] = (uint8_t)((COL_BG >> 8) & 0xFFu);
            p[2] = (uint8_t)((COL_BG >> 16) & 0xFFu);
            p[3] = 0xFFu;
        }
    }

    /* Left accent bar */
    fill_rect(rgba_buf, 0, 0, 3, SIDEBAR_HEIGHT, COL_ACCENT);

    /* Title */
    draw_str(rgba_buf, 20, 18, "MyComputer", COL_TITLE);
    draw_str(rgba_buf, 20, 38, "Telemetry", COL_LABEL);
    fill_rect(rgba_buf, 16, 62, SIDEBAR_WIDTH - 28, 1, COL_RULE);

    char line[96];
    const int label_x = 20;
    const int value_x = 148;
    int y = 80;
    const int step = 36;

    snprintf(line, sizeof(line), "0x%08llx", (unsigned long long)snap->pc);
    draw_str(rgba_buf, label_x, y, "PC", COL_LABEL);
    draw_str(rgba_buf, value_x, y, line, COL_VALUE);
    y += step;

    draw_str(rgba_buf, label_x, y, "Privilege", COL_LABEL);
    draw_str(rgba_buf, value_x, y, (snap->priv == 0u) ? "U" : "M", COL_VALUE);
    y += step;

    snprintf(line, sizeof(line), "%.2f", snap->mips);
    draw_str(rgba_buf, label_x, y, "MIPS", COL_LABEL);
    draw_str(rgba_buf, value_x, y, line, COL_VALUE);
    y += step;

    snprintf(line, sizeof(line), "%llu", (unsigned long long)snap->instret);
    draw_str(rgba_buf, label_x, y, "Instret", COL_LABEL);
    draw_str(rgba_buf, value_x, y, line, COL_VALUE);
    y += step;

    snprintf(line, sizeof(line), "%llu", (unsigned long long)snap->mcycle);
    draw_str(rgba_buf, label_x, y, "Est. Cycles", COL_LABEL);
    draw_str(rgba_buf, value_x, y, line, COL_VALUE);
    y += step;

    snprintf(line, sizeof(line), "%llu", (unsigned long long)snap->syscalls);
    draw_str(rgba_buf, label_x, y, "Syscalls", COL_LABEL);
    draw_str(rgba_buf, value_x, y, line, COL_VALUE);
    y += step;

    snprintf(line, sizeof(line), "%llu", (unsigned long long)snap->timer_irqs);
    draw_str(rgba_buf, label_x, y, "Timer IRQs", COL_LABEL);
    draw_str(rgba_buf, value_x, y, line, COL_VALUE);
    y += step;

    snprintf(line, sizeof(line), "%llu", (unsigned long long)snap->presents);
    draw_str(rgba_buf, label_x, y, "Frames", COL_LABEL);
    draw_str(rgba_buf, value_x, y, line, COL_VALUE);
    y += step;

    snprintf(line, sizeof(line), "%llu us", (unsigned long long)snap->elapsed_us);
    draw_str(rgba_buf, label_x, y, "Uptime", COL_LABEL);
    draw_str(rgba_buf, value_x, y, line, COL_VALUE);

    /* Footer hint */
    fill_rect(rgba_buf, 16, SIDEBAR_HEIGHT - 62, SIDEBAR_WIDTH - 28, 1, COL_RULE);
    draw_str(rgba_buf, 20, SIDEBAR_HEIGHT - 48, "[F1] Hide Sidebar", COL_HINT);
}
