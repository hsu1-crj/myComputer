/*
 * dev_sdl.h - Host display, keyboard FIFO, mouse state, monotonic timer, and
 *             headless capture backend interface for MyComputer (M2/M3, pure C11).
 */
#ifndef EMU_DEV_SDL_H
#define EMU_DEV_SDL_H

#include <stdbool.h>
#include <stdint.h>

#include "stats.h"

#define KBD_FIFO_CAP 64u

typedef struct DevSdl DevSdl;

typedef struct {
    bool        headless;
    const char *dump_fb_path;
    const char *dump_fb_seq_prefix;
    const char *inject_keys;
} DevSdlConfig;

DevSdl  *dev_sdl_create(const DevSdlConfig *cfg);
void     dev_sdl_destroy(DevSdl *dev);

uint64_t dev_sdl_time_us(DevSdl *dev);

bool     dev_sdl_kbd_push(DevSdl *dev, uint32_t event);
uint32_t dev_sdl_kbd_pop(DevSdl *dev);

uint32_t dev_sdl_mouse_xy(const DevSdl *dev);
uint32_t dev_sdl_mouse_btn(const DevSdl *dev);

/* Poll host window/input events. Returns true once SDL_QUIT is requested. */
bool     dev_sdl_poll_events(DevSdl *dev);

/* Present RGBA framebuffer (FB_WIDTH x FB_HEIGHT x 4 bytes) and run hooks. */
void     dev_sdl_present(DevSdl *dev, const uint8_t *fb_rgba);

/* Lazily initialize SDL2 video window/renderer/texture when not headless. */
void     dev_sdl_ensure_video(DevSdl *dev);

/* Dump FB_WIDTH x FB_HEIGHT RGBA framebuffer to a binary PPM (P6) file. */
bool     dev_sdl_dump_ppm(const uint8_t *fb_rgba, const char *path);

uint64_t dev_sdl_present_count(const DevSdl *dev);

/* Push a fresh telemetry snapshot for the M4 sidebar (safe when headless). */
void     dev_sdl_set_stats(DevSdl *dev, const EmuStatsSnapshot *snap);

/* True when the M4 stats sidebar is currently shown in the SDL2 window. */
bool     dev_sdl_sidebar_open(const DevSdl *dev);

#endif /* EMU_DEV_SDL_H */
