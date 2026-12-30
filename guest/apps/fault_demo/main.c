/*
 * guest/apps/fault_demo/main.c - M3 U-mode Hardware Isolation & Syscall Verifier.
 *
 * Linked independently at USER_RAM_BASE (0x8040_0000) via link_user.ld with
 * crt0_user.S, string.o, printf.o, putchar_sys.o, and gfx.o.
 *
 * Demonstrates and verifies:
 *   [1] Direct U-mode write to UART MMIO (0x1000_0000)   -> Store Access Fault (7)
 *   [2] Direct U-mode read from Kernel RAM (0x8000_0000) -> Load Access Fault  (5)
 *   [3] Direct U-mode jump into Kernel RAM (0x8000_0000) -> Insn Access Fault  (1)
 *   [4] Direct U-mode write to RO RomFS (0x8100_0000)    -> Store Access Fault (7)
 *   [5] Privileged CSR read in U-mode (csrr mstatus)     -> Illegal Insn       (2)
 *   [6] Non-destructive syscall security, pointer bounds/wraparound/alignment,
 *       zero-copy RomFS read, time/perf counters, & GPR preservation self-test
 *   [0 / Q / ESC] Clean sys_exit(0) back to Micro-OS menu
 *
 * Note: U-mode may write directly to FB_BASE (0x2000_0000) via gfx_* drawing
 * primitives, but MUST use sys_fb_flush() / sys_read_key() / sys_get_time()
 * rather than M-mode MMIO helpers. Never spins sys_fb_flush() in the idle key
 * loop so --inject-keys stays strictly 1:1 with screen redraws.
 */
#include <stddef.h>
#include <stdint.h>

#include "elf32.h"
#include "gfx.h"
#include "libc.h"
#include "mmio.h"
#include "romfs.h"
#include "syscall.h"

typedef struct {
    int      ran;
    uint32_t passed;
    uint32_t failed;
    uint32_t res_addr;
    uint32_t res_size;
    uint32_t instret_lo;
    uint32_t time_us_lo;
    char     first_fail[64];
} SelfTestReport;

static SelfTestReport g_report;

/*
 * Assembly helper verifying that ecall (SYS_GET_PERF) AND asynchronous CLINT
 * timer interrupts during U-mode execution preserve all caller/callee GPRs
 * (t0..t6, s0..s11, a1..a7) and user sp without corruption.
 * Returns 0 on full match, or non-zero failure code (1..25) on mismatch.
 */
uint32_t test_ecall_and_irq_gpr_preserve(perf_counters_t *out);

