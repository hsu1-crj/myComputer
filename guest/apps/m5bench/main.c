/*
 * guest/apps/m5bench/main.c - M5-A2 Conv2 GEMM workload bench (kernel-mode).
 *
 * Replicates the M4 TinyCNN Conv2 layer shape (im2col buffer 196x144 int8,
 * weights 32x144, output 196x32; ~39 KB working set, larger than the biggest
 * modelled L1 D-Cache of 16 KB) and times four GEMM kernel configurations:
 *
 *   cfg=naive   : plain row/output-channel/K loop (infer-style, 4-wide unroll)
 *   cfg=tile    : row-block x output-channel-block loop tiling
 *   cfg=pack    : tiling + packed panels (A rows packed to 4-byte words,
 *                 weights K-major packed per OC block)
 *   cfg=vdot4a  : tiling + packing + custom-0 vdot4a microkernel
 *                 (.insn r 0x0B,1,0x00; requires emulator --custom-ext)
 *
 * Every configuration must produce a bit-exact output tensor (same accumulation
 * order over K); a mismatch halts with a non-zero exit code.
 * Per-configuration instret/cycle are measured with the mcycle/minstret CSRs.
 * Run with --cpi-model --dcache <spec> --stats to study memory-hierarchy
 * behaviour; see scripts/regress/run_m5_cache.sh.
 */
#include <stdint.h>

#include "libc.h"
#include "mmio.h"

/* Conv2 geometry (tools/export_model.py layer 2). */
#define M   196u /* 14 x 14 output spatial positions */
#define K   144u /* 3*3*16, already 4-byte aligned   */
#define KW  (K / 4u)
#define OC  32u

#define RB  16u /* row block        */
#define OB  8u  /* output ch. block */

#define BENCH_ITERS 4u

static _Alignas(4) int8_t g_col[M * K];    /* im2col activations, 28,224 B */
static _Alignas(4) int8_t g_w[OC * K];     /* weights, 4,608 B             */
static _Alignas(4) int8_t g_y[OC * M];     /* output, 6,272 B              */
/* Total tensor working set ~39 KB > 16 KB max L1 model. */

static int32_t g_bias[OC];
static int32_t g_m0[OC];
static int32_t g_rshift[OC];

static uint32_t g_lcg = 0x12345678u;
static int8_t lcg_i8(void) {
    g_lcg = g_lcg * 1664525u + 1013904223u;
    return (int8_t)(int32_t)((g_lcg >> 16) & 0xFFu) / 2;
}

static int64_t read_mcycle(void) {
    uint32_t hi, lo, hi2;
    do {
        __asm__ volatile ("csrr %0, mcycleh" : "=r"(hi));
        __asm__ volatile ("csrr %0, mcycle" : "=r"(lo));
        __asm__ volatile ("csrr %0, mcycleh" : "=r"(hi2));
    } while (hi != hi2);
    return ((int64_t)hi << 32) | (int64_t)lo;
}

static int64_t read_minstret(void) {
    uint32_t hi, lo, hi2;
    do {
        __asm__ volatile ("csrr %0, minstreth" : "=r"(hi));
        __asm__ volatile ("csrr %0, minstret" : "=r"(lo));
        __asm__ volatile ("csrr %0, minstreth" : "=r"(hi2));
    } while (hi != hi2);
    return ((int64_t)hi << 32) | (int64_t)lo;
}

/* Same rounding as infer's requantize_i32_to_i8 (fused zp_out + clamp). */
static int8_t requant(int32_t acc, int32_t oc) {
    int64_t prod = (int64_t)acc * (int64_t)g_m0[oc];
    int32_t ab = (int32_t)((prod + (1LL << 30)) >> 31);
    int32_t scaled;
    if (g_rshift[oc] == 0) {
        scaled = ab;
    } else {
        int32_t nudge = (1 << (g_rshift[oc] - 1)) - (ab < 0 ? 1 : 0);
        scaled = (ab + nudge) >> g_rshift[oc];
    }
    int32_t res = scaled - 10; /* zp_out */
    if (res < -128) {
        res = -128;
    }
    if (res > 127) {
        res = 127;
    }
    return (int8_t)res;
}

static void vdot4a(int32_t *acc, uint32_t a, uint32_t w) {
    __asm__ volatile (".insn r 0x0B, 1, 0x00, %0, %1, %2"
                      : "+r"(*acc) : "r"(a), "r"(w));
}

