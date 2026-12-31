/*
 * dev_sdl.c - SDL2 display / keyboard / mouse / host-timer / headless backend
 *             (pure C11).
 *
 * - Video is initialised lazily (first dev_sdl_ensure_video() or a non-headless
 *   dev_sdl_present()), so CLI-only runs never open a window.
 * - Build with -DMYCOMPUTER_NO_SDL (make EMU_NO_SDL=1) for a window-less build:
 *   timer, keyboard FIFO, mouse getters, scripted key injection and PPM dumping
 *   still work cleanly.
 * - Mouse events outside [0, FB_WIDTH) x [0, FB_HEIGHT) are filtered out per
 *   docs/memory_map.md section 3.
 * - No POSIX-only APIs; binary files use "wb".
 */
#include "dev_sdl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mmio.h"

#ifdef MYCOMPUTER_NO_SDL
#include <time.h>
#else
#include <SDL2/SDL.h>
#endif

#define KBD_DOWN_BIT 0x80000000u

struct DevSdl {
    bool headless;
    char *dump_fb_path;
    char *dump_fb_seq_prefix;
    uint32_t dump_seq;
    uint64_t present_count;

    /* keyboard FIFO (ring buffer) */
    uint32_t fifo[KBD_FIFO_CAP];
    uint32_t fifo_head;
    uint32_t fifo_count;

    /* Per-keycode logical down state. Host auto-repeat reaches us as extra
     * KEYDOWNs (repeat-flagged on some backends, UNMARKED on others, e.g.
     * Wayland) for a key that is still held. Swallow any DOWN for a key that
     * is logically down already: one physical press = one guest key event.
     * Keycodes in use: printable ASCII (0x20..0x7E) and KEY_* (max 0x107). */
    uint8_t logical_down[0x108];

    /* mouse state (filtered to main display 0..FB_WIDTH-1, 0..FB_HEIGHT-1) */
    uint32_t mouse_xy;
    uint32_t mouse_btn;

    /* scripted key injection */
    uint16_t *inject;
    size_t inject_len;
    size_t inject_pos;

    /* timing */
#ifdef MYCOMPUTER_NO_SDL
    struct timespec t0;
#else
    uint64_t perf_t0;
    uint64_t perf_freq;
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    bool video_ready;
    bool video_failed;
    bool quit_latched; /* SDL_QUIT seen inside present(); reported by next poll */

    /* M4 stats sidebar */
    bool sidebar_open;
    bool stats_valid;
    EmuStatsSnapshot stats;
    uint8_t sidebar_rgba[SIDEBAR_BUF_SIZE];
    SDL_Texture *sidebar_tex;
    uint8_t last_fb[FB_WIDTH * FB_HEIGHT * 4];
    bool last_fb_valid;
    uint64_t last_sidebar_us;
#endif
};

#ifndef MYCOMPUTER_NO_SDL
static void sidebar_tick(DevSdl *dev, bool force);
#endif

/* ------------------------------------------------------------------ */
/* helpers                                                              */
/* ------------------------------------------------------------------ */

static char *copy_string(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p != NULL) {
        memcpy(p, s, n);
    }
    return p;
}

static unsigned char ascii_tolower(unsigned char c) {
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c - 'A' + 'a');
    }
    return c;
}

static bool token_eq_ci(const char *name, const char *b, size_t len) {
    size_t i = 0;
    while (i < len && name[i] != '\0') {
        if ((unsigned char)name[i] != ascii_tolower((unsigned char)b[i])) {
            return false;
        }
        i++;
    }
    return i == len && name[i] == '\0';
}

/* Parse one inject token [b, e) into a keycode; returns 0 if unknown. */
static uint16_t parse_key_token(const char *b, const char *e) {
    static const struct {
        const char *name;
        uint16_t code;
    } names[] = {
        {"left", KEY_LEFT},     {"right", KEY_RIGHT},     {"up", KEY_UP},
        {"down", KEY_DOWN},     {"enter", KEY_ENTER},     {"esc", KEY_ESC},
        {"space", KEY_SPACE},   {"tab", KEY_TAB},         {"backspace", KEY_BACKSPACE},
        {"pgup", KEY_PAGEUP},   {"pgdn", KEY_PAGEDOWN},   {"home", KEY_HOME},
        {"end", KEY_END},       {"pageup", KEY_PAGEUP},   {"pagedown", KEY_PAGEDOWN},
        {"return", KEY_ENTER},  {"escape", KEY_ESC},
    };
    size_t len = (size_t)(e - b);
    if (len == 1 && (unsigned char)b[0] >= 0x20 && (unsigned char)b[0] <= 0x7E) {
        return (uint16_t)(unsigned char)b[0];
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (token_eq_ci(names[i].name, b, len)) {
            return names[i].code;
        }
    }
    return 0;
}

