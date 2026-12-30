/*
 * guest/apps/infer/bench_main.c - M5-A1 end-to-end GEMM kernel comparison
 * bench entry (U-mode app under the Micro-OS, no graphical UI).
 *
 * Runs the identical M4 Tiny CNN inference (same im2col dataflow, same
 * model.bin, same input samples) with the three GEMM inner-kernel variants
 * sw_base / vdot4 / vdot4a selected at runtime via cnn_set_kernel(), then:
 *   - bit-exact self-check: every layer output hash + logits of vdot4 /
 *     vdot4a must equal sw_base for every sample (PASS/FAIL on stdout);
 *   - perf: SYS_GET_PERF instret/cycle/loads/stores (deltas) per variant,
 *     per-layer instret breakdown (first sample).
 *
 * Run under the kernel with --custom-ext (vdot encodings are illegal
 * instructions without it):
 *   emu --headless --cpi-model --custom-ext --inject-keys 1,q \
 *       -r build/m5_infer_bench.elf -r build/model.bin \
 *       -r build/mnist_samples.bin build/kernel.elf
 */
#include <stdint.h>

#include "cnn.h"
#include "libc.h"
#include "model_bin.h"
#include "syscall.h"

#define BENCH_SAMPLES 8u

static CnnResult g_results[CNN_KERNEL_COUNT][BENCH_SAMPLES];

static int validate_samples(const void *ptr, uint32_t size,
                            uint32_t *out_count, const uint8_t **out_pixels) {
    if (ptr == NULL || ((uintptr_t)ptr & 3u) != 0u) {
        return -1;
    }
    if (size < sizeof(mnist_samples_header_t)) {
        return -2;
    }
    const mnist_samples_header_t *hdr = (const mnist_samples_header_t *)ptr;
    if (hdr->magic != MNIST_SAMPLES_MAGIC ||
        hdr->version != MNIST_SAMPLES_VERSION) {
        return -3;
    }
    if (hdr->height != CNN_INPUT_H || hdr->width != CNN_INPUT_W ||
        hdr->count == 0u) {
        return -4;
    }
    if (hdr->pixels_off > size || hdr->count > (size - hdr->pixels_off) / CNN_INPUT_SIZE) {
        return -5;
    }
    *out_count = hdr->count;
    *out_pixels = (const uint8_t *)ptr + hdr->pixels_off;
    return 0;
}

int main(void) {
    uint32_t model_addr = 0u;
    uint32_t model_size = 0u;
    uint32_t samples_addr = 0u;
    uint32_t samples_size = 0u;

    if (sys_res_find("model.bin", &model_addr, &model_size) != 0) {
        printf("[m5a1] FATAL: model.bin not found in RomFS\n");
        sys_exit(1);
    }
    if (sys_res_find("mnist_samples.bin", &samples_addr, &samples_size) != 0) {
        printf("[m5a1] FATAL: mnist_samples.bin not found in RomFS\n");
        sys_exit(1);
    }

    const void *model = (const void *)(uintptr_t)model_addr;
    if (cnn_validate(model, model_size) != 0) {
        printf("[m5a1] FATAL: cnn_validate failed\n");
        sys_exit(1);
    }

    uint32_t sample_count = 0u;
    const uint8_t *pixels = NULL;
    if (validate_samples((const void *)(uintptr_t)samples_addr, samples_size,
                         &sample_count, &pixels) != 0) {
        printf("[m5a1] FATAL: mnist_samples.bin validation failed\n");
        sys_exit(1);
    }
    uint32_t n = (sample_count < BENCH_SAMPLES) ? sample_count : BENCH_SAMPLES;

    /* Run all three variants over the same samples, timing each variant. */
    for (uint32_t v = 0u; v < CNN_KERNEL_COUNT; v++) {
        cnn_set_kernel((cnn_kernel_t)v);
        perf_counters_t p0, p1;
        (void)sys_get_perf(&p0);
        for (uint32_t s = 0u; s < n; s++) {
            if (cnn_infer(model, pixels + s * CNN_INPUT_SIZE,
                          &g_results[v][s]) != 0) {
                printf("[m5a1] FATAL: cnn_infer failed (%s sample=%u)\n",
                       cnn_kernel_name((cnn_kernel_t)v), s);
                sys_exit(1);
            }
        }
        (void)sys_get_perf(&p1);

        uint32_t instret = (uint32_t)(p1.instret - p0.instret);
        uint32_t cycle = (uint32_t)(p1.cycle - p0.cycle);
        uint32_t loads = (uint32_t)(p1.loads - p0.loads);
        uint32_t stores = (uint32_t)(p1.stores - p0.stores);
        printf("[m5a1] VARIANT %s samples=%u instret=%u cycle=%u "
               "loads=%u stores=%u layer_instret=%u,%u,%u\n",
               cnn_kernel_name((cnn_kernel_t)v), n, instret, cycle,
               loads, stores,
               g_results[v][0].layer_instret[0],
               g_results[v][0].layer_instret[1],
               g_results[v][0].layer_instret[2]);
    }

    /* Bit-exact check: every layer hash + logits of vdot4 / vdot4a must
     * equal sw_base on every sample. */
    uint32_t mismatches = 0u;
    for (uint32_t v = 1u; v < CNN_KERNEL_COUNT; v++) {
        for (uint32_t s = 0u; s < n; s++) {
            const CnnResult *base = &g_results[0][s];
            const CnnResult *cur = &g_results[v][s];
            int same = 1;
            for (uint32_t l = 0u; l < MODEL_NUM_LAYERS; l++) {
                if (base->layer_hash[l] != cur->layer_hash[l]) {
                    same = 0;
                }
            }
            for (uint32_t c = 0u; c < CNN_NUM_CLASSES; c++) {
                if (base->logits[c] != cur->logits[c]) {
                    same = 0;
                }
            }
            if (same == 0) {
                mismatches++;
                printf("[m5a1] MISMATCH %s sample=%u hashes=%08x,%08x,%08x "
                       "vs %08x,%08x,%08x\n",
                       cnn_kernel_name((cnn_kernel_t)v), s,
                       cur->layer_hash[0], cur->layer_hash[1],
                       cur->layer_hash[2],
                       base->layer_hash[0], base->layer_hash[1],
                       base->layer_hash[2]);
            }
        }
    }

    if (mismatches == 0u) {
        printf("[m5a1] BITEXACT PASS (%u variants x %u samples, "
               "all layer outputs identical)\n", CNN_KERNEL_COUNT - 1u, n);
    } else {
        printf("[m5a1] BITEXACT FAIL (%u mismatches)\n", mismatches);
        sys_exit(1);
    }
    return 0;
}