static uint32_t pack4(const int8_t *p) {
    return (uint32_t)(uint8_t)p[0] | ((uint32_t)(uint8_t)p[1] << 8) |
           ((uint32_t)(uint8_t)p[2] << 16) | ((uint32_t)(uint8_t)p[3] << 24);
}

/* --- cfg=naive: infer-style row-major GEMM --- */
static void gemm_naive(void) {
    for (uint32_t row = 0u; row < M; row++) {
        const int8_t *a = &g_col[row * K];
        int8_t *y = &g_y[row * OC];
        for (uint32_t oc = 0u; oc < OC; oc++) {
            const int8_t *w = &g_w[oc * K];
            int32_t acc = g_bias[oc];
            for (uint32_t k = 0u; k < K; k += 4u) {
                acc += (int32_t)a[k + 0] * (int32_t)w[k + 0] +
                       (int32_t)a[k + 1] * (int32_t)w[k + 1] +
                       (int32_t)a[k + 2] * (int32_t)w[k + 2] +
                       (int32_t)a[k + 3] * (int32_t)w[k + 3];
            }
            y[oc] = requant(acc, oc);
        }
    }
}

/* --- cfg=tile: row-block x oc-block tiling only --- */
static void gemm_tiled(void) {
    for (uint32_t r0 = 0u; r0 < M; r0 += RB) {
        const uint32_t rm = (r0 + RB <= M) ? RB : (M - r0);
        for (uint32_t o0 = 0u; o0 < OC; o0 += OB) {
            for (uint32_t r = 0u; r < rm; r++) {
                const int8_t *a = &g_col[(r0 + r) * K];
                int8_t *y = &g_y[(r0 + r) * OC + o0];
                for (uint32_t oc = 0u; oc < OB; oc++) {
                    const int8_t *w = &g_w[(o0 + oc) * K];
                    int32_t acc = g_bias[o0 + oc];
                    for (uint32_t k = 0u; k < K; k += 4u) {
                        acc += (int32_t)a[k + 0] * (int32_t)w[k + 0] +
                               (int32_t)a[k + 1] * (int32_t)w[k + 1] +
                               (int32_t)a[k + 2] * (int32_t)w[k + 2] +
                               (int32_t)a[k + 3] * (int32_t)w[k + 3];
                    }
                    y[oc] = requant(acc, o0 + oc);
                }
            }
        }
    }
}

/* K-major packed weights for the pack/vdot4a kernels: wp[ob][k][o] with the
 * OB output channels of a block interleaved, so one activation byte fans out
 * to OB sequential weights. */
static _Alignas(4) int8_t g_wp[(OC / OB) * K * OB];

static void pack_weights_kmajor(void) {
    for (uint32_t ob = 0u; ob < OC / OB; ob++) {
        int8_t *dst = &g_wp[ob * K * OB];
        for (uint32_t k = 0u; k < K; k++) {
            for (uint32_t o = 0u; o < OB; o++) {
                dst[k * OB + o] = g_w[(ob * OB + o) * K + k];
            }
        }
    }
}

/* --- cfg=pack: tiling + packed panels --- */
static void gemm_packed(void) {
    for (uint32_t r0 = 0u; r0 < M; r0 += RB) {
        const uint32_t rm = (r0 + RB <= M) ? RB : (M - r0);
        for (uint32_t ob = 0u; ob < OC / OB; ob++) {
            const int8_t *wp = &g_wp[ob * K * OB];
            for (uint32_t r = 0u; r < rm; r++) {
                const int8_t *a = &g_col[(r0 + r) * K];
                int8_t *y = &g_y[(r0 + r) * OC + ob * OB];
                int32_t acc[OB];
                for (uint32_t o = 0u; o < OB; o++) {
                    acc[o] = g_bias[ob * OB + o];
                }
                for (uint32_t k = 0u; k < K; k++) {
                    const int32_t av = (int32_t)a[k];
                    const int8_t *wr = &wp[k * OB];
                    for (uint32_t o = 0u; o < OB; o++) {
                        acc[o] += av * (int32_t)wr[o];
                    }
                }
                for (uint32_t o = 0u; o < OB; o++) {
                    y[o] = requant(acc[o], ob * OB + o);
                }
            }
        }
    }
}

