/*
 * guest/apps/slides/main.c - M4 QOI Slide Deck Player (slides.elf).
 *
 * Zero-copy RomFS read of slides.pack, direct QOI decode into FB_BASE,
 * 20px bottom status bar, and 1:1 sys_fb_flush() per slide render.
 */
#include <stddef.h>
#include <stdint.h>

#include "gfx.h"
#include "libc.h"
#include "mmio.h"
#include "qoi.h"
#include "slides_pack.h"
#include "syscall.h"

#define STATUS_BAR_Y      520
#define STATUS_BAR_H      20
#define COLOR_BAR_BG      GFX_RGB(18, 22, 32)
#define COLOR_BAR_LINE    GFX_RGB(56, 68, 92)
#define COLOR_BAR_TEXT    GFX_RGB(224, 232, 244)
#define COLOR_ERR_BG      GFX_RGB(32, 16, 20)
#define COLOR_ERR_TEXT    GFX_RGB(255, 160, 160)

static void draw_status_bar(uint32_t idx, uint32_t count, uint32_t inst_k) {
    char line[128];
    snprintf(line, sizeof(line),
             "Slide %u/%u | Decode: %uK insts | [LEFT/RIGHT] Nav [HOME/END] [ESC] Menu",
             idx + 1u, count, inst_k);

    gfx_fill_rect(0, STATUS_BAR_Y, FB_WIDTH, STATUS_BAR_H, COLOR_BAR_BG);
    gfx_draw_hline(0, STATUS_BAR_Y, FB_WIDTH, COLOR_BAR_LINE);
    gfx_draw_text(12, STATUS_BAR_Y + 2, line, COLOR_BAR_TEXT, 1);
}

static void render_slide(uint32_t pack_addr,
                         uint32_t pack_size,
                         uint32_t slide_count,
                         uint32_t idx) {
    const slides_pack_entry_t *entries =
        (const slides_pack_entry_t *)(uintptr_t)(pack_addr + sizeof(slides_pack_header_t));
    uint32_t off = entries[idx].offset;
    uint32_t sz  = entries[idx].size;

    if (off > pack_size || sz > pack_size - off) {
        gfx_clear(COLOR_ERR_BG);
        gfx_draw_text(32, 32, "[slides] Error: slide entry out of bounds", COLOR_ERR_TEXT, 1);
        draw_status_bar(idx, slide_count, 0u);
        sys_fb_flush();
        printf("[slides] slide %u/%u error: out of bounds (off=%u sz=%u)\n",
               idx + 1u, slide_count, off, sz);
        return;
    }

    const uint8_t *qoi_data = (const uint8_t *)(uintptr_t)(pack_addr + off);
    uint32_t *fb = (uint32_t *)(uintptr_t)FB_BASE;

    perf_counters_t perf_before;
    perf_counters_t perf_after;
    uint64_t t_before = 0u;
    uint64_t t_after  = 0u;

    sys_get_perf(&perf_before);
    sys_get_time(&t_before);

    int rc = qoi_decode_rgba(qoi_data, sz, fb, FB_WIDTH, FB_HEIGHT);

    sys_get_perf(&perf_after);
    sys_get_time(&t_after);

    uint32_t d_inst = (uint32_t)(perf_after.instret - perf_before.instret);
    uint32_t d_time = (uint32_t)(t_after - t_before);
    uint32_t inst_k = d_inst / 1000u;

    if (rc != 0) {
        gfx_clear(COLOR_ERR_BG);
        char err[96];
        snprintf(err, sizeof(err), "[slides] QOI decode failed (rc=%d) on slide %u/%u",
                 rc, idx + 1u, slide_count);
        gfx_draw_text(32, 32, err, COLOR_ERR_TEXT, 1);
        printf("%s\n", err);
    }

    draw_status_bar(idx, slide_count, inst_k);
    sys_fb_flush();

    printf("[slides] slide %u/%u decoded: instret=%u time_us=%u\n",
           idx + 1u, slide_count, d_inst, d_time);
}

int main(void) {
    uint32_t pack_addr = 0u;
    uint32_t pack_size = 0u;

    int32_t rc = sys_res_find("slides.pack", &pack_addr, &pack_size);
    if (rc != SYS_OK || (pack_addr & 3u) != 0u ||
        pack_size < sizeof(slides_pack_header_t)) {
        printf("[slides] error: slides.pack not found or invalid (rc=%d size=%u)\n",
               (int)rc, pack_size);
        gfx_clear(COLOR_ERR_BG);
        gfx_draw_text(32, 32, "[slides] Error: slides.pack not found in RomFS",
                      COLOR_ERR_TEXT, 1);
        sys_fb_flush();
        sys_exit(1);
    }

    const slides_pack_header_t *hdr =
        (const slides_pack_header_t *)(uintptr_t)pack_addr;
    uint32_t max_entries = (pack_size - (uint32_t)sizeof(slides_pack_header_t)) >> 3;

    if (hdr->magic != SLIDES_PACK_MAGIC ||
        hdr->version != SLIDES_PACK_VERSION ||
        hdr->width != FB_WIDTH ||
        hdr->height != FB_HEIGHT ||
        hdr->slide_count < 1u ||
        hdr->slide_count > max_entries) {
        printf("[slides] error: invalid slides.pack header\n");
        gfx_clear(COLOR_ERR_BG);
        gfx_draw_text(32, 32, "[slides] Error: invalid slides.pack header",
                      COLOR_ERR_TEXT, 1);
        sys_fb_flush();
        sys_exit(1);
    }

    uint32_t slide_count = hdr->slide_count;
    uint32_t idx = 0u;

    render_slide(pack_addr, pack_size, slide_count, idx);

    for (;;) {
        uint32_t ev = sys_read_key();
        if (ev == 0u || (ev & KEY_DOWN_MASK) == 0u) {
            continue;
        }

        uint32_t code = ev & KEY_CODE_MASK;
        uint32_t next_idx = idx;

        if (code == KEY_ESC || code == (uint32_t)'q' || code == (uint32_t)'Q') {
            sys_exit(0);
        } else if (code == KEY_RIGHT || code == KEY_PAGEDOWN || code == KEY_SPACE) {
            if (idx + 1u < slide_count) {
                next_idx = idx + 1u;
            }
        } else if (code == KEY_LEFT || code == KEY_PAGEUP) {
            if (idx > 0u) {
                next_idx = idx - 1u;
            }
        } else if (code == KEY_HOME) {
            next_idx = 0u;
        } else if (code == KEY_END) {
            next_idx = slide_count - 1u;
        }

        if (next_idx != idx) {
            idx = next_idx;
            render_slide(pack_addr, pack_size, slide_count, idx);
        }
    }
}