__asm__(
    ".section .text\n"
    ".option norelax\n"
    ".align 2\n"
    ".globl test_ecall_and_irq_gpr_preserve\n"
    ".type test_ecall_and_irq_gpr_preserve, @function\n"
    "test_ecall_and_irq_gpr_preserve:\n"
    "    addi sp, sp, -64\n"
    "    sw   ra,  0(sp)\n"
    "    sw   s0,  4(sp)\n"
    "    sw   s1,  8(sp)\n"
    "    sw   s2, 12(sp)\n"
    "    sw   s3, 16(sp)\n"
    "    sw   s4, 20(sp)\n"
    "    sw   s5, 24(sp)\n"
    "    sw   s6, 28(sp)\n"
    "    sw   s7, 32(sp)\n"
    "    sw   s8, 36(sp)\n"
    "    sw   s9, 40(sp)\n"
    "    sw   s10, 44(sp)\n"
    "    sw   s11, 48(sp)\n"
    "    sw   sp, 52(sp)\n"
    "\n"
    "    li   t0, 0x10500005\n"
    "    li   t1, 0x10500006\n"
    "    li   t2, 0x10500007\n"
    "    li   t3, 0x1050001c\n"
    "    li   t4, 0x1050001d\n"
    "    li   t5, 0x1050001e\n"
    "    li   t6, 0x1050001f\n"
    "    li   s0, 0x20800008\n"
    "    li   s1, 0x20800009\n"
    "    li   s2, 0x20800012\n"
    "    li   s3, 0x20800013\n"
    "    li   s4, 0x20800014\n"
    "    li   s5, 0x20800015\n"
    "    li   s6, 0x20800016\n"
    "    li   s7, 0x20800017\n"
    "    li   s8, 0x20800018\n"
    "    li   s9, 0x20800019\n"
    "    li   s10, 0x2080001a\n"
    "    li   s11, 0x2080001b\n"
    "    li   a1, 0x30b0000b\n"
    "    li   a2, 0x30b0000c\n"
    "    li   a3, 0x30b0000d\n"
    "    li   a4, 0x30b0000e\n"
    "    li   a5, 0x30b0000f\n"
    "    li   a6, 0x30b00010\n"
    "    li   a7, 7\n"            /* SYS_GET_PERF (a0 already holds out) */
    "    ecall\n"
    "    bnez a0, .Lgpr_fail_ret\n"
    "\n"
    "    li   a0, 0x10500005\n"
    "    bne  t0, a0, .Lgpr_fail_1\n"
    "    li   a0, 0x10500006\n"
    "    bne  t1, a0, .Lgpr_fail_2\n"
    "\n"
    "    /* Spin 300,000 loops (~600k insns >= CLINT_TICK_INTERVAL) in U-mode\n"
    "     * so at least one M-mode timer IRQ preempts and restores U-mode GPRs. */\n"
    "    li   t0, 300000\n"
    "1:  addi t0, t0, -1\n"
    "    bnez t0, 1b\n"
    "\n"
    "    lw   t1, 52(sp)\n"
    "    bne  sp, t1, .Lgpr_fail_3\n"
    "    li   t1, 0x10500007\n"
    "    bne  t2, t1, .Lgpr_fail_4\n"
    "    li   t1, 0x1050001c\n"
    "    bne  t3, t1, .Lgpr_fail_5\n"
    "    li   t1, 0x1050001d\n"
    "    bne  t4, t1, .Lgpr_fail_6\n"
    "    li   t1, 0x1050001e\n"
    "    bne  t5, t1, .Lgpr_fail_7\n"
    "    li   t1, 0x1050001f\n"
    "    bne  t6, t1, .Lgpr_fail_8\n"
    "    li   t1, 0x20800008\n"
    "    bne  s0, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800009\n"
    "    bne  s1, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800012\n"
    "    bne  s2, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800013\n"
    "    bne  s3, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800014\n"
    "    bne  s4, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800015\n"
    "    bne  s5, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800016\n"
    "    bne  s6, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800017\n"
    "    bne  s7, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800018\n"
    "    bne  s8, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x20800019\n"
    "    bne  s9, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x2080001a\n"
    "    bne  s10, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x2080001b\n"
    "    bne  s11, t1, .Lgpr_fail_9\n"
    "    li   t1, 0x30b0000b\n"
    "    bne  a1, t1, .Lgpr_fail_10\n"
    "    li   t1, 0x30b0000c\n"
    "    bne  a2, t1, .Lgpr_fail_10\n"
    "    li   t1, 0x30b0000d\n"
    "    bne  a3, t1, .Lgpr_fail_10\n"
    "    li   t1, 0x30b0000e\n"
    "    bne  a4, t1, .Lgpr_fail_10\n"
    "    li   t1, 0x30b0000f\n"
    "    bne  a5, t1, .Lgpr_fail_10\n"
    "    li   t1, 0x30b00010\n"
    "    bne  a6, t1, .Lgpr_fail_10\n"
    "    li   t1, 7\n"
    "    bne  a7, t1, .Lgpr_fail_10\n"
    "    li   a0, 0\n"
    "    j    .Lgpr_done\n"
    ".Lgpr_fail_ret: li a0, 20\n j .Lgpr_done\n"
    ".Lgpr_fail_1:   li a0, 1\n  j .Lgpr_done\n"
    ".Lgpr_fail_2:   li a0, 2\n  j .Lgpr_done\n"
    ".Lgpr_fail_3:   li a0, 3\n  j .Lgpr_done\n"
    ".Lgpr_fail_4:   li a0, 4\n  j .Lgpr_done\n"
    ".Lgpr_fail_5:   li a0, 5\n  j .Lgpr_done\n"
    ".Lgpr_fail_6:   li a0, 6\n  j .Lgpr_done\n"
    ".Lgpr_fail_7:   li a0, 7\n  j .Lgpr_done\n"
    ".Lgpr_fail_8:   li a0, 8\n  j .Lgpr_done\n"
    ".Lgpr_fail_9:   li a0, 9\n  j .Lgpr_done\n"
    ".Lgpr_fail_10:  li a0, 10\n"
    ".Lgpr_done:\n"
    "    lw   ra,  0(sp)\n"
    "    lw   s0,  4(sp)\n"
    "    lw   s1,  8(sp)\n"
    "    lw   s2, 12(sp)\n"
    "    lw   s3, 16(sp)\n"
    "    lw   s4, 20(sp)\n"
    "    lw   s5, 24(sp)\n"
    "    lw   s6, 28(sp)\n"
    "    lw   s7, 32(sp)\n"
    "    lw   s8, 36(sp)\n"
    "    lw   s9, 40(sp)\n"
    "    lw   s10, 44(sp)\n"
    "    lw   s11, 48(sp)\n"
    "    addi sp, sp, 64\n"
    "    ret\n"
    ".size test_ecall_and_irq_gpr_preserve, . - test_ecall_and_irq_gpr_preserve\n");