/* --- cfg=vdot4a: tiling + packing + custom-0 vdot4a microkernel --- */
static void gemm_vdot4a(void) {
    uint32_t aw[KW]; /* one output row packed to 4-byte words (in-loop pack) */
    uint32_t ww[KW * OB]; /* packed OC-block weights as words */
    for (uint32_t ob = 0u; ob < OC / OB; ob++) {
        for (uint32_t o = 0u; o < OB; o++) {
            const int8_t *w = &g_w[(ob * OB + o) * K];
            for (uint32_t kw = 0u; kw < KW; kw++) {
                ww[kw * OB + o] = pack4(&w[kw * 4]);
            }
        }
        for (uint32_t row = 0u; row < M; row++) {
            const int8_t *a = &g_col[row * K];
            for (uint32_t kw = 0u; kw < KW; kw++) {
                aw[kw] = pack4(&a[kw * 4]);
            }
            for (uint32_t o = 0u; o < OB; o++) {
                int32_t acc = g_bias[ob * OB + o];
                for (uint32_t kw = 0u; kw < KW; kw++) {
                    vdot4a(&acc, aw[kw], ww[kw * OB + o]);
                }
                g_y[row * OC + ob * OB + o] = requant(acc, ob * OB + o);
            }
        }
    }
}

static uint32_t checksum(void) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0u; i < OC * M; i++) {
        h ^= (uint32_t)(uint8_t)g_y[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t ref_checksum = 0u;

static int run_cfg(const char *name, void (*fn)(void)) {
    for (uint32_t i = 0u; i < OC * M; i++) {
        g_y[i] = 0;
    }
    int64_t t0c = read_mcycle();
    int64_t t0i = read_minstret();
    for (uint32_t it = 0u; it < BENCH_ITERS; it++) {
        fn();
    }
    int64_t t1c = read_mcycle();
    int64_t t1i = read_minstret();
    uint32_t cyc = (uint32_t)(t1c - t0c);
    uint32_t ins = (uint32_t)(t1i - t0i);
    uint32_t ck = checksum();
    printf("[m5bench] cfg=%s instret=%u cycle=%u checksum=0x%x\n",
           name, ins, cyc, ck);
    if (ref_checksum == 0u) {
        ref_checksum = ck;
    } else if (ck != ref_checksum) {
        printf("[m5bench] FAIL: cfg=%s checksum mismatch (expected 0x%x)\n",
               name, ref_checksum);
        return -1;
    }
    return 0;
}

int main(void) {
    for (uint32_t k = 0u; k < M * K; k++) {
        g_col[k] = lcg_i8();
    }
    for (uint32_t i = 0u; i < OC * K; i++) {
        g_w[i] = lcg_i8();
    }
    for (uint32_t oc = 0u; oc < OC; oc++) {
        g_bias[oc] = (int32_t)(lcg_i8()) * 64;
        g_m0[oc] = 1073741824 + (int32_t)(oc * 8191);
        g_rshift[oc] = (int32_t)(oc % 24u) + 1u;
    }
    pack_weights_kmajor();

    int rc = 0;
#ifdef M5BENCH_ONLY
    /* Single-config build (M5-A2 per-kernel cache accounting): run exactly
     * one GEMM variant so the emulator's miss/hit/stall stats describe that
     * kernel alone. Startup overhead (init + packing) is included and is
     * identical across geometries. */
    const char *only = M5BENCH_ONLY;
    if (strcmp(only, "naive") == 0) {
        rc = run_cfg("naive", gemm_naive);
    } else if (strcmp(only, "tile") == 0) {
        rc = run_cfg("tile", gemm_tiled);
    } else if (strcmp(only, "pack") == 0) {
        rc = run_cfg("pack", gemm_packed);
    } else if (strcmp(only, "vdot4a") == 0) {
        rc = run_cfg("vdot4a", gemm_vdot4a);
    } else {
        printf("[m5bench] FATAL: unknown M5BENCH_ONLY '%s'\n", only);
        return 1;
    }
#else
    printf("[m5bench] Conv2 GEMM: M=%u K=%u OC=%u iters=%u "
           "(col %uB + w %uB + y %uB working set)\n",
           M, K, OC, BENCH_ITERS,
           (uint32_t)(M * K), (uint32_t)(OC * K), (uint32_t)(OC * M));

    rc = run_cfg("naive", gemm_naive);
    if (rc == 0) rc = run_cfg("tile", gemm_tiled);
    if (rc == 0) rc = run_cfg("pack", gemm_packed);
    if (rc == 0) rc = run_cfg("vdot4a", gemm_vdot4a);
#endif /* M5BENCH_ONLY */

    if (rc != 0) {
        return 1;
    }
    printf("[m5bench] ALL CONFIGS BIT-EXACT (checksum=0x%x)\n", ref_checksum);
    return 0;
}
