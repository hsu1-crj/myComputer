/*
 * m2_bench.c - M2 performance & single-page 960x540 QOI decode estimator.
 *
 *   1. Generates a colourful 960x540 synthetic "slide" procedurally and QOI
 *      encodes it into RAM (exercises QOI_OP_RUN / INDEX / DIFF / LUMA / RGB /
 *      RGBA, not just trivial runs).
 *   2. Decodes it BENCH_ITERS times straight into the framebuffer (0x2000_0000)
 *      with a genuine QOI decoder; time measured with the host microsecond
 *      counter (32-bit deltas only, no 64-bit division).
 *   3. Verifies the framebuffer pixel checksum against the generator's.
 *   4. Short pure-ALU and RAM-throughput passes.
 *   5. Prints results on the UART, flushes the framebuffer once, HALT = 0.
 * Returns non-zero (halt code) on any verification failure.
 */
#include <stdint.h>

#include "font8x16.h"
#include "gfx.h"
#include "libc.h"
#include "mmio.h"

#define BENCH_ITERS 12u
#define NPIX        ((uint32_t)FB_WIDTH * (uint32_t)FB_HEIGHT)
#define QOI_BUF     ((uint8_t *)(uintptr_t)0x80200000u) /* kernel RAM, 1.5 MB window */
#define QOI_BUF_MAX 0x00180000u
#define MEM_BUF     ((volatile uint32_t *)(uintptr_t)0x80380000u) /* 64 KB scratch */

#define QOI_OP_INDEX 0x00
#define QOI_OP_DIFF  0x40
#define QOI_OP_LUMA  0x80
#define QOI_OP_RUN   0xC0
#define QOI_OP_RGB   0xFE
#define QOI_OP_RGBA  0xFF

static uint32_t hash32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

static uint32_t pack(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    return (r & 255u) | ((g & 255u) << 8) | ((b & 255u) << 16) | (a << 24);
}

/* ---- procedural slide: packed pixel (0xAABBGGRR) at (x, y) ---- */
static const char slide_title[] = "QOI decode benchmark 960x540";

static uint32_t slide_px(uint32_t x, uint32_t y) {
    uint32_t r, g, b, a = 255u;
    if (y < 120u) { /* smooth gradient -> DIFF / LUMA */
        r = (x * 273u) >> 10;
        g = y * 2u;
        b = 255u - r;
    } else if (y >= 140u && y < 172u && x >= 40u && x < 40u + 28u * 16u &&
               ((font8x16[(uint8_t)slide_title[(x - 40u) >> 4] - FONT8X16_FIRST][(y - 140u) >> 1] >>
                 (7u - (((x - 40u) >> 1) & 7u))) & 1u)) {
        r = 240u; g = 240u; b = 255u; /* text pixels */
    } else if (y >= 200u && y < 280u) { /* 4-colour vertical stripes -> INDEX */
        static const uint32_t pal[4][3] = {{200, 40, 40}, {40, 200, 60}, {50, 80, 220}, {230, 210, 40}};
        uint32_t s = (x >> 3) & 3u;
        r = pal[s][0]; g = pal[s][1]; b = pal[s][2];
    } else if (y >= 300u && y < 380u) { /* noise -> RGB / LUMA / DIFF */
        uint32_t h = hash32(x * 7919u + y * 104729u);
        if (x < 480u) {
            r = h; g = h >> 8; b = h >> 16;
        } else if (x < 720u) {
            r = 128u + (h & 3u); g = 96u + ((h >> 2) & 3u); b = 64u + ((h >> 4) & 3u);
        } else {
            r = 128u + (h & 15u); g = 96u + ((h >> 4) & 15u); b = 64u + ((h >> 8) & 15u);
        }
    } else if (y >= 400u && y < 460u) { /* translucent band -> RGBA */
        r = (x * 273u) >> 10; g = 128u; b = (y * 4u) & 255u;
        a = 255u - (x >> 2);
    } else {
        uint32_t i = (x * 546u) >> 16; /* disc index 0..7 (x/120) */
        int32_t dx = (int32_t)x - (int32_t)(60u + 120u * (i > 7u ? 7u : i));
        int32_t dy = (int32_t)y - 500;
        uint32_t d2 = (uint32_t)(dx * dx + dy * dy);
        if (y >= 460u && d2 < 38u * 38u) { /* shaded discs */
            r = 40u + i * 28u + (d2 >> 4);
            g = 220u - i * 20u - (d2 >> 5);
            b = 60u + (d2 >> 3);
        } else { /* background: constant per row -> RUN */
            r = 16u + (y >> 4); g = 20u + (y >> 5); b = 48u + (y >> 3);
        }
    }
    return pack(r, g, b, a);
}

static uint32_t checksum_step(uint32_t h, uint32_t px) {
    return (h ^ px) * 16777619u;
}

