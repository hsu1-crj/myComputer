/*
 * m2_demo.c - M2 bare-metal interactive display & keyboard demo.
 *
 * Three 960x540 scenes (switch with arrows / PgUp / PgDn / space / '1'..'3'):
 *   0: colour bars + title + full ASCII font table + key legend
 *   1: RGB gradients + nested rectangles + checkerboard + info box
 *   2: live keyboard & timer diagnostics
 * ESC or 'q' prints an exit message and halts with code 0.
 *
 * Scenes 0 and 1 contain no time-dependent pixels (deterministic for headless
 * frame comparison). Only scene 2 shows the elapsed time. 32-bit math only.
 */
#include <stdint.h>

#include "gfx.h"
#include "libc.h"
#include "mmio.h"

#define NUM_SCENES 3

static const char *key_name(uint32_t code, char *buf) {
    switch (code) {
    case KEY_BACKSPACE: return "BACKSPACE";
    case KEY_TAB:       return "TAB";
    case KEY_ENTER:     return "ENTER";
    case KEY_ESC:       return "ESC";
    case KEY_SPACE:     return "SPACE";
    case KEY_UP:        return "UP";
    case KEY_DOWN:      return "DOWN";
    case KEY_LEFT:      return "LEFT";
    case KEY_RIGHT:     return "RIGHT";
    case KEY_PAGEUP:    return "PAGEUP";
    case KEY_PAGEDOWN:  return "PAGEDOWN";
    case KEY_HOME:      return "HOME";
    case KEY_END:       return "END";
    case KEY_NONE:      return "(none)";
    default:
        break;
    }
    if (code > 0x20u && code <= 0x7Eu) {
        buf[0] = (char)code;
        buf[1] = '\0';
        return buf;
    }
    return "UNKNOWN";
}

/* ---------------------------------------------------------------- scene 0 */
static void scene0(void) {
    static const uint32_t bars[8] = {
        GFX_WHITE, GFX_YELLOW, GFX_CYAN, GFX_GREEN,
        GFX_MAGENTA, GFX_RED, GFX_BLUE, GFX_RGB(0, 0, 0)};
    gfx_clear(GFX_RGB(16, 16, 32));
    for (int i = 0; i < 8; i++) {
        gfx_fill_rect(i * 120, 0, 120, 70, bars[i]);
    }
    gfx_draw_hline(0, 70, GFX_W, GFX_WHITE);

    /* Bold title: drawn twice with 1px offset (shadow + body). */
    gfx_draw_text(42, 87, "MyComputer M2", GFX_RGB(0, 0, 160), 4);
    gfx_draw_text(40, 85, "MyComputer M2", GFX_RGB(255, 220, 64), 4);
    gfx_draw_text(41, 85, "MyComputer M2", GFX_RGB(255, 220, 64), 4);
    gfx_draw_text(560, 100, "RV32IM bare-metal\nframebuffer 960x540", GFX_RGB(160, 200, 255), 1);

    /* Full ASCII table 0x20..0x7E, 16 glyphs per row, scale 2. */
    gfx_draw_rect(30, 160, 558, 224, GFX_RGB(96, 96, 140));
    for (int r = 0; r < 6; r++) {
        char lab[3] = {(char)('2' + r), 'x', '\0'};
        gfx_draw_text(40, 168 + r * 36 + 8, lab, GFX_RGB(120, 160, 120), 1);
        for (int c = 0; c < 16; c++) {
            int ch = 0x20 + r * 16 + c;
            if (ch > 0x7E) {
                break;
            }
            gfx_draw_char(66 + c * 32, 168 + r * 36, (char)ch, GFX_WHITE, 2);
        }
    }

    /* Key legend. */
    gfx_draw_rect(610, 160, 320, 224, GFX_RGB(96, 96, 140));
    gfx_draw_text(626, 170, "KEY LEGEND", GFX_RGB(255, 220, 64), 2);
    gfx_draw_text(626, 214,
                  "Right/Down/PgDn/Space: next\n"
                  "Left/Up/PgUp         : prev\n"
                  "1 2 3                : scene\n"
                  "Esc or q             : quit",
                  GFX_WHITE, 1);
    gfx_draw_text(626, 290, "Scene 2 shows the last\nkey code and elapsed\ntime.",
                  GFX_RGB(160, 200, 255), 1);

    /* 32-step grey ramp. */
    for (int i = 0; i < 32; i++) {
        uint32_t v = (uint32_t)(i * 255) / 31u;
        gfx_fill_rect(i * 30, 400, 30, 48, GFX_RGB(v, v, v));
    }
    /* Pure R, G, B ramps. */
    for (int i = 0; i < GFX_W; i++) {
        uint32_t v = ((uint32_t)i * 273u) >> 10;
        gfx_fill_rect(i, 454, 1, 12, GFX_RGB(v, 0, 0));
        gfx_fill_rect(i, 466, 1, 12, GFX_RGB(0, v, 0));
        gfx_fill_rect(i, 478, 1, 12, GFX_RGB(0, 0, v));
    }
    gfx_draw_text(8, 512, "Scene 0/2  -  Test pattern", GFX_RGB(200, 200, 200), 1);
}