static void parse_inject_keys(DevSdl *dev, const char *spec) {
    if (spec == NULL || spec[0] == '\0') {
        return;
    }
    size_t cap = strlen(spec) + 1; /* upper bound on token count */
    dev->inject = (uint16_t *)malloc(cap * sizeof(uint16_t));
    if (dev->inject == NULL) {
        return;
    }
    const char *p = spec;
    while (*p != '\0') {
        const char *q = p;
        while (*q != '\0' && *q != ',') {
            q++;
        }
        if (q > p) {
            uint16_t code = parse_key_token(p, q);
            if (code != 0) {
                dev->inject[dev->inject_len++] = code;
            } else {
                fprintf(stderr, "dev_sdl: ignoring unknown inject key '%.*s'\n", (int)(q - p), p);
            }
        }
        p = (*q == ',') ? q + 1 : q;
    }
}

/* ------------------------------------------------------------------ */
/* public API: lifecycle, timer, keyboard FIFO, mouse                   */
/* ------------------------------------------------------------------ */

DevSdl *dev_sdl_create(const DevSdlConfig *cfg) {
    DevSdl *dev = (DevSdl *)calloc(1, sizeof(*dev));
    if (dev == NULL) {
        return NULL;
    }
    if (cfg != NULL) {
        dev->headless = cfg->headless;
        dev->dump_fb_path = copy_string(cfg->dump_fb_path);
        dev->dump_fb_seq_prefix = copy_string(cfg->dump_fb_seq_prefix);
        parse_inject_keys(dev, cfg->inject_keys);
    }
#ifdef MYCOMPUTER_NO_SDL
    if (timespec_get(&dev->t0, TIME_UTC) == 0) {
        dev->t0.tv_sec = 0;
        dev->t0.tv_nsec = 0;
    }
#else
    /* Timer only: SDL_GetPerformanceCounter needs no SDL_Init. */
    dev->perf_freq = SDL_GetPerformanceFrequency();
    if (dev->perf_freq == 0) {
        dev->perf_freq = 1000000000ull;
    }
    dev->perf_t0 = SDL_GetPerformanceCounter();
#endif
    return dev;
}

void dev_sdl_destroy(DevSdl *dev) {
    if (dev == NULL) {
        return;
    }
#ifndef MYCOMPUTER_NO_SDL
    if (dev->texture != NULL) {
        SDL_DestroyTexture(dev->texture);
    }
    if (dev->sidebar_tex != NULL) {
        SDL_DestroyTexture(dev->sidebar_tex);
        dev->sidebar_tex = NULL;
    }
    if (dev->renderer != NULL) {
        SDL_DestroyRenderer(dev->renderer);
    }
    if (dev->window != NULL) {
        SDL_DestroyWindow(dev->window);
    }
    if (dev->video_ready) {
        SDL_Quit();
    }
#endif
    free(dev->dump_fb_path);
    free(dev->dump_fb_seq_prefix);
    free(dev->inject);
    free(dev);
}

uint64_t dev_sdl_time_us(DevSdl *dev) {
    if (dev == NULL) {
        return 0;
    }
#ifdef MYCOMPUTER_NO_SDL
    struct timespec now;
    if (timespec_get(&now, TIME_UTC) == 0) {
        return 0;
    }
    int64_t dsec = (int64_t)now.tv_sec - (int64_t)dev->t0.tv_sec;
    int64_t dns = (int64_t)now.tv_nsec - (int64_t)dev->t0.tv_nsec;
    int64_t us = dsec * 1000000 + dns / 1000;
    return us < 0 ? 0 : (uint64_t)us;
#else
    uint64_t ticks = SDL_GetPerformanceCounter() - dev->perf_t0;
    uint64_t freq = dev->perf_freq;
    /* Split to avoid overflowing ticks * 1000000. */
    return (ticks / freq) * 1000000ull + ((ticks % freq) * 1000000ull) / freq;
#endif
}