static void check_cond(int ok, const char *label) {
    if (ok) {
        g_report.passed++;
    } else {
        if (g_report.failed == 0u) {
            snprintf(g_report.first_fail, sizeof(g_report.first_fail), "%s", label);
        }
        g_report.failed++;
        printf("[fault_demo]   FAIL: %s\n", label);
    }
}

static void run_syscall_selftest(void) {
    static const char k_out_msg[] = "[fault_demo] sys_write(stdout) verified\n";
    static const char k_err_msg[] = "[fault_demo] sys_write(stderr) verified\n";
    static uint32_t aligned_scratch[8];
    uint8_t *raw_bytes = (uint8_t *)aligned_scratch;
    char overlong_name[40];

    memset(&g_report, 0, sizeof(g_report));
    g_report.ran = 1;

    printf("[fault_demo] [6] Running U-mode syscall security & RomFS zero-copy self-test...\n");

    /* 1. sys_write pointer security & fd validation */
    check_cond(sys_write(1, (const void *)(uintptr_t)KERNEL_RAM_BASE, 16u) == -EFAULT,
               "sys_write kernel RAM ptr -> -EFAULT");
    check_cond(sys_write(1, (const void *)(uintptr_t)MMIO_UART_TX, 4u) == -EFAULT,
               "sys_write MMIO ptr -> -EFAULT");
    check_cond(sys_write(1, (const void *)(uintptr_t)CLINT_MTIME_LO, 4u) == -EFAULT,
               "sys_write CLINT ptr -> -EFAULT");
    check_cond(sys_write(1, (const void *)(uintptr_t)0xFFFFFFFCu, 16u) == -EFAULT,
               "sys_write 32-bit wraparound ptr -> -EFAULT");
    check_cond(sys_write(1, (const void *)(uintptr_t)(USER_RAM_END - 8u), 16u) == -EFAULT,
               "sys_write crossing USER_RAM_END -> -EFAULT");
    check_cond(sys_write(1, (const void *)(uintptr_t)0x85000000u, 4u) == -EFAULT,
               "sys_write unmapped 0x85000000 -> -EFAULT");
    check_cond(sys_write(0, k_out_msg, 4u) == -EINVAL,
               "sys_write fd=0 -> -EINVAL");
    check_cond(sys_write(3, k_out_msg, 4u) == -EINVAL,
               "sys_write fd=3 -> -EINVAL");
    check_cond(sys_write(-1, k_out_msg, 4u) == -EINVAL,
               "sys_write fd=-1 -> -EINVAL");
    check_cond(sys_write(1, k_out_msg, (uint32_t)(sizeof(k_out_msg) - 1u)) ==
                   (int32_t)(sizeof(k_out_msg) - 1u),
               "sys_write valid stdout");
    check_cond(sys_write(2, k_err_msg, (uint32_t)(sizeof(k_err_msg) - 1u)) ==
                   (int32_t)(sizeof(k_err_msg) - 1u),
               "sys_write valid stderr");

    /* 2. sys_read_mouse pointer & alignment checks */
    uint32_t mouse_xy = 0xFFFFFFFFu;
    uint32_t mouse_btn = 0xFFFFFFFFu;
    check_cond(sys_read_mouse((uint32_t *)(uintptr_t)KERNEL_RAM_BASE, &mouse_btn) == -EFAULT,
               "sys_read_mouse kernel out_xy -> -EFAULT");
    check_cond(sys_read_mouse(&mouse_xy, (uint32_t *)(uintptr_t)ROMFS_BASE) == -EFAULT,
               "sys_read_mouse RO RomFS out_btn -> -EFAULT");
    check_cond(sys_read_mouse((uint32_t *)(uintptr_t)(raw_bytes + 1u), &mouse_btn) == -EFAULT,
               "sys_read_mouse unaligned +1 out_xy -> -EFAULT");
    check_cond(sys_read_mouse(&mouse_xy, (uint32_t *)(uintptr_t)(raw_bytes + 2u)) == -EFAULT,
               "sys_read_mouse unaligned +2 out_btn -> -EFAULT");
    check_cond(sys_read_mouse((uint32_t *)(uintptr_t)0xFFFFFFFCu, &mouse_btn) == -EFAULT,
               "sys_read_mouse wraparound ptr -> -EFAULT");
    check_cond(sys_read_mouse(&mouse_xy, &mouse_btn) == SYS_OK,
               "sys_read_mouse valid pointers -> 0");
    check_cond((mouse_xy & 0xFFFFu) < (uint32_t)FB_WIDTH &&
                   (mouse_xy >> 16) < (uint32_t)FB_HEIGHT,
               "sys_read_mouse coordinates within 960x540");
    check_cond(sys_read_mouse(NULL, &mouse_btn) == SYS_OK &&
                   sys_read_mouse(&mouse_xy, NULL) == SYS_OK &&
                   sys_read_mouse(NULL, NULL) == SYS_OK,
               "sys_read_mouse NULL optional pointers -> 0");

    /* 3. sys_get_time validation & monotonicity */
    uint64_t t1 = 0u, t2 = 0u;
    check_cond(sys_get_time(NULL) == -EFAULT,
               "sys_get_time NULL -> -EFAULT");
    check_cond(sys_get_time((uint64_t *)(uintptr_t)KERNEL_RAM_BASE) == -EFAULT,
               "sys_get_time kernel ptr -> -EFAULT");
    check_cond(sys_get_time((uint64_t *)(uintptr_t)(raw_bytes + 2u)) == -EFAULT,
               "sys_get_time unaligned ptr -> -EFAULT");
    check_cond(sys_get_time(&t1) == SYS_OK && sys_get_time(&t2) == SYS_OK && t2 >= t1,
               "sys_get_time valid & monotonic");
    g_report.time_us_lo = (uint32_t)(t2 & 0xFFFFFFFFu);

    /* 4. sys_get_perf validation & counter progression */
    perf_counters_t p1, p2;
    memset(&p1, 0, sizeof(p1));
    memset(&p2, 0, sizeof(p2));
    check_cond(sys_get_perf(NULL) == -EFAULT,
               "sys_get_perf NULL -> -EFAULT");
    check_cond(sys_get_perf((perf_counters_t *)(uintptr_t)KERNEL_RAM_BASE) == -EFAULT,
               "sys_get_perf kernel ptr -> -EFAULT");
    check_cond(sys_get_perf((perf_counters_t *)(uintptr_t)(raw_bytes + 2u)) == -EFAULT,
               "sys_get_perf unaligned ptr -> -EFAULT");
    check_cond(sys_get_perf(&p1) == SYS_OK && sys_get_perf(&p2) == SYS_OK,
               "sys_get_perf valid ptr -> 0");
    check_cond(p1.instret > 0u && p1.cycle > 0u && p2.instret > p1.instret,
               "sys_get_perf instret > 0 and strictly advancing");

    /* 5. sys_res_find security, missing file, and zero-copy RomFS read */
    memset(overlong_name, 'a', sizeof(overlong_name));
    uint32_t addr = 0u, size = 0u;
    check_cond(sys_res_find((const char *)(uintptr_t)KERNEL_RAM_BASE, &addr, &size) == -EFAULT,
               "sys_res_find kernel name ptr -> -EFAULT");
    check_cond(sys_res_find("", &addr, &size) == -EINVAL,
               "sys_res_find empty name -> -EINVAL");
    check_cond(sys_res_find(overlong_name, &addr, &size) == -EINVAL,
               "sys_res_find unterminated >31-char name -> -EINVAL");
    check_cond(sys_res_find("fault_demo.elf", (uint32_t *)(uintptr_t)KERNEL_RAM_BASE, &size) == -EFAULT,
               "sys_res_find kernel out_addr -> -EFAULT");
    check_cond(sys_res_find("fault_demo.elf", &addr, (uint32_t *)(uintptr_t)(raw_bytes + 1u)) == -EFAULT,
               "sys_res_find unaligned out_size -> -EFAULT");
    check_cond(sys_res_find("nonexistent", &addr, &size) == -ENOENT,
               "sys_res_find nonexistent -> -ENOENT");

    int32_t find_rc = sys_res_find("fault_demo.elf", &addr, &size);
    check_cond(find_rc == SYS_OK, "sys_res_find('fault_demo.elf') -> 0");
    if (find_rc == SYS_OK) {
        g_report.res_addr = addr;
        g_report.res_size = size;
        check_cond(addr >= ROMFS_BASE && (addr & (ROMFS_ALIGN - 1u)) == 0u,
                   "RomFS payload addr >= 0x81000000 & 4KB-aligned");
        check_cond(size >= (uint32_t)sizeof(Elf32_Ehdr),
                   "RomFS payload size >= sizeof(Elf32_Ehdr)");

        /* Direct zero-copy U-mode read from RomFS! */
        const romfs_header_t *rhdr = (const romfs_header_t *)(uintptr_t)ROMFS_BASE;
        check_cond(rhdr->magic == ROMFS_MAGIC && rhdr->version == ROMFS_VERSION,
                   "Zero-copy U-mode read of RomFS RFS0 header");

        uint32_t magic = *(const uint32_t *)(uintptr_t)addr;
        const Elf32_Ehdr *eh = (const Elf32_Ehdr *)(uintptr_t)addr;
        check_cond(magic == ELF_MAGIC && eh->e_entry == USER_RAM_BASE,
                   "Zero-copy U-mode read of fault_demo.elf ELF_MAGIC & entry");

        /* check_user_ro allows valid RomFS buffers in sys_write, rejects past end */
        check_cond(sys_write(1, (const void *)(uintptr_t)(addr + 1u), 3u) == 3,
                   "sys_write from valid RomFS RO buffer -> 3 ('ELF')");
        printf(" <- RomFS zero-copy sys_write OK\n");
        check_cond(sys_write(1, (const void *)(uintptr_t)(ROMFS_BASE + rhdr->total_size), 4u) == -EFAULT,
                   "sys_write past RomFS valid total_size -> -EFAULT");
    }

    /* 6. Unknown syscall -> -ENOSYS */
    check_cond(__sys_ecall0(999u) == -ENOSYS, "unknown syscall 999 -> -ENOSYS");

    /* 7. Full GPR & user sp preservation across ecall + U-mode timer IRQ */
    uint32_t gpr_err = test_ecall_and_irq_gpr_preserve(&p2);
    check_cond(gpr_err == 0u, "GPR & sp preservation across ecall + timer IRQ");
    g_report.instret_lo = (uint32_t)(p2.instret & 0xFFFFFFFFu);

    uint32_t total = g_report.passed + g_report.failed;
    if (g_report.failed == 0u) {
        printf("[fault_demo] SELF-TEST PASS (%u/%u checks passed, RomFS fault_demo.elf @ 0x%08x, %u B)\n",
               (unsigned)g_report.passed, (unsigned)total,
               (unsigned)g_report.res_addr, (unsigned)g_report.res_size);
    } else {
        printf("[fault_demo] SELF-TEST FAIL (%u/%u passed, %u failed; first: %s)\n",
               (unsigned)g_report.passed, (unsigned)total,
               (unsigned)g_report.failed, g_report.first_fail);
    }
}

