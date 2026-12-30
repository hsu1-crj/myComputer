/*
 * guest/apps/infer/cnn.c - Zero-heap INT8 Tiny CNN inference engine.
 *
 * Bit-exact with common/model_bin.h and tools/ref_infer.py:
 *   - Input quantization : int8_t = (int8_t)((int32_t)px - 128)
 *   - Layout             : HWC throughout, K padded to 4-byte multiple
 *   - Conv2D             : im2col (zp_in padding) + GEMM + requantize + Pool2x2
 *   - Linear             : GEMM (M=1) + requantize
 *   - Output             : argmax + 256-entry LUT Softmax in permille (0..1000)
 */
#include "cnn.h"

#include <stddef.h>

#include "libc.h"
#include "syscall.h"

/* Static .bss Arena (zero heap, 4-byte aligned for -mstrict-align / vdot4) */
#define CNN_IM2COL_CAP (14u * 14u * 144u) /* 28,224 bytes */
#define CNN_ACT_CAP    (28u * 28u * 16u)  /* 12,544 bytes */

static _Alignas(4) int8_t g_im2col_buf[CNN_IM2COL_CAP];
static _Alignas(4) int8_t g_act_a[CNN_ACT_CAP];
static _Alignas(4) int8_t g_act_b[CNN_ACT_CAP];

static inline int8_t requantize_i32_to_i8(int32_t acc, int32_t m0,
                                          int32_t rshift, int32_t zp_out,
                                          int32_t qmin) {
    int64_t prod = (int64_t)acc * (int64_t)m0;
    int32_t ab_x2_hi = (int32_t)((prod + (1LL << 30)) >> 31);
    int32_t scaled;
    if (rshift == 0) {
        scaled = ab_x2_hi;
    } else {
        int32_t nudge = (1 << (rshift - 1)) - (ab_x2_hi < 0 ? 1 : 0);
        scaled = (ab_x2_hi + nudge) >> rshift;
    }
    int32_t res = scaled + zp_out;
    if (res < qmin) {
        res = qmin;
    }
    if (res > 127) {
        res = 127;
    }
    return (int8_t)res;
}

static uint32_t fnv1a_32(const void *data, uint32_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0u; i < len; i++) {
        h ^= (uint32_t)p[i];
        h *= 16777619u;
    }
    return h;
}

static int check_slice(uint32_t total, uint32_t off, uint32_t len) {
    if ((off & 3u) != 0u) {
        return 0;
    }
    if (off > total) {
        return 0;
    }
    if (len > total - off) {
        return 0;
    }
    return 1;
}

