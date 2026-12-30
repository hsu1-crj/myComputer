/*
 * guest/apps/infer/cnn.h - INT8 Tiny CNN inference engine (freestanding RV32IM).
 *
 * Implements the model.bin contract defined in common/model_bin.h:
 *   Conv1 (1->16, 3x3, pad=1, K=9->12) + ReLU + MaxPool2D(2x2) -> 14x14x16
 *   Conv2 (16->32, 3x3, pad=1, K=144)  + ReLU + MaxPool2D(2x2) -> 7x7x32
 *   Linear (1568->10)                                          -> 10 logits
 *
 * Zero dynamic heap: all scratch buffers live in a static .bss Arena.
 * Zero 64-bit div/mod: strictly 32-bit shifts/div and 32x32->64 multiply.
 */
#ifndef GUEST_APPS_INFER_CNN_H
#define GUEST_APPS_INFER_CNN_H

#include <stdint.h>

#include "model_bin.h"

#define CNN_INPUT_H      28u
#define CNN_INPUT_W      28u
#define CNN_INPUT_SIZE   (CNN_INPUT_H * CNN_INPUT_W)
#define CNN_NUM_CLASSES  10u

/* M5-A1 GEMM inner-kernel variants (all bit-exact against each other):
 *   CNN_KERNEL_SW_BASE : optimized pure-software RV32IM baseline
 *                        (>=4-way loop unroll + weights pre-packed as
 *                        4xint8 little-endian words; no naive triple loop)
 *   CNN_KERNEL_VDOT4   : custom-0 .insn r 0x0B,0,0x00 + external add
 *   CNN_KERNEL_VDOT4A  : custom-0 .insn r 0x0B,1,0x00 destructive accumulate
 * Default is CNN_KERNEL_SW_BASE, so infer.elf behaviour is unchanged. */
typedef enum {
    CNN_KERNEL_SW_BASE = 0,
    CNN_KERNEL_VDOT4   = 1,
    CNN_KERNEL_VDOT4A  = 2,
    CNN_KERNEL_COUNT   = 3
} cnn_kernel_t;

typedef struct {
    int8_t   logits[CNN_NUM_CLASSES];
    uint16_t probs_permille[CNN_NUM_CLASSES]; /* 0..1000 */
    uint8_t  pred;                            /* argmax 0..9 */
    uint16_t conf_permille;                   /* probs_permille[pred] */
    uint32_t layer_hash[MODEL_NUM_LAYERS];    /* FNV-1a 32-bit of layer output */
    uint32_t layer_instret[MODEL_NUM_LAYERS]; /* retired instructions per layer */
    uint32_t total_instret;                   /* sum of layer_instret */
} CnnResult;

/* Validate model.bin header, layer descriptors, alignment, and bounds.
 * Returns 0 on success, negative error code on failure. */
int cnn_validate(const void *model_ptr, uint32_t model_size);

/* Select the GEMM inner-kernel variant used by cnn_infer() (default SW_BASE). */
void cnn_set_kernel(cnn_kernel_t k);
cnn_kernel_t cnn_get_kernel(void);
const char *cnn_kernel_name(cnn_kernel_t k);

/* Execute INT8 Tiny CNN forward pass on a 28x28 uint8_t grayscale image.
 * Caller must have validated model_ptr with cnn_validate().
 * Returns 0 on success, negative on invalid arguments. */
int cnn_infer(const void *model_ptr, const uint8_t *img_28x28, CnnResult *out);

#endif /* GUEST_APPS_INFER_CNN_H */