bool dev_sdl_kbd_push(DevSdl *dev, uint32_t event) {
    if (dev == NULL || dev->fifo_count >= KBD_FIFO_CAP) {
        return false;
    }
    /* Host auto-repeat reaches the SDL event loop as extra KEYDOWNs (flagged
     * via ev.key.repeat on some backends, UNMARKED on others, e.g. Wayland)
     * while the key is still logically down. Swallow any DOWN for a key that
     * is already down, whatever flag it carries: one physical press = one
     * guest key event. Keycodes in use: printable ASCII (0x20..0x7E) and
     * KEY_* (max 0x107). */
    uint32_t code = event & KEY_CODE_MASK;
    if (code < sizeof(dev->logical_down)) {
        if (event & KBD_DOWN_BIT) {
            if (dev->logical_down[code]) {
                return true; /* repeat: consumed silently */
            }
            dev->logical_down[code] = 1u;
        } else {
            dev->logical_down[code] = 0u;
        }
    }
    uint32_t tail = (dev->fifo_head + dev->fifo_count) % KBD_FIFO_CAP;
    dev->fifo[tail] = event;
    dev->fifo_count++;
    return true;
}

uint32_t dev_sdl_kbd_pop(DevSdl *dev) {
    if (dev == NULL || dev->fifo_count == 0) {
        return 0;
    }
    uint32_t ev = dev->fifo[dev->fifo_head];
    dev->fifo_head = (dev->fifo_head + 1) % KBD_FIFO_CAP;
    dev->fifo_count--;
    return ev;
}

uint32_t dev_sdl_mouse_xy(const DevSdl *dev) {
    return dev == NULL ? 0u : dev->mouse_xy;
}

uint32_t dev_sdl_mouse_btn(const DevSdl *dev) {
    return dev == NULL ? 0u : dev->mouse_btn;
}

uint64_t dev_sdl_present_count(const DevSdl *dev) {
    return dev == NULL ? 0 : dev->present_count;
}

void dev_sdl_set_stats(DevSdl *dev, const EmuStatsSnapshot *snap) {
#ifdef MYCOMPUTER_NO_SDL
    (void)dev;
    (void)snap;
#else
    if (dev == NULL || snap == NULL) {
        return;
    }
    dev->stats = *snap;
    dev->stats_valid = true;
    sidebar_tick(dev, false);
#endif
}

bool dev_sdl_sidebar_open(const DevSdl *dev) {
#ifdef MYCOMPUTER_NO_SDL
    (void)dev;
    return false;
#else
    return dev != NULL && dev->sidebar_open;
#endif
}

/* ------------------------------------------------------------------ */
/* PPM dump                                                             */
/* ------------------------------------------------------------------ */

bool dev_sdl_dump_ppm(const uint8_t *fb_rgba, const char *path) {
    if (fb_rgba == NULL || path == NULL) {
        return false;
    }
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return false;
    }
    bool ok = fprintf(f, "P6\n%d %d\n255\n", FB_WIDTH, FB_HEIGHT) > 0;
    uint8_t row[FB_WIDTH * 3];
    for (int y = 0; ok && y < FB_HEIGHT; y++) {
        const uint8_t *src = fb_rgba + (size_t)y * FB_WIDTH * 4;
        for (int x = 0; x < FB_WIDTH; x++) {
            row[x * 3 + 0] = src[x * 4 + 0];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 2];
        }
        ok = fwrite(row, 1, sizeof(row), f) == sizeof(row);
    }
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

/* ------------------------------------------------------------------ */
/* SDL video / events                                                   */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* M4 sidebar helpers (real SDL2 build only)                            */
/* ------------------------------------------------------------------ */

#ifndef MYCOMPUTER_NO_SDL

static void refresh_sidebar(DevSdl *dev) {
    if (dev->stats_valid) {
        emu_stats_render_sidebar(dev->sidebar_rgba, &dev->stats);
    }
}

static void composite_present(DevSdl *dev) {
    if (!dev->video_ready || !dev->last_fb_valid) {
        return;
    }
    SDL_Rect main_rect = {0, 0, FB_WIDTH, FB_HEIGHT};
    SDL_UpdateTexture(dev->texture, NULL, dev->last_fb, FB_WIDTH * 4);
    SDL_RenderClear(dev->renderer);
    SDL_RenderCopy(dev->renderer, dev->texture, NULL, &main_rect);
    if (dev->sidebar_open && dev->stats_valid && dev->sidebar_tex != NULL) {
        SDL_Rect side_rect = {FB_WIDTH, 0, SIDEBAR_WIDTH, SIDEBAR_HEIGHT};
        SDL_UpdateTexture(dev->sidebar_tex, NULL, dev->sidebar_rgba,
                          SIDEBAR_WIDTH * 4);
        SDL_RenderCopy(dev->renderer, dev->sidebar_tex, NULL, &side_rect);
    }
    SDL_RenderPresent(dev->renderer);
}

