/*
 * kernel.c - MyComputer M3 Micro-OS boot self-test and interactive menu.
 *
 * Strictly freestanding C11, zero dynamic heap, zero 64-bit div/mod.
 * Renders a 960x540 ASCII graphical menu using guest/common/gfx.h and launches
 * independent U-mode .elf apps from RomFS via the unified trampoline.
 */
#include "kernel.h"

#include "gfx.h"
#include "libc.h"

#define MAX_MENU_APPS               9u
/* Idle ticks before refreshing live timer display (avoids spinning FB_CTRL). */
#define MENU_TICK_REDRAW_INTERVAL   10u

static uint32_t g_app_indices[MAX_MENU_APPS];
static uint32_t g_app_count = 0u;

static int has_elf_suffix(const char *name) {
    size_t len = strlen(name);
    return len >= 4u && strcmp(name + len - 4u, ".elf") == 0;
}

static void copy_name(char *dst, size_t dst_size, const char *src) {
    size_t i = 0u;
    if (dst_size == 0u) {
        return;
    }
    while (i + 1u < dst_size && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void discover_apps(void) {
    g_app_count = 0u;
    uint32_t total = romfs_count();
    for (uint32_t i = 0u; i < total && g_app_count < MAX_MENU_APPS; i++) {
        const romfs_entry_t *e = romfs_entry(i);
        if (e != NULL && has_elf_suffix(e->name)) {
            g_app_indices[g_app_count++] = i;
        }
    }
}

static void run_user_app(uint32_t romfs_idx) {
    const romfs_entry_t *e = romfs_entry(romfs_idx);
    if (e == NULL) {
        return;
    }

    uint32_t addr = 0u;
    uint32_t size = 0u;
    if (!romfs_find(e->name, &addr, &size)) {
        printf("[kernel] App '%s' not found in RomFS\n", e->name);
        return;
    }

    memset(&g_last_app_result, 0, sizeof(g_last_app_result));
    copy_name(g_last_app_result.app_name, sizeof(g_last_app_result.app_name), e->name);

    uint32_t entry = 0u;
    int rc = elf32_load_user((const uint8_t *)(uintptr_t)addr, size, &entry);
    if (rc != SYS_OK) {
        printf("[kernel] Failed to load '%s' (err=%d)\n", e->name, rc);
        g_last_app_result.valid = 1;
        g_last_app_result.load_failed = 1;
        g_last_app_result.exit_code = rc;
        return;
    }

    printf("[kernel] Launching '%s' (entry=0x%08x, size=%u B)...\n",
           e->name, (unsigned)entry, (unsigned)size);

    int status = enter_user_app(entry);

    if (g_last_app_result.faulted) {
        printf("[kernel] Recovered from U-mode fault in '%s'; back in OS menu (ticks=%u)\n",
               e->name, (unsigned)g_timer_ticks);
    } else {
        printf("[kernel] App '%s' exited cleanly (code=%d, ticks=%u)\n",
               e->name, status, (unsigned)g_timer_ticks);
    }
}

static void draw_menu(uint32_t selected) {
    const uint32_t bg        = GFX_RGB(15, 22, 36);
    const uint32_t hdr_bg    = GFX_RGB(24, 40, 68);
    const uint32_t panel_bg  = GFX_RGB(22, 31, 49);
    const uint32_t border    = GFX_RGB(72, 108, 160);
    const uint32_t sel_bg    = GFX_RGB(38, 86, 148);
    const uint32_t sel_edge  = GFX_RGB(110, 195, 255);
    const uint32_t accent    = GFX_RGB(100, 210, 255);
    const uint32_t muted     = GFX_RGB(155, 175, 200);
    const uint32_t ok_col    = GFX_RGB(95, 230, 145);
    const uint32_t warn_col  = GFX_RGB(255, 205, 85);
    const uint32_t err_col   = GFX_RGB(255, 100, 100);

    char line[96];

    gfx_clear(bg);

    /* Header banner */
    gfx_fill_rect(0, 0, GFX_W, 70, hdr_bg);
    gfx_draw_hline(0, 70, GFX_W, border);
    gfx_draw_text(24, 12, "MYCOMPUTER MICRO-OS  [M3]", GFX_WHITE, 2);
    gfx_draw_text(24, 46,
                  "RV32IM+Zicsr | M/U Bus Isolation | CLINT Timer | Zero-Heap Kernel",
                  accent, 1);

    /* Left panel: RomFS applications */
    gfx_fill_rect(24, 88, 520, 368, panel_bg);
    gfx_draw_rect(24, 88, 520, 368, border);
    gfx_draw_text(40, 100, "APPLICATIONS (RomFS *.elf)", accent, 1);
    gfx_draw_hline(40, 122, 488, border);

    if (g_app_count == 0u) {
        gfx_draw_text(40, 144, "No .elf applications mounted in RomFS.", warn_col, 1);
        gfx_draw_text(40, 168, "Launch emulator with -r <app.elf>.", muted, 1);
    } else {
        uint32_t visible = g_app_count < 9u ? g_app_count : 9u;
        for (uint32_t i = 0u; i < visible; i++) {
            const romfs_entry_t *e = romfs_entry(g_app_indices[i]);
            int row_y = 136 + (int)i * 30;
            if (i == selected) {
                gfx_fill_rect(36, row_y - 4, 496, 24, sel_bg);
                gfx_draw_rect(36, row_y - 4, 496, 24, sel_edge);
            }
            snprintf(line, sizeof(line), "%c [%u] %-24s %7u B",
                     (i == selected) ? '>' : ' ',
                     (unsigned)(i + 1u),
                     e->name,
                     (unsigned)e->size);
            gfx_draw_text(44, row_y, line, (i == selected) ? GFX_WHITE : muted, 1);
        }
    }

    gfx_draw_hline(40, 412, 488, border);
    gfx_draw_text(44, 424, "[Q / ESC] Shutdown (clean HALT exit code 0)", warn_col, 1);

    /* Right top panel: System status */
    gfx_fill_rect(564, 88, 372, 184, panel_bg);
    gfx_draw_rect(564, 88, 372, 184, border);
    gfx_draw_text(580, 100, "SYSTEM & ISOLATION STATUS", accent, 1);
    gfx_draw_hline(580, 122, 340, border);

    gfx_draw_text(580, 134, "Kernel RAM : 0x80000000 (4MB M-only)", ok_col, 1);
    gfx_draw_text(580, 156, "User RAM   : 0x80400000 (12MB M/U)", GFX_WHITE, 1);
    gfx_draw_text(580, 178, "RomFS      : 0x81000000 (RO M/U)", GFX_WHITE, 1);
    snprintf(line, sizeof(line), "RomFS Files: %u (%u KB)",
             (unsigned)romfs_count(), (unsigned)(romfs_valid_size() >> 10));
    gfx_draw_text(580, 200, line, muted, 1);
    snprintf(line, sizeof(line), "CLINT Ticks: %u", (unsigned)g_timer_ticks);
    gfx_draw_text(580, 222, line, accent, 1);
    snprintf(line, sizeof(line), "MISA       : 0x%08x", (unsigned)csr_read_misa());
    gfx_draw_text(580, 244, line, muted, 1);

    /* Right bottom panel: Last app result / fault diagnostic */
    gfx_fill_rect(564, 288, 372, 168, panel_bg);
    gfx_draw_rect(564, 288, 372, 168, border);
    gfx_draw_text(580, 300, "LAST APP RESULT", accent, 1);
    gfx_draw_hline(580, 322, 340, border);

    if (!g_last_app_result.valid) {
        gfx_draw_text(580, 342, "Status: Ready (no app run yet)", muted, 1);
        gfx_draw_text(580, 368, "Select an app on the left to launch.", muted, 1);
    } else if (g_last_app_result.load_failed) {
        snprintf(line, sizeof(line), "App   : %s", g_last_app_result.app_name);
        gfx_draw_text(580, 336, line, GFX_WHITE, 1);
        snprintf(line, sizeof(line), "Status: ELF LOAD FAILED (%d)",
                 g_last_app_result.exit_code);
        gfx_draw_text(580, 360, line, err_col, 1);
    } else if (g_last_app_result.faulted) {
        snprintf(line, sizeof(line), "App   : %s", g_last_app_result.app_name);
        gfx_draw_text(580, 334, line, GFX_WHITE, 1);
        gfx_draw_text(580, 356, "Status: U-MODE FAULT CAUGHT!", err_col, 1);
        snprintf(line, sizeof(line), "Cause : %s (%u)",
                 trap_cause_name(g_last_app_result.mcause),
                 (unsigned)g_last_app_result.mcause);
        gfx_draw_text(580, 378, line, warn_col, 1);
        snprintf(line, sizeof(line), "mepc  : 0x%08x", (unsigned)g_last_app_result.mepc);
        gfx_draw_text(580, 400, line, muted, 1);
        snprintf(line, sizeof(line), "mtval : 0x%08x", (unsigned)g_last_app_result.mtval);
        gfx_draw_text(580, 422, line, muted, 1);
    } else {
        snprintf(line, sizeof(line), "App   : %s", g_last_app_result.app_name);
        gfx_draw_text(580, 340, line, GFX_WHITE, 1);
        snprintf(line, sizeof(line), "Status: Exited (code=%d)",
                 g_last_app_result.exit_code);
        gfx_draw_text(580, 366, line,
                      (g_last_app_result.exit_code == 0) ? ok_col : warn_col, 1);
        gfx_draw_text(580, 392, "Kernel stack & isolation intact.", muted, 1);
    }

    /* Footer controls bar */
    gfx_fill_rect(24, 474, GFX_W - 48, 44, panel_bg);
    gfx_draw_rect(24, 474, GFX_W - 48, 44, border);
    gfx_draw_text(40, 488,
                  "Controls: [UP/DOWN] Select  [ENTER] Run  [1-9] Quick Launch  [Q/ESC] Shutdown",
                  GFX_WHITE, 1);
}

static void boot_selftest(void) {
    uint32_t fb_info = gfx_fb_info();
    uint32_t fb_w = fb_info & 0xFFFFu;
    uint32_t fb_h = (fb_info >> 16) & 0xFFFFu;

    printf("==================================================\n");
    printf("MyComputer Micro-OS (M3) - RV32IM+Zicsr M/U Kernel\n");
    printf("==================================================\n");
    printf("[boot] mhartid=%u misa=0x%08x\n",
           (unsigned)csr_read_mhartid(), (unsigned)csr_read_misa());
    printf("[boot] Kernel RAM : 0x%08x..0x%08x (%u MB, M-mode only)\n",
           (unsigned)KERNEL_RAM_BASE, (unsigned)(KERNEL_RAM_END - 1u),
           (unsigned)(KERNEL_RAM_SIZE >> 20));
    printf("[boot] User RAM   : 0x%08x..0x%08x (%u MB, M/U R/W/X)\n",
           (unsigned)USER_RAM_BASE, (unsigned)(USER_RAM_END - 1u),
           (unsigned)(USER_RAM_SIZE >> 20));
    printf("[boot] Framebuffer: 0x%08x (%ux%u RGBA, M/U R/W)\n",
           (unsigned)FB_BASE, (unsigned)fb_w, (unsigned)fb_h);
    printf("[boot] Trap vector: mtvec=0x%08x (direct, mscratch dual-stack)\n",
           (unsigned)csr_read_mtvec());
    printf("[boot] CLINT timer: armed (interval=%u, ticks=%u)\n",
           (unsigned)CLINT_TICK_INTERVAL, (unsigned)g_timer_ticks);

    if (romfs_is_valid()) {
        printf("[boot] RomFS      : valid, %u file(s), total=%u B\n",
               (unsigned)romfs_count(), (unsigned)romfs_valid_size());
        for (uint32_t i = 0u; i < romfs_count(); i++) {
            const romfs_entry_t *e = romfs_entry(i);
            printf("[boot]   [%u] %s (offset=0x%08x, size=%u B)\n",
                   (unsigned)i, e->name, (unsigned)e->offset, (unsigned)e->size);
        }
    } else {
        printf("[boot] RomFS      : absent or invalid (0 files)\n");
    }

    printf("[boot] Runnable .elf apps: %u\n", (unsigned)g_app_count);
    printf("[boot] Entering OS menu...\n");
}

static void menu_loop(void) {
    uint32_t selected = 0u;
    int need_redraw = 1;
    uint32_t drawn_ticks = g_timer_ticks;

    for (;;) {
        if (need_redraw) {
            draw_menu(selected);
            drawn_ticks = g_timer_ticks;
            gfx_fb_flush();
            need_redraw = 0;
        }

        uint32_t ev = gfx_read_key();
        if (ev != 0u) {
            if ((ev & KEY_DOWN_MASK) == 0u) {
                continue; /* ignore key-UP events */
            }
            uint32_t code = ev & KEY_CODE_MASK;
            if (code == KEY_UP) {
                if (g_app_count > 0u && selected > 0u) {
                    selected--;
                    need_redraw = 1;
                }
            } else if (code == KEY_DOWN) {
                if (g_app_count > 0u && selected + 1u < g_app_count) {
                    selected++;
                    need_redraw = 1;
                }
            } else if (code == KEY_ENTER) {
                if (g_app_count > 0u) {
                    run_user_app(g_app_indices[selected]);
                    need_redraw = 1;
                }
            } else if (code >= '1' && code <= '9') {
                uint32_t idx = code - (uint32_t)'1';
                if (idx < g_app_count) {
                    selected = idx;
                    run_user_app(g_app_indices[idx]);
                    need_redraw = 1;
                }
            } else if (code == 'q' || code == 'Q' || code == KEY_ESC) {
                printf("[kernel] Shutdown requested (timer_ticks=%u). Halting cleanly.\n",
                       (unsigned)g_timer_ticks);
                *(volatile uint32_t *)(uintptr_t)MMIO_HALT = 0u;
                for (;;) {
                }
            }
        } else if ((uint32_t)(g_timer_ticks - drawn_ticks) >= MENU_TICK_REDRAW_INTERVAL) {
            need_redraw = 1;
        }
    }
}

int main(void) {
    trap_init();
    clint_init();
    (void)romfs_init();
    discover_apps();
    boot_selftest();
    menu_loop();
    return 0;
}