/* ---------------------------------------------------------------- scene 1 */
static void scene1(void) {
    gfx_clear(GFX_RGB(24, 24, 24));
    /* Smooth 2-D gradient: R grows with x, G with y, B inverse of x. */
    for (int y = 0; y < 120; y++) {
        uint32_t g = (uint32_t)y * 2u;
        for (int x = 0; x < GFX_W; x++) {
            uint32_t r = ((uint32_t)x * 273u) >> 10;
            gfx_fb()[(uint32_t)y * GFX_W + (uint32_t)x] = GFX_RGB(r, g, 255u - r);
        }
    }
    gfx_draw_text(16, 52, "Scene 1/2  -  Gradient, shapes, checkerboard", GFX_WHITE, 2);

    /* Nested rectangles (12 rings, 12 px each). */
    static const uint32_t ring[6] = {
        GFX_RGB(230, 60, 60), GFX_RGB(240, 160, 40), GFX_RGB(240, 230, 60),
        GFX_RGB(60, 200, 90), GFX_RGB(60, 140, 240), GFX_RGB(150, 80, 220)};
    for (int i = 0; i < 12; i++) {
        gfx_fill_rect(40 + i * 12, 150 + i * 12, 300 - i * 24, 300 - i * 24, ring[i % 6]);
    }
    gfx_draw_rect(40, 150, 300, 300, GFX_WHITE);

    /* 8x8 checkerboard, 36 px cells. */
    for (int r = 0; r < 8; r++) {
        for (int c = 0; c < 8; c++) {
            uint32_t col = ((r + c) & 1) ? GFX_RGB(20, 20, 20) : GFX_RGB(235, 235, 235);
            gfx_fill_rect(380 + c * 36, 150 + r * 36, 36, 36, col);
        }
    }
    gfx_draw_rect(379, 149, 290, 290, GFX_YELLOW);

    /* Info box. */
    gfx_fill_rect(700, 150, 230, 290, GFX_RGB(0, 40, 80));
    gfx_draw_rect(700, 150, 230, 290, GFX_CYAN);
    gfx_draw_text(716, 162, "DISPLAY INFO", GFX_RGB(255, 220, 64), 2);
    gfx_draw_text(716, 210,
                  "Resolution:\n  960 x 540\n\nFormat:\n  RGBA8888 (R,G,B,A)\n\n"
                  "Framebuffer:\n  0x20000000\n\nFont: 8x16 ASCII\n\nCPU: RV32IM",
                  GFX_WHITE, 1);

    /* Bottom colour wheel-ish stripe: red->yellow->green->cyan->blue->magenta. */
    for (int x = 0; x < GFX_W; x++) {
        uint32_t seg = (uint32_t)x / 160u;
        uint32_t t = (((uint32_t)x - seg * 160u) * 255u) / 159u;
        uint32_t r = 0, g = 0, b = 0;
        switch (seg) {
        case 0:  r = 255; g = t; b = 0; break;
        case 1:  r = 255 - t; g = 255; b = 0; break;
        case 2:  r = 0; g = 255; b = t; break;
        case 3:  r = 0; g = 255 - t; b = 255; break;
        case 4:  r = t; g = 0; b = 255; break;
        default: r = 255; g = 0; b = 255 - t; break;
        }
        gfx_fill_rect(x, 460, 1, 40, GFX_RGB(r, g, b));
    }
    gfx_draw_text(8, 512, "Press 1/2/3 or arrows to switch scenes", GFX_RGB(200, 200, 200), 1);
}