/* ---- compact QOI encoder (spec-conformant), returns encoded size ---- */
static uint32_t qoi_encode(uint8_t *o, uint32_t w, uint32_t h, uint32_t *sum) {
    uint32_t index[64];
    for (int i = 0; i < 64; i++) {
        index[i] = 0u;
    }
    uint32_t p = 0u;
    o[p++] = 'q'; o[p++] = 'o'; o[p++] = 'i'; o[p++] = 'f';
    for (int s = 24; s >= 0; s -= 8) { o[p++] = (uint8_t)(w >> s); }
    for (int s = 24; s >= 0; s -= 8) { o[p++] = (uint8_t)(h >> s); }
    o[p++] = 4; o[p++] = 0;
    uint32_t prev = pack(0, 0, 0, 255), run = 0, hs = 2166136261u;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint32_t px = slide_px(x, y);
            hs = checksum_step(hs, px);
            if (px == prev) {
                if (++run == 62u) { o[p++] = (uint8_t)(QOI_OP_RUN | 61); run = 0; }
                continue;
            }
            if (run) { o[p++] = (uint8_t)(QOI_OP_RUN | (run - 1u)); run = 0; }
            uint32_t r = px & 255u, g = (px >> 8) & 255u, b = (px >> 16) & 255u, a = px >> 24;
            uint32_t idx = (r * 3u + g * 5u + b * 7u + a * 11u) & 63u;
            if (index[idx] == px) {
                o[p++] = (uint8_t)(QOI_OP_INDEX | idx);
            } else {
                index[idx] = px;
                if ((px >> 24) == (prev >> 24)) {
                    int32_t dr = (int32_t)r - (int32_t)(prev & 255u);
                    int32_t dg = (int32_t)g - (int32_t)((prev >> 8) & 255u);
                    int32_t db = (int32_t)b - (int32_t)((prev >> 16) & 255u);
                    int32_t drg = dr - dg, dbg = db - dg;
                    if (dr >= -2 && dr <= 1 && dg >= -2 && dg <= 1 && db >= -2 && db <= 1) {
                        o[p++] = (uint8_t)(QOI_OP_DIFF | ((dr + 2) << 4) | ((dg + 2) << 2) | (db + 2));
                    } else if (dg >= -32 && dg <= 31 && drg >= -8 && drg <= 7 && dbg >= -8 && dbg <= 7) {
                        o[p++] = (uint8_t)(QOI_OP_LUMA | (dg + 32));
                        o[p++] = (uint8_t)(((drg + 8) << 4) | (dbg + 8));
                    } else {
                        o[p++] = QOI_OP_RGB; o[p++] = (uint8_t)r; o[p++] = (uint8_t)g; o[p++] = (uint8_t)b;
                    }
                } else {
                    o[p++] = QOI_OP_RGBA; o[p++] = (uint8_t)r; o[p++] = (uint8_t)g;
                    o[p++] = (uint8_t)b; o[p++] = (uint8_t)a;
                }
            }
            prev = px;
            if (p > QOI_BUF_MAX - 16u) { return 0u; } /* overflow guard */
        }
    }
    if (run) { o[p++] = (uint8_t)(QOI_OP_RUN | (run - 1u)); }
    for (int i = 0; i < 7; i++) { o[p++] = 0; }
    o[p++] = 1;
    *sum = hs;
    return p;
}

/* ---- QOI decoder: writes packed 0xAABBGGRR pixels to out[]; returns pixel count ---- */
static uint32_t qoi_decode(const uint8_t *in, uint32_t len, volatile uint32_t *out, uint32_t max_px) {
    uint32_t index[64];
    for (int i = 0; i < 64; i++) {
        index[i] = 0u;
    }
    uint32_t w = ((uint32_t)in[4] << 24) | ((uint32_t)in[5] << 16) | ((uint32_t)in[6] << 8) | in[7];
    uint32_t h = ((uint32_t)in[8] << 24) | ((uint32_t)in[9] << 16) | ((uint32_t)in[10] << 8) | in[11];
    uint32_t n = w * h;
    if (in[0] != 'q' || in[1] != 'o' || in[2] != 'i' || in[3] != 'f' || n > max_px) {
        return 0u;
    }
    uint32_t p = 14u, end = len - 8u, run = 0u;
    uint32_t r = 0u, g = 0u, b = 0u, a = 255u, px = pack(0, 0, 0, 255);
    for (uint32_t i = 0; i < n; i++) {
        if (run > 0u) {
            run--;
        } else if (p < end) {
            uint32_t b1 = in[p++];
            if (b1 == QOI_OP_RGB) {
                r = in[p]; g = in[p + 1]; b = in[p + 2]; p += 3u;
            } else if (b1 == QOI_OP_RGBA) {
                r = in[p]; g = in[p + 1]; b = in[p + 2]; a = in[p + 3]; p += 4u;
            } else if ((b1 & 0xC0u) == QOI_OP_INDEX) {
                px = index[b1];
                r = px & 255u; g = (px >> 8) & 255u; b = (px >> 16) & 255u; a = px >> 24;
            } else if ((b1 & 0xC0u) == QOI_OP_DIFF) {
                r = (r + ((b1 >> 4) & 3u) - 2u) & 255u;
                g = (g + ((b1 >> 2) & 3u) - 2u) & 255u;
                b = (b + (b1 & 3u) - 2u) & 255u;
            } else if ((b1 & 0xC0u) == QOI_OP_LUMA) {
                uint32_t b2 = in[p++], vg = (b1 & 0x3Fu) - 32u;
                r = (r + vg - 8u + ((b2 >> 4) & 15u)) & 255u;
                g = (g + vg) & 255u;
                b = (b + vg - 8u + (b2 & 15u)) & 255u;
            } else {
                run = b1 & 0x3Fu;
            }
            px = pack(r, g, b, a);
            index[(r * 3u + g * 5u + b * 7u + a * 11u) & 63u] = px;
        }
        out[i] = px;
    }
    return n;
}

