/*
 * model_bin.h - Binary formats for model.bin (INT8 Tiny CNN) and
 *               mnist_samples.bin (independent MNIST test dataset).
 *
 * Shared by tools/export_model.py, tools/ref_infer.py, and guest/apps/infer/.
 * Pure C11, freestanding-safe, 4-byte aligned throughout (-mstrict-align).
 *
 * Architecture (docs/PROJECT_PLAN.md §4.6, HWC activation layout):
 *   Input  : 28x28x1 int8 (px - 128, zp_in = -128)
 *   Conv1  : 1 -> 16, 3x3, stride=1, pad=1 (zp_in pad), K=9 -> K_pad=12
 *            + fused ReLU + MaxPool2D(2x2) -> 14x14x16
 *   Conv2  : 16 -> 32, 3x3, stride=1, pad=1 (zp_in pad), K=144 -> K_pad=144
 *            + fused ReLU + MaxPool2D(2x2) -> 7x7x32
 *   Linear : 1568 -> 10, K=1568 -> K_pad=1568 -> 10 int8 logits
 *
 * Weight layout:
 *   Conv layers : W[oc][kh][kw][ic] flattened to [OC, K_pad], zero-padded for
 *                 k in [K, K_pad) so every row is 4-byte aligned (vdot4-ready).
 *   Linear layer: W[oc][h][w][c] (matching HWC Pool2 output) -> [10, 1568].
 *
 * Offline zero-point folding:
 *   bias_folded[oc] = bias_q[oc] - zp_in * sum_{k=0..K-1}(W[oc, k])
 *
 * Bit-exact requantization (zero 64-bit div/mod or variable 64-bit shift):
 *   prod     = (int64_t)acc * (int64_t)m0               (mul + mulh)
 *   ab_x2_hi = (int32_t)((prod + (1LL << 30)) >> 31)    (const shift 31)
 *   scaled   = round_div_pot(ab_x2_hi, rshift)          (32-bit shift, rshift 0..30)
 *   out      = clamp(scaled + zp_out, qmin, 127)
 *   where qmin = (fused_relu && zp_out > -128) ? zp_out : -128
 */
#ifndef COMMON_MODEL_BIN_H
#define COMMON_MODEL_BIN_H

#include <stdint.h>

/* ---- model.bin ---- */
#define MODEL_BIN_MAGIC     0x314E4E43u /* little-endian "CNN1" */
#define MODEL_BIN_VERSION   1u
#define MODEL_NUM_LAYERS    3u          /* Conv1, Conv2, Linear */

#define MODEL_LAYER_CONV2D  1u
#define MODEL_LAYER_LINEAR  2u

#define MODEL_FLAG_RELU     (1u << 0)   /* Fuse ReLU (clamp min = zp_out) */
#define MODEL_FLAG_POOL2X2  (1u << 1)   /* Follow with 2x2 stride-2 MaxPool */

typedef struct {
    uint32_t magic;            /* MODEL_BIN_MAGIC */
    uint32_t version;          /* MODEL_BIN_VERSION (1) */
    uint32_t num_layers;       /* 3 */
    uint32_t input_h;          /* 28 */
    uint32_t input_w;          /* 28 */
    uint32_t input_c;          /* 1 */
    int32_t  input_zp;         /* -128 */
    uint32_t num_classes;      /* 10 */
    uint32_t total_size;       /* Total model.bin size in bytes */
    uint32_t softmax_lut_off;  /* Offset to uint16_t[256] exp LUT (4B aligned) */
} model_header_t;              /* 40 bytes */

typedef struct {
    uint32_t type;             /* MODEL_LAYER_CONV2D or MODEL_LAYER_LINEAR */
    uint32_t flags;            /* MODEL_FLAG_RELU | MODEL_FLAG_POOL2X2 */
    uint32_t in_h;             /* Input height (1 for linear) */
    uint32_t in_w;             /* Input width  (1 for linear) */
    uint32_t in_c;             /* Input channels (1568 for linear) */
    uint32_t out_c;            /* Output channels */
    uint32_t kernel_h;         /* 3 for conv, 1 for linear */
    uint32_t kernel_w;         /* 3 for conv, 1 for linear */
    uint32_t pad;              /* 1 for conv, 0 for linear */
    uint32_t k_real;           /* Real dot-product width (9, 144, 1568) */
    uint32_t k_pad;            /* 4-byte aligned width (12, 144, 1568) */
    int32_t  zp_in;            /* Input activation zero-point */
    int32_t  zp_out;           /* Output activation zero-point */
    uint32_t weights_off;      /* Offset to int8_t[out_c * k_pad] (4B aligned) */
    uint32_t bias_off;         /* Offset to int32_t[out_c] folded bias (4B aligned) */
    uint32_t m0_off;           /* Offset to int32_t[out_c] M0 multipliers (4B aligned) */
    uint32_t rshift_off;       /* Offset to int32_t[out_c] right shifts 0..30 (4B aligned) */
} model_layer_desc_t;          /* 68 bytes */

_Static_assert(sizeof(model_header_t) == 40, "model_header_t must be 40 bytes");
_Static_assert(sizeof(model_layer_desc_t) == 68, "model_layer_desc_t must be 68 bytes");

/*
 * Softmax LUT convention (stored at header.softmax_lut_off):
 *   256 entries of uint16_t (512 bytes total), indexed by delta = (max_logit - logit)
 *   in [0, 255]. Entry[0] = 65535 (exp(0) = 1.0), Entry[d] = round(65535 * exp(-d * S_out)).
 *   Probability in permille (0..1000) for class c = (lut[max - logit[c]] * 1000) / sum_lut.
 *   Note: max sum_lut <= 10 * 65535 = 655350, and 65535 * 1000 = 65,535,000 < 2^31,
 *   so 32-bit unsigned division is completely overflow-free and needs zero 64-bit div!
 */

/* ---- mnist_samples.bin ---- */
#define MNIST_SAMPLES_MAGIC   0x54534E4Du /* little-endian "MNST" */
#define MNIST_SAMPLES_VERSION 1u

typedef struct {
    uint32_t magic;            /* MNIST_SAMPLES_MAGIC */
    uint32_t version;          /* MNIST_SAMPLES_VERSION (1) */
    uint32_t count;            /* Number of test samples (e.g. 100) */
    uint32_t height;           /* 28 */
    uint32_t width;            /* 28 */
    uint32_t labels_off;       /* Offset to uint8_t[count] labels (4B aligned) */
    uint32_t pixels_off;       /* Offset to uint8_t[count * height * width] raw [0..255] (4B aligned) */
} mnist_samples_header_t;      /* 28 bytes */

_Static_assert(sizeof(mnist_samples_header_t) == 28, "mnist_samples_header_t must be 28 bytes");

#endif /* COMMON_MODEL_BIN_H */