int cnn_validate(const void *model_ptr, uint32_t model_size) {
    if (model_ptr == NULL || ((uintptr_t)model_ptr & 3u) != 0u) {
        return -1;
    }
    if (model_size < sizeof(model_header_t)) {
        return -2;
    }

    const uint8_t *base = (const uint8_t *)model_ptr;
    const model_header_t *hdr = (const model_header_t *)model_ptr;

    if (hdr->magic != MODEL_BIN_MAGIC || hdr->version != MODEL_BIN_VERSION) {
        return -3;
    }
    if (hdr->num_layers != MODEL_NUM_LAYERS) {
        return -4;
    }
    if (hdr->input_h != CNN_INPUT_H || hdr->input_w != CNN_INPUT_W ||
        hdr->input_c != 1u || hdr->num_classes != CNN_NUM_CLASSES) {
        return -5;
    }

    uint32_t min_meta = (uint32_t)sizeof(model_header_t) +
                        MODEL_NUM_LAYERS * (uint32_t)sizeof(model_layer_desc_t);
    if (hdr->total_size < min_meta || hdr->total_size > model_size) {
        return -6;
    }
    if (!check_slice(hdr->total_size, hdr->softmax_lut_off,
                     256u * (uint32_t)sizeof(uint16_t))) {
        return -7;
    }

    const model_layer_desc_t *layers =
        (const model_layer_desc_t *)(base + sizeof(model_header_t));

    uint32_t cur_h = hdr->input_h;
    uint32_t cur_w = hdr->input_w;
    uint32_t cur_c = hdr->input_c;

    for (uint32_t i = 0u; i < MODEL_NUM_LAYERS; i++) {
        const model_layer_desc_t *l = &layers[i];

        if (l->out_c == 0u || l->in_c == 0u) {
            return -10;
        }
        if (l->k_pad < l->k_real || (l->k_pad & 3u) != 0u) {
            return -11;
        }
        if (l->out_c > (hdr->total_size / 4u)) {
            return -12;
        }
        if (l->k_pad > (hdr->total_size / l->out_c)) {
            return -13;
        }

        uint32_t w_bytes = l->out_c * l->k_pad;
        uint32_t v_bytes = l->out_c * 4u;
        if (!check_slice(hdr->total_size, l->weights_off, w_bytes) ||
            !check_slice(hdr->total_size, l->bias_off, v_bytes) ||
            !check_slice(hdr->total_size, l->m0_off, v_bytes) ||
            !check_slice(hdr->total_size, l->rshift_off, v_bytes)) {
            return -14;
        }

        const int32_t *rshifts = (const int32_t *)(base + l->rshift_off);
        for (uint32_t oc = 0u; oc < l->out_c; oc++) {
            if (rshifts[oc] < 0 || rshifts[oc] > 30) {
                return -15;
            }
        }

        if (l->type == MODEL_LAYER_CONV2D) {
            if (l->in_h != cur_h || l->in_w != cur_w || l->in_c != cur_c) {
                return -16;
            }
            if (l->kernel_h == 0u || l->kernel_w == 0u) {
                return -17;
            }
            if (l->in_h + 2u * l->pad < l->kernel_h ||
                l->in_w + 2u * l->pad < l->kernel_w) {
                return -18;
            }
            uint32_t out_h = l->in_h + 2u * l->pad - l->kernel_h + 1u;
            uint32_t out_w = l->in_w + 2u * l->pad - l->kernel_w + 1u;
            if (l->k_real != l->kernel_h * l->kernel_w * l->in_c) {
                return -19;
            }
            uint32_t m = out_h * out_w;
            if (m > CNN_IM2COL_CAP / l->k_pad) {
                return -20;
            }
            if (m > CNN_ACT_CAP / l->out_c) {
                return -21;
            }
            if ((l->flags & MODEL_FLAG_POOL2X2) != 0u) {
                if ((out_h & 1u) != 0u || (out_w & 1u) != 0u) {
                    return -22;
                }
                cur_h = out_h / 2u;
                cur_w = out_w / 2u;
            } else {
                cur_h = out_h;
                cur_w = out_w;
            }
            cur_c = l->out_c;
        } else if (l->type == MODEL_LAYER_LINEAR) {
            uint32_t flat_in = cur_h * cur_w * cur_c;
            if (l->in_c != flat_in || l->k_real != flat_in) {
                return -23;
            }
            if (l->out_c > CNN_ACT_CAP) {
                return -24;
            }
            cur_h = 1u;
            cur_w = 1u;
            cur_c = l->out_c;
        } else {
            return -25;
        }
    }

    if (cur_h != 1u || cur_w != 1u || cur_c != CNN_NUM_CLASSES) {
        return -26;
    }

    return 0;
}