/* Throttled sidebar refresh; force=true bypasses the 50ms interval. */
static void sidebar_tick(DevSdl *dev, bool force) {
    if (!dev->video_ready || !dev->sidebar_open || !dev->stats_valid) {
        return;
    }
    uint64_t now_us = dev_sdl_time_us(dev);
    if (!force && dev->last_sidebar_us != 0u &&
        now_us - dev->last_sidebar_us < 50000u) {
        return;
    }
    dev->last_sidebar_us = now_us;
    refresh_sidebar(dev);
    composite_present(dev);
}

#endif /* !MYCOMPUTER_NO_SDL */
#ifdef MYCOMPUTER_NO_SDL

void dev_sdl_ensure_video(DevSdl *dev) { (void)dev; }

bool dev_sdl_poll_events(DevSdl *dev) {
    (void)dev;
    return false;
}

static void render_frame(DevSdl *dev, const uint8_t *fb_rgba) {
    (void)dev;
    (void)fb_rgba;
}

#else /* real SDL2 */

void dev_sdl_ensure_video(DevSdl *dev) {
    if (dev == NULL || dev->headless || dev->video_ready || dev->video_failed) {
        return;
    }
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "dev_sdl: SDL_Init(VIDEO) failed: %s\n", SDL_GetError());
        dev->video_failed = true;
        return;
    }
    dev->window = SDL_CreateWindow("MyComputer", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                   FB_WIDTH, FB_HEIGHT, SDL_WINDOW_SHOWN);
    if (dev->window != NULL) {
        dev->renderer = SDL_CreateRenderer(dev->window, -1, SDL_RENDERER_ACCELERATED);
        if (dev->renderer == NULL) {
            dev->renderer = SDL_CreateRenderer(dev->window, -1, SDL_RENDERER_SOFTWARE);
        }
    }
    if (dev->renderer != NULL) {
        dev->texture = SDL_CreateTexture(dev->renderer, SDL_PIXELFORMAT_ABGR8888,
                                         SDL_TEXTUREACCESS_STREAMING, FB_WIDTH, FB_HEIGHT);
    }
    if (dev->renderer != NULL && dev->sidebar_tex == NULL) {
        dev->sidebar_tex = SDL_CreateTexture(dev->renderer, SDL_PIXELFORMAT_ABGR8888,
                                             SDL_TEXTUREACCESS_STREAMING,
                                             SIDEBAR_WIDTH, SIDEBAR_HEIGHT);
    }
    if (dev->texture == NULL) {
        fprintf(stderr, "dev_sdl: window/renderer/texture creation failed: %s\n", SDL_GetError());
        if (dev->renderer != NULL) {
            SDL_DestroyRenderer(dev->renderer);
            dev->renderer = NULL;
        }
        if (dev->window != NULL) {
            SDL_DestroyWindow(dev->window);
            dev->window = NULL;
        }
        SDL_Quit();
        dev->video_failed = true;
        return;
    }
    dev->video_ready = true;
}

/* Map an SDL keycode (+ shift state) to a MMIO keycode; 0 = ignore. */
static uint32_t map_key(SDL_Keycode sym, Uint16 mod) {
    switch (sym) {
    case SDLK_BACKSPACE: return KEY_BACKSPACE;
    case SDLK_TAB:       return KEY_TAB;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:  return KEY_ENTER;
    case SDLK_ESCAPE:    return KEY_ESC;
    case SDLK_UP:        return KEY_UP;
    case SDLK_DOWN:      return KEY_DOWN;
    case SDLK_LEFT:      return KEY_LEFT;
    case SDLK_RIGHT:     return KEY_RIGHT;
    case SDLK_PAGEUP:    return KEY_PAGEUP;
    case SDLK_PAGEDOWN:  return KEY_PAGEDOWN;
    case SDLK_HOME:      return KEY_HOME;
    case SDLK_END:       return KEY_END;
    case SDLK_F1:        return 0; /* reserved for the M4 stats sidebar */
    default:             break;
    }
    if (sym >= 0x20 && sym <= 0x7E) {
        int c = (int)sym;
        if (mod & KMOD_SHIFT) {
            static const char shift_from[] = "`1234567890-=[]\\;',./";
            static const char shift_to[] = "~!@#$%^&*()_+{}|:\"<>?";
            if (c >= 'a' && c <= 'z') {
                c = c - 'a' + 'A';
            } else {
                const char *p = strchr(shift_from, c);
                if (p != NULL && c != 0) {
                    c = shift_to[p - shift_from];
                }
            }
        }
        return (uint32_t)c;
    }
    return 0;
}

