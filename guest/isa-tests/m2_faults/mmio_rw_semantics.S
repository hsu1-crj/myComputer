/*
 * M2 MMIO / framebuffer read-write semantics (no trap expected):
 *   - FB_INFO reads 0x021C03C0 (540<<16 | 960)
 *   - write-only FB_CTRL reads back 0
 *   - stores to read-only FB_INFO / KBD_EVENT / HOST_TIME_LO are ignored (no fault)
 *   - framebuffer lb/lh/lw/sb/sh/sw round trip (little-endian, sign/zero extension)
 * Pass: HALT = 0. Fail: HALT = failing check number (1..).
 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    /* 1: FB_INFO value */
    li   t0, MMIO_FB_INFO
    lw   t1, 0(t0)
    li   t2, 0x021C03C0
    li   a0, 1
    bne  t1, t2, fail

    /* 2: write-only FB_CTRL reads 0 */
    li   t0, MMIO_FB_CTRL
    lw   t1, 0(t0)
    li   a0, 2
    bne  t1, zero, fail

    /* 3: store to read-only FB_INFO ignored (value unchanged) */
    li   t0, MMIO_FB_INFO
    li   t1, 0x12345678
    sw   t1, 0(t0)
    lw   t1, 0(t0)
    li   a0, 3
    bne  t1, t2, fail

    /* 4: store to read-only KBD_EVENT ignored, queue still reads 0 (empty) */
    li   t0, MMIO_KBD_EVENT
    li   t1, 0x80000041
    sw   t1, 0(t0)
    li   a0, 4
    lw   t1, 0(t0)
    bne  t1, zero, fail

    /* 5: store to read-only HOST_TIME_LO ignored without fault */
    li   t0, MMIO_HOST_TIME_LO
    sw   zero, 0(t0)
    lw   t1, 0(t0)             /* readable afterwards */

    /* 6: FB word round trip */
    li   t0, FB_BASE
    li   t1, 0xA1B2C3D4
    sw   t1, 0(t0)
    lw   t3, 0(t0)
    li   a0, 6
    bne  t3, t1, fail

    /* 7: little-endian bytes via lb/lbu (0xD4 C3 B2 A1) */
    lbu  t3, 0(t0)
    li   t4, 0xD4
    li   a0, 7
    bne  t3, t4, fail
    lb   t3, 0(t0)             /* sign-extended 0xFFFFFFD4 */
    li   t4, -44
    li   a0, 8
    bne  t3, t4, fail
    lbu  t3, 3(t0)
    li   t4, 0xA1
    li   a0, 9
    bne  t3, t4, fail

    /* 10: halfwords lh/lhu (0xC3D4 low, 0xA1B2 high) */
    lhu  t3, 0(t0)
    li   t4, 0xC3D4
    li   a0, 10
    bne  t3, t4, fail
    lh   t3, 2(t0)             /* 0xA1B2 sign-extended */
    li   t4, 0xFFFFA1B2
    li   a0, 11
    bne  t3, t4, fail

    /* 12: sb merges into word */
    li   t1, 0x5A
    sb   t1, 1(t0)             /* 0xA1B25AD4 */
    lw   t3, 0(t0)
    li   t4, 0xA1B25AD4
    li   a0, 12
    bne  t3, t4, fail

    /* 13: sh merges into word */
    li   t1, 0x1234
    sh   t1, 2(t0)             /* 0x12345AD4 */
    lw   t3, 0(t0)
    li   t4, 0x12345AD4
    li   a0, 13
    bne  t3, t4, fail

    /* 14: last framebuffer pixel (960*540-1) word round trip */
    li   t5, FB_BASE + 960*540*4 - 4
    li   t1, 0xCAFEBABE
    sw   t1, 0(t5)
    lw   t3, 0(t5)
    li   a0, 14
    bne  t3, t1, fail

    /* 15: FB_CTRL store + FB_INFO still intact */
    li   t0, MMIO_FB_CTRL
    li   t1, 1
    sw   t1, 0(t0)
    li   t0, MMIO_FB_INFO
    lw   t1, 0(t0)
    li   a0, 15
    bne  t1, t2, fail

    li   a0, 0
fail:
    li   t0, MMIO_HALT
    sw   a0, 0(t0)
    j    .