/* HWC im2col with zp_in boundary padding and zero-padding for [k_real, k_pad). */
static void im2col_i8(const int8_t *in, int8_t *col,
                      const model_layer_desc_t *l,
                      uint32_t out_h, uint32_t out_w) {
    const uint32_t in_h = l->in_h;
    const uint32_t in_w = l->in_w;
    const uint32_t in_c = l->in_c;
    const uint32_t kh_max = l->kernel_h;
    const uint32_t kw_max = l->kernel_w;
    const int32_t pad = (int32_t)l->pad;
    const uint32_t k_pad_rem = l->k_pad - l->k_real;
    const int8_t zp_in = (int8_t)l->zp_in;

    int8_t *dst = col;
    for (uint32_t oh = 0u; oh < out_h; oh++) {
        for (uint32_t ow = 0u; ow < out_w; ow++) {
            for (uint32_t kh = 0u; kh < kh_max; kh++) {
                int32_t ih = (int32_t)oh + (int32_t)kh - pad;
                for (uint32_t kw = 0u; kw < kw_max; kw++) {
                    int32_t iw = (int32_t)ow + (int32_t)kw - pad;
                    if (ih < 0 || ih >= (int32_t)in_h ||
                        iw < 0 || iw >= (int32_t)in_w) {
                        for (uint32_t ic = 0u; ic < in_c; ic++) {
                            *dst++ = zp_in;
                        }
                    } else {
                        const int8_t *src =
                            in + (((uint32_t)ih * in_w + (uint32_t)iw) * in_c);
                        for (uint32_t ic = 0u; ic < in_c; ic++) {
                            *dst++ = src[ic];
                        }
                    }
                }
            }
            for (uint32_t p = 0u; p < k_pad_rem; p++) {
                *dst++ = 0;
            }
        }
    }
}

/* INT8 GEMM (A[M, K_pad] x W[OC, K_pad]^T) + folded bias + requantize. */
static void gemm_i8(const int8_t *a, const int8_t *w,
                    const int32_t *bias, const int32_t *m0,
                    const int32_t *rshift, int8_t *out,
                    uint32_t m, uint32_t oc_count, uint32_t k_pad,
                    int32_t zp_out, int32_t qmin) {
    for (uint32_t row = 0u; row < m; row++) {
        const int8_t *a_row = a + row * k_pad;
        int8_t *y_row = out + row * oc_count;
        for (uint32_t oc = 0u; oc < oc_count; oc++) {
            const int8_t *w_row = w + oc * k_pad;
            int32_t acc = bias[oc];
            for (uint32_t k = 0u; k < k_pad; k += 4u) {
                acc += (int32_t)a_row[k + 0u] * (int32_t)w_row[k + 0u] +
                       (int32_t)a_row[k + 1u] * (int32_t)w_row[k + 1u] +
                       (int32_t)a_row[k + 2u] * (int32_t)w_row[k + 2u] +
                       (int32_t)a_row[k + 3u] * (int32_t)w_row[k + 3u];
            }
            y_row[oc] = requantize_i32_to_i8(acc, m0[oc], rshift[oc], zp_out, qmin);
        }
    }
}

/* 2x2 stride-2 MaxPool2D over HWC int8 tensor. */
static void maxpool2d_i8(const int8_t *in, int8_t *out,
                         uint32_t h, uint32_t w, uint32_t c) {
    const uint32_t out_h = h / 2u;
    const uint32_t out_w = w / 2u;
    for (uint32_t oh = 0u; oh < out_h; oh++) {
        const uint32_t ih = oh * 2u;
        for (uint32_t ow = 0u; ow < out_w; ow++) {
            const uint32_t iw = ow * 2u;
            const int8_t *p00 = in + (ih * w + iw) * c;
            const int8_t *p01 = p00 + c;
            const int8_t *p10 = in + ((ih + 1u) * w + iw) * c;
            const int8_t *p11 = p10 + c;
            int8_t *dst = out + (oh * out_w + ow) * c;
            for (uint32_t ch = 0u; ch < c; ch++) {
                int8_t v = p00[ch];
                if (p01[ch] > v) v = p01[ch];
                if (p10[ch] > v) v = p10[ch];
                if (p11[ch] > v) v = p11[ch];
                dst[ch] = v;
            }
        }
    }
}

