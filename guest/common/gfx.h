/*
 * gfx.h - M2 guest graphics / input helper library (bare-metal, freestanding).
 *
 * Framebuffer: 960x540, 32 bpp, memory bytes R,G,B,A => little-endian word
 * 0xAABBGGRR (docs/memory_map.md). All drawing is clipped to the screen.
 * Strictly 32-bit arithmetic: no 64-bit division / modulo anywhere.
 */
#ifndef GUEST_COMMON_GFX_H
#define GUEST_COMMON_GFX_H

#include <stdint.h>

#include "mmio.h"

#define GFX_W FB_WIDTH
#define GFX_H FB_HEIGHT

/* Pack R,G,B,A (0..255) into a framebuffer word (bytes in memory: R,G,B,A). */
#define GFX_RGBA(r, g, b, a)                                               \
    ((uint32_t)(((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
                ((uint32_t)(uint8_t)(g) << 8) | (uint32_t)(uint8_t)(r)))
#define GFX_RGB(r, g, b) GFX_RGBA(r, g, b, 255)

#define GFX_BLACK   GFX_RGB(0, 0, 0)
#define GFX_WHITE   GFX_RGB(255, 255, 255)
#define GFX_RED     GFX_RGB(255, 0, 0)
#define GFX_GREEN   GFX_RGB(0, 255, 0)
#define GFX_BLUE    GFX_RGB(0, 0, 255)
#define GFX_YELLOW  GFX_RGB(255, 255, 0)
#define GFX_CYAN    GFX_RGB(0, 255, 255)
#define GFX_MAGENTA GFX_RGB(255, 0, 255)

static inline volatile uint32_t *gfx_fb(void) {
    return (volatile uint32_t *)(uintptr_t)FB_BASE;
}

void gfx_clear(uint32_t color);
void gfx_put_pixel(int x, int y, uint32_t color);
void gfx_fill_rect(int x, int y, int w, int h, uint32_t color);
void gfx_draw_rect(int x, int y, int w, int h, uint32_t color); /* 1px outline */
void gfx_draw_hline(int x, int y, int len, uint32_t color);
void gfx_draw_vline(int x, int y, int len, uint32_t color);

/* font8x16 glyph at integer scale (>=1; <1 is treated as 1). Only foreground
 * pixels are drawn (transparent background). Chars outside 0x20..0x7E draw '?'. */
void gfx_draw_char(int x, int y, char c, uint32_t color, int scale);
/* Text with '\n' line breaks (returns to the starting x, advances 16*scale). */
void gfx_draw_text(int x, int y, const char *s, uint32_t color, int scale);

uint32_t gfx_fb_info(void);       /* MMIO_FB_INFO: (height << 16) | width */
void     gfx_fb_flush(void);      /* present the framebuffer (FB_CTRL = 1) */
uint32_t gfx_read_key(void);      /* MMIO_KBD_EVENT pop: 0 = empty */
uint64_t gfx_host_time_us(void);  /* host microseconds (hi1->lo->hi2 protocol) */

#endif /* GUEST_COMMON_GFX_H */