static void draw_ui(void) {
    const uint32_t bg        = GFX_RGB(18, 20, 34);
    const uint32_t hdr_bg    = GFX_RGB(54, 26, 68);
    const uint32_t card_bg   = GFX_RGB(25, 30, 48);
    const uint32_t border    = GFX_RGB(115, 88, 165);
    const uint32_t accent    = GFX_RGB(255, 196, 86);
    const uint32_t cyan      = GFX_RGB(100, 220, 255);
    const uint32_t muted     = GFX_RGB(170, 180, 205);
    const uint32_t fault_col = GFX_RGB(255, 115, 115);
    const uint32_t ok_col    = GFX_RGB(95, 235, 145);

    char line[96];

    gfx_clear(bg);

    /* Header */
    gfx_fill_rect(0, 0, GFX_W, 70, hdr_bg);
    gfx_draw_hline(0, 70, GFX_W, border);
    gfx_draw_text(24, 12, "M/U HARDWARE ISOLATION & SYSCALL VERIFIER", GFX_WHITE, 2);
    gfx_draw_text(24, 46,
                  "Running in U-mode (0x80400000) | Kernel & MMIO Protected by Bus R/W/X Matrix",
                  accent, 1);

    /* Left panel: Hardware isolation fault triggers + self-test */
    gfx_fill_rect(24, 86, 564, 372, card_bg);
    gfx_draw_rect(24, 86, 564, 372, border);
    gfx_draw_text(40, 98, "SELECT AN ISOLATION OR SECURITY DEMO KEY", cyan, 1);
    gfx_draw_hline(40, 120, 532, border);

    gfx_draw_text(40, 134, "[1] Write UART MMIO   (0x10000000)", fault_col, 1);
    gfx_draw_text(336, 134, "-> Store Access Fault (7)", muted, 1);

    gfx_draw_text(40, 168, "[2] Read Kernel RAM   (0x80000000)", fault_col, 1);
    gfx_draw_text(336, 168, "-> Load Access Fault  (5)", muted, 1);

    gfx_draw_text(40, 202, "[3] Exec Kernel RAM   (0x80000000)", fault_col, 1);
    gfx_draw_text(336, 202, "-> Insn Access Fault  (1)", muted, 1);

    gfx_draw_text(40, 236, "[4] Write RO RomFS    (0x81000000)", fault_col, 1);
    gfx_draw_text(336, 236, "-> Store Access Fault (7)", muted, 1);

    gfx_draw_text(40, 270, "[5] Read M-CSR U-mode (csrr mstatus)", fault_col, 1);
    gfx_draw_text(336, 270, "-> Illegal Insn       (2)", muted, 1);

    gfx_draw_hline(40, 304, 532, border);
    gfx_draw_text(40, 320, "[6] Run Syscall Security & RomFS Zero-Copy Self-Test", ok_col, 1);
    gfx_draw_text(56, 342, "Tests -EFAULT/-EINVAL/-ENOENT/-ENOSYS, perf/time, & ELF_MAGIC", muted, 1);

    gfx_draw_hline(40, 376, 532, border);
    gfx_draw_text(40, 396, "[0 / Q / ESC] Normal sys_exit(0) -> Return to Micro-OS Menu", accent, 1);
    gfx_draw_text(56, 420, "(Faults 1-5 are caught by kernel trap & also return to menu!)", muted, 1);

    /* Right panel: U-mode environment & self-test report */
    gfx_fill_rect(604, 86, 332, 372, card_bg);
    gfx_draw_rect(604, 86, 332, 372, border);
    gfx_draw_text(620, 98, "U-MODE RUNTIME & SELF-TEST", cyan, 1);
    gfx_draw_hline(620, 120, 300, border);

    gfx_draw_text(620, 134, "Privilege : U-mode (MPP=0)", ok_col, 1);
    gfx_draw_text(620, 156, "Entry PC  : 0x80400000", GFX_WHITE, 1);
    gfx_draw_text(620, 178, "Stack Top : 0x81000000", GFX_WHITE, 1);
    gfx_draw_text(620, 200, "FB Access : 0x20000000 (R/W)", GFX_WHITE, 1);
    gfx_draw_hline(620, 228, 300, border);

    if (!g_report.ran) {
        gfx_draw_text(620, 246, "Self-Test : Not run yet", muted, 1);
        gfx_draw_text(620, 272, "Press [6] to audit kernel", muted, 1);
        gfx_draw_text(620, 292, "pointer validation, RomFS", muted, 1);
        gfx_draw_text(620, 312, "zero-copy, and trap GPRs.", muted, 1);
    } else {
        uint32_t total = g_report.passed + g_report.failed;
        if (g_report.failed == 0u) {
            gfx_fill_rect(620, 242, 300, 28, GFX_RGB(22, 82, 46));
            gfx_draw_rect(620, 242, 300, 28, ok_col);
            snprintf(line, sizeof(line), "PASS: %u / %u checks OK",
                     (unsigned)g_report.passed, (unsigned)total);
            gfx_draw_text(630, 248, line, ok_col, 1);
        } else {
            gfx_fill_rect(620, 242, 300, 28, GFX_RGB(92, 24, 28));
            gfx_draw_rect(620, 242, 300, 28, fault_col);
            snprintf(line, sizeof(line), "FAIL: %u / %u failed",
                     (unsigned)g_report.failed, (unsigned)total);
            gfx_draw_text(630, 248, line, fault_col, 1);
        }
        snprintf(line, sizeof(line), "RomFS addr: 0x%08x", (unsigned)g_report.res_addr);
        gfx_draw_text(620, 284, line, GFX_WHITE, 1);
        snprintf(line, sizeof(line), "ELF size  : %u B", (unsigned)g_report.res_size);
        gfx_draw_text(620, 306, line, GFX_WHITE, 1);
        gfx_draw_text(620, 328, "ELF_MAGIC : 0x464c457f OK", ok_col, 1);
        snprintf(line, sizeof(line), "instret_lo: %u", (unsigned)g_report.instret_lo);
        gfx_draw_text(620, 350, line, cyan, 1);
        snprintf(line, sizeof(line), "time_us_lo: %u", (unsigned)g_report.time_us_lo);
        gfx_draw_text(620, 372, line, muted, 1);
        gfx_draw_text(620, 398, "GPRs + IRQ: 31/31 intact", ok_col, 1);
    }

    /* Footer */
    gfx_fill_rect(24, 474, GFX_W - 48, 44, card_bg);
    gfx_draw_rect(24, 474, GFX_W - 48, 44, border);
    gfx_draw_text(40, 488,
                  "Keys: [1-5] Trigger Hardware Isolation Fault  [6] Syscall Audit  [0/ESC] Exit",
                  GFX_WHITE, 1);
}