int cnn_infer(const void *model_ptr, const uint8_t *img_28x28, CnnResult *out) {
    if (model_ptr == NULL || img_28x28 == NULL || out == NULL) {
        return -1;
    }

    const uint8_t *base = (const uint8_t *)model_ptr;
    const model_header_t *hdr = (const model_header_t *)model_ptr;
    const model_layer_desc_t *layers =
        (const model_layer_desc_t *)(base + sizeof(model_header_t));

    /* Quantize uint8 [0..255] -> int8 [-128..127] into g_act_a */
    for (uint32_t i = 0u; i < CNN_INPUT_SIZE; i++) {
        g_act_a[i] = (int8_t)((int32_t)img_28x28[i] - 128);
    }

    int8_t *cur_in = g_act_a;
    int8_t *cur_out = g_act_b;
    uint32_t total_instret = 0u;

    for (uint32_t i = 0u; i < MODEL_NUM_LAYERS; i++) {
        const model_layer_desc_t *l = &layers[i];
        const int8_t  *weights = (const int8_t  *)(base + l->weights_off);
        const int32_t *bias    = (const int32_t *)(base + l->bias_off);
        const int32_t *m0      = (const int32_t *)(base + l->m0_off);
        const int32_t *rshift  = (const int32_t *)(base + l->rshift_off);

        int32_t qmin = ((l->flags & MODEL_FLAG_RELU) != 0u && l->zp_out > -128)
                           ? l->zp_out
                           : -128;

        perf_counters_t p0, p1;
        (void)sys_get_perf(&p0);

        uint32_t out_bytes = 0u;
        if (l->type == MODEL_LAYER_CONV2D) {
            uint32_t out_h = l->in_h + 2u * l->pad - l->kernel_h + 1u;
            uint32_t out_w = l->in_w + 2u * l->pad - l->kernel_w + 1u;

            im2col_i8(cur_in, g_im2col_buf, l, out_h, out_w);
            gemm_i8(g_im2col_buf, weights, bias, m0, rshift, cur_out,
                    out_h * out_w, l->out_c, l->k_pad, l->zp_out, qmin);

            if ((l->flags & MODEL_FLAG_POOL2X2) != 0u) {
                /* Pool from cur_out back into cur_in */
                maxpool2d_i8(cur_out, cur_in, out_h, out_w, l->out_c);
                out_bytes = (out_h / 2u) * (out_w / 2u) * l->out_c;
            } else {
                out_bytes = out_h * out_w * l->out_c;
                int8_t *tmp = cur_in;
                cur_in = cur_out;
                cur_out = tmp;
            }
        } else {
            /* MODEL_LAYER_LINEAR: M = 1 */
            gemm_i8(cur_in, weights, bias, m0, rshift, cur_out,
                    1u, l->out_c, l->k_pad, l->zp_out, qmin);
            out_bytes = l->out_c;
            int8_t *tmp = cur_in;
            cur_in = cur_out;
            cur_out = tmp;
        }

        (void)sys_get_perf(&p1);
        uint32_t dt = (uint32_t)(p1.instret - p0.instret);
        out->layer_instret[i] = dt;
        total_instret += dt;
        out->layer_hash[i] = fnv1a_32(cur_in, out_bytes);
    }

    out->total_instret = total_instret;

    /* Copy logits and compute argmax */
    int8_t max_logit = cur_in[0];
    uint8_t best_cls = 0u;
    for (uint32_t c = 0u; c < CNN_NUM_CLASSES; c++) {
        out->logits[c] = cur_in[c];
        if (cur_in[c] > max_logit) {
            max_logit = cur_in[c];
            best_cls = (uint8_t)c;
        }
    }
    out->pred = best_cls;

    /* 256-entry LUT Softmax in permille (0..1000), strictly 32-bit division */
    const uint16_t *lut = (const uint16_t *)(base + hdr->softmax_lut_off);
    uint32_t weights_u32[CNN_NUM_CLASSES];
    uint32_t sum = 0u;
    for (uint32_t c = 0u; c < CNN_NUM_CLASSES; c++) {
        uint32_t delta = (uint32_t)((int32_t)max_logit - (int32_t)out->logits[c]);
        if (delta > 255u) {
            delta = 255u;
        }
        weights_u32[c] = (uint32_t)lut[delta];
        sum += weights_u32[c];
    }
    for (uint32_t c = 0u; c < CNN_NUM_CLASSES; c++) {
        out->probs_permille[c] =
            (sum > 0u) ? (uint16_t)((weights_u32[c] * 1000u) / sum) : 0u;
    }
    out->conf_permille = out->probs_permille[best_cls];

    return 0;
}