static uint32_t fb_checksum(void) {
    volatile uint32_t *fb = gfx_fb();
    uint32_t hs = 2166136261u;
    for (uint32_t i = 0; i < NPIX; i++) {
        hs = checksum_step(hs, fb[i]);
    }
    return hs;
}

static uint32_t elapsed_us(uint64_t t0) {
    return (uint32_t)(gfx_host_time_us() - t0); /* valid for deltas < 71 min */
}

int main(void) {
    printf("MyComputer M2 benchmark\n");
    if (gfx_fb_info() != (((uint32_t)FB_HEIGHT << 16) | (uint32_t)FB_WIDTH)) {
        printf("FAIL: bad FB_INFO\n");
        return 1;
    }

    uint32_t expect = 0u;
    uint32_t len = qoi_encode(QOI_BUF, FB_WIDTH, FB_HEIGHT, &expect);
    if (len == 0u) {
        printf("FAIL: QOI encode overflow\n");
        return 2;
    }
    printf("QOI slide encoded: %u bytes (%u%% of raw), expect checksum %08x\n", (unsigned)len,
           (unsigned)(len / (NPIX * 4u / 100u)), (unsigned)expect);

    /* Warm-up decode + verification (untimed). */
    if (qoi_decode(QOI_BUF, len, gfx_fb(), NPIX) != NPIX || fb_checksum() != expect) {
        printf("FAIL: QOI decode checksum mismatch\n");
        return 3;
    }

    uint64_t t0 = gfx_host_time_us();
    for (uint32_t it = 0; it < BENCH_ITERS; it++) {
        if (qoi_decode(QOI_BUF, len, gfx_fb(), NPIX) != NPIX) {
            return 4;
        }
    }
    uint32_t qoi_us = elapsed_us(t0);
    uint32_t chk = fb_checksum();
    if (chk != expect) {
        printf("FAIL: checksum %08x != %08x\n", (unsigned)chk, (unsigned)expect);
        return 5;
    }
    uint32_t per_us = qoi_us / BENCH_ITERS;
    printf("QOI 960x540 decode: %u.%02u ms per page (%u us/page, %u pages, total %u us)\n",
           (unsigned)(per_us / 1000u), (unsigned)((per_us % 1000u) / 10u),
           (unsigned)per_us, (unsigned)BENCH_ITERS, (unsigned)qoi_us);
    printf("QOI pixel checksum: %08x OK\n", (unsigned)chk);

    /* Pure ALU pass (xorshift + multiply-add), ~13 instructions / iteration. */
    t0 = gfx_host_time_us();
    uint32_t x = 1u, acc = 0u;
    for (uint32_t i = 0; i < (1u << 19); i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        acc += x * 2654435761u + i;
    }
    uint32_t alu_us = elapsed_us(t0);
    printf("ALU pass: %u ms (acc=%08x)\n", (unsigned)(alu_us / 1000u), (unsigned)acc);

    /* RAM pass: write+read-back 64 KB, 32 sweeps. */
    t0 = gfx_host_time_us();
    uint32_t msum = 0u;
    for (uint32_t pass = 0; pass < 32u; pass++) {
        for (uint32_t i = 0; i < 16384u; i++) {
            MEM_BUF[i] = i ^ pass;
        }
        for (uint32_t i = 0; i < 16384u; i++) {
            msum += MEM_BUF[i];
        }
    }
    uint32_t mem_us = elapsed_us(t0);
    /* sum over passes of (sum_i (i ^ pass)) == 32 * 16384*16383/2 (pass < 16384 keeps the set) */
    printf("RAM pass: %u ms (sum=%08x)\n", (unsigned)(mem_us / 1000u), (unsigned)msum);
    if (msum != 32u * (16384u * 16383u / 2u)) {
        printf("FAIL: RAM pass checksum\n");
        return 6;
    }

    gfx_fb_flush();
    printf("M2 benchmark done.\n");
    return 0;
}