/* ---------------------------------------------------------------- scene 2 */
static void scene2(uint32_t last_key, int last_down, uint32_t presses, uint32_t elapsed_ms) {
    char nbuf[4], line[80];
    gfx_clear(GFX_RGB(12, 24, 12));
    gfx_draw_text(40, 28, "KEYBOARD & TIMER", GFX_RGB(120, 255, 120), 4);
    gfx_draw_rect(30, 20, 900, 84, GFX_RGB(60, 140, 60));
    for (int i = 0; i < 30; i++) {
        uint32_t g = 50u + (uint32_t)(i * 7);
        gfx_fill_rect(30 + i * 30, 112, 30, 8, GFX_RGB(16u, g, 32u + (uint32_t)(i * 3)));
    }

    const char *nm = key_name(last_key, nbuf);
    gfx_draw_rect(30, 130, 620, 300, GFX_RGB(60, 140, 60));
    snprintf(line, sizeof line, "Last keycode : 0x%04x", (unsigned)last_key);
    gfx_draw_text(50, 150, line, GFX_WHITE, 2);
    snprintf(line, sizeof line, "Key name     : %s", nm);
    gfx_draw_text(50, 190, line, GFX_WHITE, 2);
    snprintf(line, sizeof line, "Last event   : %s", last_key ? (last_down ? "DOWN" : "UP") : "-");
    gfx_draw_text(50, 230, line, GFX_WHITE, 2);
    snprintf(line, sizeof line, "Key presses  : %u", (unsigned)presses);
    gfx_draw_text(50, 270, line, GFX_YELLOW, 2);
    snprintf(line, sizeof line, "Scene index  : 2 (0..%d)", NUM_SCENES - 1);
    gfx_draw_text(50, 310, line, GFX_WHITE, 2);
    snprintf(line, sizeof line, "Elapsed time : %u ms", (unsigned)elapsed_ms);
    gfx_draw_text(50, 350, line, GFX_CYAN, 2);
    gfx_draw_text(50, 396, "Elapsed = host time since boot (32-bit us).", GFX_RGB(140, 180, 140), 1);

    /* Big key cap. */
    gfx_fill_rect(690, 130, 240, 300, GFX_RGB(30, 50, 30));
    gfx_draw_rect(690, 130, 240, 300, GFX_RGB(120, 255, 120));
    if (last_key > 0x20u && last_key <= 0x7Eu) {
        gfx_draw_char(690 + 88, 130 + 86, (char)last_key, GFX_WHITE, 8);
    } else if (last_key != 0u) {
        int len = (int)strlen(nm);
        gfx_draw_text(690 + 120 - len * 12, 130 + 126, nm, GFX_WHITE, 3);
    } else {
        gfx_draw_text(690 + 36, 130 + 136, "press a key", GFX_RGB(140, 180, 140), 2);
    }
    gfx_draw_text(8, 512, "Scene 2/2  -  1/2/3 or arrows: switch, Esc/q: quit", GFX_RGB(200, 200, 200), 1);
}

int main(void) {
    printf("MyComputer M2 demo: display + keyboard\n");
    uint32_t info = gfx_fb_info();
    if (info != (((uint32_t)FB_HEIGHT << 16) | (uint32_t)FB_WIDTH)) {
        printf("FAIL: FB_INFO=0x%08x, expected 0x%08x\n", (unsigned)info,
               (unsigned)(((uint32_t)FB_HEIGHT << 16) | (uint32_t)FB_WIDTH));
        return 1;
    }
    printf("FB_INFO ok: %ux%u\n", (unsigned)(info & 0xFFFFu), (unsigned)(info >> 16));

    uint64_t t0 = gfx_host_time_us();
    uint32_t scene = 0, presses = 0, last_key = 0;
    int last_down = 0;

    scene0();
    gfx_fb_flush();
    printf("Scene 0 drawn. Keys: arrows/PgUp/PgDn/space, 1-3, Esc/q to quit\n");

    for (;;) {
        uint32_t ev = gfx_read_key();
        if (ev == 0u) {
            continue;
        }
        uint32_t code = ev & KEY_CODE_MASK;
        int down = (ev & KEY_DOWN_MASK) != 0u;
        if (!down) {
            continue; /* key-up events never redraw (keeps present count == key count) */
        }
        last_key = code;
        last_down = down;
        presses++;

        uint32_t next = scene;
        if (code == KEY_ESC || code == 'q') {
            printf("Exit key pressed after %u key presses. Bye.\n", (unsigned)presses);
            *(volatile uint32_t *)(uintptr_t)MMIO_HALT = 0u;
            for (;;) {
            }
        } else if (code == KEY_RIGHT || code == KEY_DOWN || code == KEY_PAGEDOWN || code == KEY_SPACE) {
            next = (scene + 1u) % NUM_SCENES;
        } else if (code == KEY_LEFT || code == KEY_UP || code == KEY_PAGEUP) {
            next = (scene + NUM_SCENES - 1u) % NUM_SCENES;
        } else if (code >= '1' && code <= '3') {
            next = code - '1';
        } else if (scene != 2u) {
            continue; /* other keys only matter on the diagnostics scene */
        }

        scene = next;
        if (scene == 0u) {
            scene0();
        } else if (scene == 1u) {
            scene1();
        } else {
            scene2(last_key, last_down, presses, (uint32_t)(gfx_host_time_us() - t0) / 1000u);
        }
        gfx_fb_flush();
        printf("Scene %u (key 0x%04x)\n", (unsigned)scene, (unsigned)code);
    }
}
