/*
 * gfx.c - M2 guest graphics / input helper library.
 * 32-bit arithmetic only; safe for -mstrict-align (all FB accesses are words).
 */
#include "gfx.h"

#include "font8x16.h"

void gfx_clear(uint32_t color) {
    volatile uint32_t *p = gfx_fb();
    volatile uint32_t *end = p + (uint32_t)GFX_W * (uint32_t)GFX_H;
    while (p < end) {
        *p++ = color;
    }
}

void gfx_put_pixel(int x, int y, uint32_t color) {
    if ((unsigned)x >= (unsigned)GFX_W || (unsigned)y >= (unsigned)GFX_H) {
        return;
    }
    gfx_fb()[(uint32_t)y * (uint32_t)GFX_W + (uint32_t)x] = color;
}

void gfx_fill_rect(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) {
        return;
    }
    int x1 = x + w; /* exclusive */
    int y1 = y + h;
    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    if (x1 > GFX_W) {
        x1 = GFX_W;
    }
    if (y1 > GFX_H) {
        y1 = GFX_H;
    }
    if (x >= x1 || y >= y1) {
        return;
    }
    for (int j = y; j < y1; j++) {
        volatile uint32_t *row = gfx_fb() + (uint32_t)j * (uint32_t)GFX_W;
        for (int i = x; i < x1; i++) {
            row[i] = color;
        }
    }
}

void gfx_draw_hline(int x, int y, int len, uint32_t color) {
    gfx_fill_rect(x, y, len, 1, color);
}

void gfx_draw_vline(int x, int y, int len, uint32_t color) {
    gfx_fill_rect(x, y, 1, len, color);
}

void gfx_draw_rect(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) {
        return;
    }
    gfx_draw_hline(x, y, w, color);
    if (h > 1) {
        gfx_draw_hline(x, y + h - 1, w, color);
    }
    if (h > 2) {
        gfx_draw_vline(x, y + 1, h - 2, color);
        if (w > 1) {
            gfx_draw_vline(x + w - 1, y + 1, h - 2, color);
        }
    }
}

void gfx_draw_char(int x, int y, char c, uint32_t color, int scale) {
    if (scale < 1) {
        scale = 1;
    }
    uint8_t ch = (uint8_t)c;
    if (ch < FONT8X16_FIRST || ch > FONT8X16_LAST) {
        ch = (uint8_t)'?';
    }
    /* Whole glyph off-screen: nothing to do. */
    if (x >= GFX_W || y >= GFX_H || x + FONT8X16_WIDTH * scale <= 0 ||
        y + FONT8X16_HEIGHT * scale <= 0) {
        return;
    }
    const uint8_t *g = font8x16[ch - FONT8X16_FIRST];
    for (int row = 0; row < FONT8X16_HEIGHT; row++) {
        uint32_t bits = g[row];
        if (bits == 0u) {
            continue;
        }
        int py = y + row * scale;
        for (int col = 0; col < FONT8X16_WIDTH; col++) {
            if (bits & (0x80u >> col)) {
                if (scale == 1) {
                    gfx_put_pixel(x + col, py, color);
                } else {
                    gfx_fill_rect(x + col * scale, py, scale, scale, color);
                }
            }
        }
    }
}

void gfx_draw_text(int x, int y, const char *s, uint32_t color, int scale) {
    if (scale < 1) {
        scale = 1;
    }
    int cx = x;
    int cy = y;
    for (; *s != '\0'; s++) {
        if (*s == '\n') {
            cx = x;
            cy += FONT8X16_HEIGHT * scale;
            continue;
        }
        gfx_draw_char(cx, cy, *s, color, scale);
        cx += FONT8X16_WIDTH * scale;
    }
}

uint32_t gfx_fb_info(void) {
    return *(volatile uint32_t *)(uintptr_t)MMIO_FB_INFO;
}

void gfx_fb_flush(void) {
    *(volatile uint32_t *)(uintptr_t)MMIO_FB_CTRL = 1u;
}

uint32_t gfx_read_key(void) {
    return *(volatile uint32_t *)(uintptr_t)MMIO_KBD_EVENT;
}

uint64_t gfx_host_time_us(void) {
    volatile uint32_t *lo = (volatile uint32_t *)(uintptr_t)MMIO_HOST_TIME_LO;
    volatile uint32_t *hi = (volatile uint32_t *)(uintptr_t)MMIO_HOST_TIME_HI;
    uint32_t h1, l, h2;
    do {
        h1 = *hi;
        l = *lo;
        h2 = *hi;
    } while (h1 != h2);
    return ((uint64_t)h1 << 32) | l;
}