static uint32_t map_mouse_btn(Uint8 button) {
    switch (button) {
    case SDL_BUTTON_LEFT:   return MOUSE_BTN_LEFT;
    case SDL_BUTTON_RIGHT:  return MOUSE_BTN_RIGHT;
    case SDL_BUTTON_MIDDLE: return MOUSE_BTN_MIDDLE;
    default:                return 0u;
    }
}

bool dev_sdl_poll_events(DevSdl *dev) {
    if (dev == NULL || !dev->video_ready) {
        return false;
    }
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_QUIT:
            dev->quit_latched = true;
            break;
        case SDL_KEYDOWN:
            if (ev.key.keysym.sym == SDLK_F1) {
                /* Host-only hotkey: never reaches the guest keyboard FIFO. */
                dev->sidebar_open = !dev->sidebar_open;
                if (dev->window != NULL) {
                    int w = dev->sidebar_open ? (FB_WIDTH + SIDEBAR_WIDTH) : FB_WIDTH;
                    SDL_SetWindowSize(dev->window, w, FB_HEIGHT);
                }
                sidebar_tick(dev, true);
                break;
            }
            /* fall through: ordinary key */
        case SDL_KEYUP: {
            /* Auto-repeat filtering happens in dev_sdl_kbd_push. */
            uint32_t code = map_key(ev.key.keysym.sym, ev.key.keysym.mod);
            if (code != 0) {
                uint32_t e = code & KEY_CODE_MASK;
                if (ev.type == SDL_KEYDOWN) {
                    e |= KBD_DOWN_BIT;
                }
                (void)dev_sdl_kbd_push(dev, e);
            }
            break;
        }
        case SDL_MOUSEMOTION:
            if (ev.motion.x >= 0 && ev.motion.x < FB_WIDTH &&
                ev.motion.y >= 0 && ev.motion.y < FB_HEIGHT) {
                dev->mouse_xy = ((uint32_t)ev.motion.y << 16) | (uint32_t)ev.motion.x;
            }
            break;
        case SDL_MOUSEBUTTONDOWN: {
            uint32_t mask = map_mouse_btn(ev.button.button);
            if (mask != 0u &&
                ev.button.x >= 0 && ev.button.x < FB_WIDTH &&
                ev.button.y >= 0 && ev.button.y < FB_HEIGHT) {
                dev->mouse_xy = ((uint32_t)ev.button.y << 16) | (uint32_t)ev.button.x;
                dev->mouse_btn |= mask;
            }
            break;
        }
        case SDL_MOUSEBUTTONUP: {
            uint32_t mask = map_mouse_btn(ev.button.button);
            if (mask != 0u) {
                dev->mouse_btn &= ~mask;
            }
            break;
        }
        default:
            break;
        }
    }
    sidebar_tick(dev, false);
    return dev->quit_latched;
}

static void render_frame(DevSdl *dev, const uint8_t *fb_rgba) {
    dev_sdl_ensure_video(dev);
    if (!dev->video_ready) {
        return;
    }
    memcpy(dev->last_fb, fb_rgba, FB_WIDTH * FB_HEIGHT * 4);
    dev->last_fb_valid = true;
    composite_present(dev);
}

#endif /* MYCOMPUTER_NO_SDL */

/* ------------------------------------------------------------------ */
/* present                                                              */
/* ------------------------------------------------------------------ */

void dev_sdl_present(DevSdl *dev, const uint8_t *fb_rgba) {
    if (dev == NULL || fb_rgba == NULL) {
        return;
    }
    dev->present_count++;

    if (!dev->headless) {
        render_frame(dev, fb_rgba);
        (void)dev_sdl_poll_events(dev);
    }

    if (dev->dump_fb_path != NULL) {
        if (!dev_sdl_dump_ppm(fb_rgba, dev->dump_fb_path)) {
            fprintf(stderr, "dev_sdl: failed to write %s\n", dev->dump_fb_path);
        }
    }
    if (dev->dump_fb_seq_prefix != NULL) {
        size_t n = strlen(dev->dump_fb_seq_prefix) + 32;
        char *path = (char *)malloc(n);
        if (path != NULL) {
            snprintf(path, n, "%s_%03u.ppm", dev->dump_fb_seq_prefix, (unsigned)dev->dump_seq);
            if (!dev_sdl_dump_ppm(fb_rgba, path)) {
                fprintf(stderr, "dev_sdl: failed to write %s\n", path);
            }
            free(path);
        }
        dev->dump_seq++;
    }

    if (dev->inject_pos < dev->inject_len) {
        uint32_t code = dev->inject[dev->inject_pos++];
        (void)dev_sdl_kbd_push(dev, KBD_DOWN_BIT | code);
        (void)dev_sdl_kbd_push(dev, code);
    }
}