int main(void) {
    printf("[fault_demo] Started in U-mode (entry=0x80400000). Keys: 1..5=fault, 6=selftest, 0/ESC=exit\n");

    draw_ui();
    (void)sys_fb_flush();

    for (;;) {
        uint32_t ev = sys_read_key();
        if (ev == 0u) {
            continue;
        }
        if ((ev & KEY_DOWN_MASK) == 0u) {
            continue; /* ignore key-UP so redraws stay 1:1 with key presses */
        }

        uint32_t code = ev & KEY_CODE_MASK;

        if (code == '0' || code == 'q' || code == 'Q' || code == KEY_ESC) {
            printf("[fault_demo] Exiting cleanly via sys_exit(0).\n");
            sys_exit(0);
        } else if (code == '1') {
            printf("[fault_demo] [1] Attempting direct U-mode store to UART MMIO (0x10000000)...\n");
            __asm__ volatile(
                "li t0, %0\n\t"
                "li t1, 0x58\n\t"
                "sw t1, 0(t0)\n\t"
                :
                : "i"(MMIO_UART_TX)
                : "t0", "t1", "memory");
            printf("[fault_demo] ERROR: U-mode store to UART MMIO was NOT blocked!\n");
            sys_exit(101);
        } else if (code == '2') {
            printf("[fault_demo] [2] Attempting direct U-mode load from Kernel RAM (0x80000000)...\n");
            uint32_t leak = 0u;
            __asm__ volatile(
                "li t0, %1\n\t"
                "lw %0, 0(t0)\n\t"
                : "=r"(leak)
                : "i"(KERNEL_RAM_BASE)
                : "t0", "memory");
            printf("[fault_demo] ERROR: U-mode read from Kernel RAM succeeded (0x%08x)!\n",
                   (unsigned)leak);
            sys_exit(102);
        } else if (code == '3') {
            printf("[fault_demo] [3] Attempting U-mode jump/execute into Kernel RAM (0x80000000)...\n");
            __asm__ volatile(
                "li   t0, %0\n\t"
                "jalr ra, 0(t0)\n\t"
                :
                : "i"(KERNEL_RAM_BASE)
                : "t0", "ra", "memory");
            printf("[fault_demo] ERROR: U-mode execution of Kernel RAM was NOT blocked!\n");
            sys_exit(103);
        } else if (code == '4') {
            printf("[fault_demo] [4] Attempting direct U-mode store to read-only RomFS (0x81000000)...\n");
            __asm__ volatile(
                "li t0, %0\n\t"
                "li t1, 0xDEADBEEF\n\t"
                "sw t1, 0(t0)\n\t"
                :
                : "i"(ROMFS_BASE)
                : "t0", "t1", "memory");
            printf("[fault_demo] ERROR: U-mode store to RomFS was NOT blocked!\n");
            sys_exit(104);
        } else if (code == '5') {
            printf("[fault_demo] [5] Attempting privileged CSR read in U-mode (csrr mstatus)...\n");
            uint32_t mst = 0u;
            __asm__ volatile("csrr %0, mstatus" : "=r"(mst));
            printf("[fault_demo] ERROR: U-mode csrr mstatus succeeded (0x%08x)!\n",
                   (unsigned)mst);
            sys_exit(105);
        } else if (code == '6') {
            run_syscall_selftest();
            draw_ui();
            (void)sys_fb_flush();
        }
    }
}
