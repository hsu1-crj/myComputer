/*
 * guest/apps/infer/main.c - M4 INT8 Tiny CNN Interactive Inference App.
 *
 * U-mode application linked at USER_RAM_BASE (0x8040_0000):
 *   - Zero-copy RomFS resources: "model.bin" and "mnist_samples.bin"
 *   - Dual-mode 960x540 graphical UI (Sample mode & Mouse Draw mode)
 *   - Batch verification hotkey ('b') logging bit-exact layer hashes to UART
 *   - Never spins sys_fb_flush() in the idle loop
 */
#include <stddef.h>
#include <stdint.h>

#include "cnn.h"
#include "gfx.h"
#include "libc.h"
#include "mmio.h"
#include "model_bin.h"
#include "syscall.h"

#define MODE_SAMPLE 0
#define MODE_DRAW   1

#define CANVAS_X    72
#define CANVAS_Y    108
#define CANVAS_SIZE 224
#define BRUSH_RAD   9

/* Static .bss buffers (zero heap) */
static uint8_t g_canvas[CANVAS_SIZE * CANVAS_SIZE];
static uint8_t g_draw_img28[CNN_INPUT_SIZE];
static uint8_t g_tmp28[CNN_INPUT_SIZE];
static uint8_t g_centered28[CNN_INPUT_SIZE];

/* RomFS resource pointers */
static const void *g_model_ptr = NULL;
static uint32_t g_model_size = 0u;

static const uint8_t *g_sample_labels = NULL;
static const uint8_t *g_sample_pixels = NULL;
static uint32_t g_sample_count = 0u;

/* App state */
static int g_mode = MODE_SAMPLE;
static uint32_t g_sample_idx = 0u;
static int g_has_result = 0;
static CnnResult g_result;

static int g_batch_done = 0;
static uint32_t g_batch_correct = 0u;
static uint32_t g_batch_total = 0u;

static int validate_samples(const void *ptr, uint32_t size) {
    if (ptr == NULL || ((uintptr_t)ptr & 3u) != 0u) {
        return -1;
    }
    if (size < sizeof(mnist_samples_header_t)) {
        return -2;
    }
    const mnist_samples_header_t *hdr = (const mnist_samples_header_t *)ptr;
    if (hdr->magic != MNIST_SAMPLES_MAGIC || hdr->version != MNIST_SAMPLES_VERSION) {
        return -3;
    }
    if (hdr->height != CNN_INPUT_H || hdr->width != CNN_INPUT_W || hdr->count == 0u) {
        return -4;
    }
    if (hdr->labels_off > size || hdr->count > size - hdr->labels_off) {
        return -5;
    }
    if (hdr->count > (size / CNN_INPUT_SIZE)) {
        return -6;
    }
    uint32_t pix_bytes = hdr->count * CNN_INPUT_SIZE;
    if (hdr->pixels_off > size || pix_bytes > size - hdr->pixels_off) {
        return -7;
    }
    const uint8_t *base = (const uint8_t *)ptr;
    g_sample_count = hdr->count;
    g_sample_labels = base + hdr->labels_off;
    g_sample_pixels = base + hdr->pixels_off;
    return 0;
}

static const uint8_t *get_sample_pixels(uint32_t idx) {
    return g_sample_pixels + idx * CNN_INPUT_SIZE;
}

static void run_sample_infer(uint32_t idx) {
    if (g_sample_count == 0u || idx >= g_sample_count) {
        g_has_result = 0;
        return;
    }
    if (cnn_infer(g_model_ptr, get_sample_pixels(idx), &g_result) == 0) {
        g_has_result = 1;
    } else {
        g_has_result = 0;
    }
}

/*
 * Preprocess 224x224 mouse canvas to MNIST-like 28x28 grayscale image:
 *   1. Bounding-box crop (pixels > 16)
 *   2. Aspect-preserving area-averaged scale to fit 20x20
 *   3. Center-of-mass centering in 28x28
 *   4. 3x3 box blur + peak normalization
 * Strictly 32-bit integer arithmetic.
 * Returns 1 if non-empty, 0 if blank.
 */
static int preprocess_canvas_224_to_28(const uint8_t *canvas, uint8_t *out28) {
    int min_x = CANVAS_SIZE;
    int min_y = CANVAS_SIZE;
    int max_x = -1;
    int max_y = -1;

    for (int y = 0; y < CANVAS_SIZE; y++) {
        const uint8_t *row = canvas + (uint32_t)y * CANVAS_SIZE;
        for (int x = 0; x < CANVAS_SIZE; x++) {
            if (row[x] > 16u) {
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
        }
    }

    if (max_x < min_x || max_y < min_y) {
        memset(out28, 0, CNN_INPUT_SIZE);
        return 0;
    }

    uint32_t bw = (uint32_t)(max_x - min_x + 1);
    uint32_t bh = (uint32_t)(max_y - min_y + 1);
    uint32_t side = (bw > bh) ? bw : bh;

    uint32_t dst_w = (bw * 20u + side / 2u) / side;
    uint32_t dst_h = (bh * 20u + side / 2u) / side;
    if (dst_w < 1u) dst_w = 1u;
    if (dst_w > 20u) dst_w = 20u;
    if (dst_h < 1u) dst_h = 1u;
    if (dst_h > 20u) dst_h = 20u;

    uint32_t ox = 4u + (20u - dst_w) / 2u;
    uint32_t oy = 4u + (20u - dst_h) / 2u;

    memset(g_tmp28, 0, CNN_INPUT_SIZE);
    for (uint32_t dy = 0u; dy < dst_h; dy++) {
        uint32_t sy0 = (uint32_t)min_y + (dy * bh) / dst_h;
        uint32_t sy1 = (uint32_t)min_y + ((dy + 1u) * bh) / dst_h;
        if (sy1 <= sy0) sy1 = sy0 + 1u;
        if (sy1 > (uint32_t)max_y + 1u) sy1 = (uint32_t)max_y + 1u;
        for (uint32_t dx = 0u; dx < dst_w; dx++) {
            uint32_t sx0 = (uint32_t)min_x + (dx * bw) / dst_w;
            uint32_t sx1 = (uint32_t)min_x + ((dx + 1u) * bw) / dst_w;
            if (sx1 <= sx0) sx1 = sx0 + 1u;
            if (sx1 > (uint32_t)max_x + 1u) sx1 = (uint32_t)max_x + 1u;

            uint32_t sum = 0u;
            uint32_t cnt = 0u;
            for (uint32_t sy = sy0; sy < sy1; sy++) {
                const uint8_t *srow = canvas + sy * CANVAS_SIZE;
                for (uint32_t sx = sx0; sx < sx1; sx++) {
                    sum += (uint32_t)srow[sx];
                    cnt++;
                }
            }
            g_tmp28[(oy + dy) * 28u + (ox + dx)] = (cnt > 0u) ? (uint8_t)(sum / cnt) : 0u;
        }
    }

    /* Center-of-mass centering in 28x28 */
    uint32_t sum_w = 0u;
    uint32_t sum_x = 0u;
    uint32_t sum_y = 0u;
    for (uint32_t y = 0u; y < 28u; y++) {
        for (uint32_t x = 0u; x < 28u; x++) {
            uint32_t v = (uint32_t)g_tmp28[y * 28u + x];
            sum_w += v;
            sum_x += x * v;
            sum_y += y * v;
        }
    }

    int32_t shift_x = 0;
    int32_t shift_y = 0;
    if (sum_w > 0u) {
        int32_t com_x = (int32_t)((sum_x + sum_w / 2u) / sum_w);
        int32_t com_y = (int32_t)((sum_y + sum_w / 2u) / sum_w);
        shift_x = 14 - com_x;
        shift_y = 14 - com_y;
    }

    memset(g_centered28, 0, CNN_INPUT_SIZE);
    for (int32_t y = 0; y < 28; y++) {
        int32_t sy = y - shift_y;
        if (sy < 0 || sy >= 28) continue;
        for (int32_t x = 0; x < 28; x++) {
            int32_t sx = x - shift_x;
            if (sx < 0 || sx >= 28) continue;
            g_centered28[(uint32_t)y * 28u + (uint32_t)x] =
                g_tmp28[(uint32_t)sy * 28u + (uint32_t)sx];
        }
    }

    /* 3x3 box blur + peak normalization */
    uint32_t peak = 0u;
    for (int32_t y = 0; y < 28; y++) {
        for (int32_t x = 0; x < 28; x++) {
            uint32_t acc = 0u;
            for (int32_t ky = -1; ky <= 1; ky++) {
                int32_t ny = y + ky;
                if (ny < 0 || ny >= 28) continue;
                for (int32_t kx = -1; kx <= 1; kx++) {
                    int32_t nx = x + kx;
                    if (nx < 0 || nx >= 28) continue;
                    acc += (uint32_t)g_centered28[(uint32_t)ny * 28u + (uint32_t)nx];
                }
            }
            uint32_t v = (acc + 4u) / 9u;
            if (v > 255u) v = 255u;
            out28[(uint32_t)y * 28u + (uint32_t)x] = (uint8_t)v;
            if (v > peak) peak = v;
        }
    }

    if (peak > 0u && peak < 255u) {
        for (uint32_t i = 0u; i < CNN_INPUT_SIZE; i++) {
            uint32_t v = ((uint32_t)out28[i] * 255u) / peak;
            if (v > 255u) v = 255u;
            out28[i] = (uint8_t)v;
        }
    }

    return 1;
}

static void run_draw_infer(void) {
    if (preprocess_canvas_224_to_28(g_canvas, g_draw_img28)) {
        if (cnn_infer(g_model_ptr, g_draw_img28, &g_result) == 0) {
            g_has_result = 1;
        } else {
            g_has_result = 0;
        }
    } else {
        g_has_result = 0;
    }
}

/* Paint a circular brush stamp at (cx, cy) in canvas coords; returns 1 if changed. */
static int stamp_brush(int cx, int cy) {
    int changed = 0;
    volatile uint32_t *fb = gfx_fb();
    const int r2 = BRUSH_RAD * BRUSH_RAD;

    int y0 = cy - BRUSH_RAD;
    int y1 = cy + BRUSH_RAD;
    int x0 = cx - BRUSH_RAD;
    int x1 = cx + BRUSH_RAD;
    if (y0 < 0) y0 = 0;
    if (y1 >= CANVAS_SIZE) y1 = CANVAS_SIZE - 1;
    if (x0 < 0) x0 = 0;
    if (x1 >= CANVAS_SIZE) x1 = CANVAS_SIZE - 1;

    for (int y = y0; y <= y1; y++) {
        int dy = y - cy;
        uint8_t *crow = g_canvas + (uint32_t)y * CANVAS_SIZE;
        volatile uint32_t *fbrow = fb + (uint32_t)(CANVAS_Y + y) * GFX_W + CANVAS_X;
        for (int x = x0; x <= x1; x++) {
            int dx = x - cx;
            if (dx * dx + dy * dy <= r2) {
                if (crow[x] != 255u) {
                    crow[x] = 255u;
                    fbrow[x] = GFX_WHITE;
                    changed = 1;
                }
            }
        }
    }
    return changed;
}

static int draw_stroke(int x0, int y0, int x1, int y1) {
    int dx = x1 - x0;
    int dy = y1 - y0;
    int adx = dx < 0 ? -dx : dx;
    int ady = dy < 0 ? -dy : dy;
    int steps = (adx > ady) ? adx : ady;
    if (steps == 0) {
        return stamp_brush(x1, y1);
    }
    int changed = 0;
    for (int i = 0; i <= steps; i++) {
        int x = x0 + (dx * i) / steps;
        int y = y0 + (dy * i) / steps;
        changed |= stamp_brush(x, y);
    }
    return changed;
}

static void draw_image_scaled(int x0, int y0, const uint8_t *img28, int scale) {
    volatile uint32_t *fb = gfx_fb();
    for (int py = 0; py < 28; py++) {
        const uint8_t *srow = img28 + (uint32_t)py * 28u;
        for (int px = 0; px < 28; px++) {
            uint8_t v = srow[px];
            uint32_t col = GFX_RGB(v, v, v);
            int sy_base = y0 + py * scale;
            int sx_base = x0 + px * scale;
            for (int dy = 0; dy < scale; dy++) {
                volatile uint32_t *dst = fb + (uint32_t)(sy_base + dy) * GFX_W + sx_base;
                for (int dx = 0; dx < scale; dx++) {
                    dst[dx] = col;
                }
            }
        }
    }
}

static void draw_canvas_224(int x0, int y0) {
    volatile uint32_t *fb = gfx_fb();
    for (int y = 0; y < CANVAS_SIZE; y++) {
        const uint8_t *srow = g_canvas + (uint32_t)y * CANVAS_SIZE;
        volatile uint32_t *drow = fb + (uint32_t)(y0 + y) * GFX_W + x0;
        for (int x = 0; x < CANVAS_SIZE; x++) {
            uint8_t v = srow[x];
            drow[x] = GFX_RGB(v, v, v);
        }
    }
}

static void draw_ui(void) {
    const uint32_t bg        = GFX_RGB(18, 22, 30);
    const uint32_t header_bg = GFX_RGB(28, 34, 48);
    const uint32_t card_bg   = GFX_RGB(26, 31, 44);
    const uint32_t sub_bg    = GFX_RGB(18, 22, 32);
    const uint32_t border    = GFX_RGB(62, 74, 98);
    const uint32_t accent    = GFX_RGB(72, 168, 248);
    const uint32_t ok_col    = GFX_RGB(72, 224, 128);
    const uint32_t err_col   = GFX_RGB(244, 88, 88);
    const uint32_t warn_col  = GFX_RGB(248, 200, 72);
    const uint32_t muted     = GFX_RGB(152, 166, 192);
    const uint32_t bar_bg    = GFX_RGB(14, 18, 26);
    const uint32_t bar_fill  = GFX_RGB(64, 128, 204);

    char line[96];

    gfx_clear(bg);

    /* Top Header Bar */
    gfx_fill_rect(0, 0, GFX_W, 48, header_bg);
    gfx_draw_hline(0, 47, GFX_W, border);
    gfx_draw_text(24, 16, "MyComputer - INT8 Tiny CNN Inference Engine", GFX_WHITE, 1);

    if (g_mode == MODE_SAMPLE) {
        gfx_fill_rect(760, 10, 176, 28, GFX_RGB(28, 64, 104));
        gfx_draw_rect(760, 10, 176, 28, accent);
        gfx_draw_text(784, 16, "MODE: SAMPLE", accent, 1);
    } else {
        gfx_fill_rect(760, 10, 176, 28, GFX_RGB(24, 76, 52));
        gfx_draw_rect(760, 10, 176, 28, ok_col);
        gfx_draw_text(792, 16, "MODE: DRAW", ok_col, 1);
    }

    /* Left Panel: Input Image / Draw Canvas */
    gfx_fill_rect(24, 64, 320, 404, card_bg);
    gfx_draw_rect(24, 64, 320, 404, border);

    if (g_mode == MODE_SAMPLE) {
        if (g_sample_count > 0u) {
            snprintf(line, sizeof(line), "MNIST Sample %u / %u",
                     (unsigned)(g_sample_idx + 1u), (unsigned)g_sample_count);
        } else {
            snprintf(line, sizeof(line), "No MNIST samples loaded");
        }
        gfx_draw_text(40, 78, line, GFX_WHITE, 1);

        gfx_draw_rect(CANVAS_X - 2, CANVAS_Y - 2, CANVAS_SIZE + 4, CANVAS_SIZE + 4, accent);
        gfx_draw_rect(CANVAS_X - 1, CANVAS_Y - 1, CANVAS_SIZE + 2, CANVAS_SIZE + 2, accent);
        if (g_sample_count > 0u) {
            draw_image_scaled(CANVAS_X, CANVAS_Y, get_sample_pixels(g_sample_idx), 8);
        } else {
            gfx_fill_rect(CANVAS_X, CANVAS_Y, CANVAS_SIZE, CANVAS_SIZE, GFX_BLACK);
        }

        if (g_sample_count > 0u && g_has_result) {
            uint8_t true_lbl = g_sample_labels[g_sample_idx];
            int match = (g_result.pred == true_lbl);
            snprintf(line, sizeof(line), "True Label : %u", (unsigned)true_lbl);
            gfx_draw_text(40, 352, line, GFX_WHITE, 1);

            snprintf(line, sizeof(line), "Predicted  : %u  [%s]",
                     (unsigned)g_result.pred, match ? "MATCH" : "MISS");
            gfx_draw_text(40, 376, line, match ? ok_col : err_col, 1);

            uint32_t pct_i = (uint32_t)g_result.conf_permille / 10u;
            uint32_t pct_f = (uint32_t)g_result.conf_permille % 10u;
            snprintf(line, sizeof(line), "Confidence : %u.%u%%",
                     (unsigned)pct_i, (unsigned)pct_f);
            gfx_draw_text(40, 400, line, accent, 1);
        }

        if (g_batch_done) {
            snprintf(line, sizeof(line), "Batch Acc  : %u / %u",
                     (unsigned)g_batch_correct, (unsigned)g_batch_total);
            gfx_draw_text(40, 432, line, warn_col, 1);
        } else {
            gfx_draw_text(40, 432, "Press [B] for batch verify", muted, 1);
        }
    } else {
        gfx_draw_text(40, 78, "Mouse Canvas (224x224)", ok_col, 1);

        gfx_draw_rect(CANVAS_X - 2, CANVAS_Y - 2, CANVAS_SIZE + 4, CANVAS_SIZE + 4, ok_col);
        gfx_draw_rect(CANVAS_X - 1, CANVAS_Y - 1, CANVAS_SIZE + 2, CANVAS_SIZE + 2, ok_col);
        draw_canvas_224(CANVAS_X, CANVAS_Y);

        /* 2x preview of preprocessed 28x28 input */
        gfx_draw_rect(40, 352, 58, 58, border);
        draw_image_scaled(41, 353, g_draw_img28, 2);

        gfx_draw_text(112, 354, "28x28 Preproc", GFX_WHITE, 1);
        gfx_draw_text(112, 376, "LMB : Draw stroke", muted, 1);
        gfx_draw_text(112, 396, "RMB/C: Clear", muted, 1);
        gfx_draw_text(112, 416, "Enter: Re-infer", muted, 1);
        gfx_draw_text(40, 436, "Release LMB to infer", accent, 1);
    }

    /* Right Panel: Prediction, Probabilities, Perf */
    gfx_fill_rect(364, 64, 572, 404, card_bg);
    gfx_draw_rect(364, 64, 572, 404, border);

    /* Prediction Banner */
    gfx_fill_rect(384, 78, 76, 76, sub_bg);
    gfx_draw_rect(384, 78, 76, 76, g_has_result ? accent : border);
    if (g_has_result) {
        char dch = (char)('0' + g_result.pred);
        gfx_draw_char(406, 84, dch, ok_col, 4);

        snprintf(line, sizeof(line), "Prediction: %u", (unsigned)g_result.pred);
        gfx_draw_text(478, 82, line, GFX_WHITE, 2);

        uint32_t pct_i = (uint32_t)g_result.conf_permille / 10u;
        uint32_t pct_f = (uint32_t)g_result.conf_permille % 10u;
        snprintf(line, sizeof(line), "Confidence: %u.%u%%  (logit=%d)",
                 (unsigned)pct_i, (unsigned)pct_f,
                 (int)g_result.logits[g_result.pred]);
        gfx_draw_text(478, 120, line, accent, 1);

        if (g_mode == MODE_SAMPLE && g_sample_count > 0u) {
            uint8_t true_lbl = g_sample_labels[g_sample_idx];
            int match = (g_result.pred == true_lbl);
            snprintf(line, sizeof(line), "Ground Truth: %u  (%s)",
                     (unsigned)true_lbl, match ? "CORRECT" : "INCORRECT");
            gfx_draw_text(478, 140, line, match ? ok_col : err_col, 1);
        } else {
            gfx_draw_text(478, 140, "Input: Hand-drawn 28x28 normalized", muted, 1);
        }
    } else {
        gfx_draw_char(406, 84, '-', muted, 4);
        gfx_draw_text(478, 86, "Prediction: --", muted, 2);
        gfx_draw_text(478, 124, "Draw a digit on the canvas to infer", muted, 1);
    }

    /* 10-Class Probability Bars */
    for (uint32_t c = 0u; c < CNN_NUM_CLASSES; c++) {
        int row_y = 172 + (int)c * 18;
        uint16_t pm = g_has_result ? g_result.probs_permille[c] : 0u;
        int is_best = (g_has_result && c == (uint32_t)g_result.pred);

        gfx_draw_char(386, row_y, (char)('0' + c), is_best ? ok_col : GFX_WHITE, 1);
        gfx_fill_rect(408, row_y + 2, 380, 12, bar_bg);
        gfx_draw_rect(408, row_y + 2, 380, 12, border);

        uint32_t fill_w = ((uint32_t)pm * 378u) / 1000u;
        if (fill_w > 0u) {
            gfx_fill_rect(409, row_y + 3, (int)fill_w, 10,
                          is_best ? ok_col : bar_fill);
        }

        uint32_t pct_i = (uint32_t)pm / 10u;
        uint32_t pct_f = (uint32_t)pm % 10u;
        snprintf(line, sizeof(line), "%3u.%u%%", (unsigned)pct_i, (unsigned)pct_f);
        gfx_draw_text(798, row_y, line, is_best ? ok_col : muted, 1);
    }

    /* Per-Layer Performance Telemetry Box */
    gfx_fill_rect(384, 362, 532, 92, sub_bg);
    gfx_draw_rect(384, 362, 532, 92, border);
    gfx_draw_text(396, 370, "Layer Performance (RV32IM instret)", accent, 1);

    if (g_has_result) {
        snprintf(line, sizeof(line), "Conv1: %9u   Conv2:  %9u",
                 (unsigned)g_result.layer_instret[0],
                 (unsigned)g_result.layer_instret[1]);
        gfx_draw_text(396, 392, line, GFX_WHITE, 1);

        snprintf(line, sizeof(line), "Linear:%9u   Total:  %9u",
                 (unsigned)g_result.layer_instret[2],
                 (unsigned)g_result.total_instret);
        gfx_draw_text(396, 412, line, ok_col, 1);

        snprintf(line, sizeof(line), "Hash : %08x  %08x  %08x",
                 (unsigned)g_result.layer_hash[0],
                 (unsigned)g_result.layer_hash[1],
                 (unsigned)g_result.layer_hash[2]);
        gfx_draw_text(396, 432, line, muted, 1);
    } else {
        gfx_draw_text(396, 396, "Conv1:        --   Conv2:         --", muted, 1);
        gfx_draw_text(396, 418, "Linear:       --   Total:         --", muted, 1);
    }

    /* Bottom Footer Bar */
    gfx_fill_rect(24, 480, GFX_W - 48, 44, header_bg);
    gfx_draw_rect(24, 480, GFX_W - 48, 44, border);
    gfx_draw_text(40, 494,
                  "[Left/Right] Sample  [Tab/D] Draw  [C] Clear  [Enter/R] Infer  [B] Batch  [Esc/Q] Exit",
                  GFX_WHITE, 1);
}

static void run_batch_verify(void) {
    if (g_sample_count == 0u) {
        printf("[infer] batch: no mnist_samples.bin loaded\n");
        return;
    }

    uint32_t correct = 0u;
    CnnResult res;
    for (uint32_t i = 0u; i < g_sample_count; i++) {
        uint8_t label = g_sample_labels[i];
        (void)cnn_infer(g_model_ptr, get_sample_pixels(i), &res);
        if (res.pred == label) {
            correct++;
        }
        printf("[infer] sample %u: label=%u pred=%u conf=%u hashes=%08x,%08x,%08x\n",
               (unsigned)(i + 1u),
               (unsigned)label,
               (unsigned)res.pred,
               (unsigned)res.conf_permille,
               (unsigned)res.layer_hash[0],
               (unsigned)res.layer_hash[1],
               (unsigned)res.layer_hash[2]);
    }
    printf("[infer] batch: correct=%u/%u\n", (unsigned)correct, (unsigned)g_sample_count);

    g_batch_done = 1;
    g_batch_correct = correct;
    g_batch_total = g_sample_count;
}

int main(void) {
    uint32_t model_addr = 0u;
    uint32_t model_size = 0u;
    if (sys_res_find("model.bin", &model_addr, &model_size) != SYS_OK) {
        printf("[infer] ERROR: model.bin not found in RomFS\n");
        sys_exit(1);
    }
    g_model_ptr = (const void *)(uintptr_t)model_addr;
    g_model_size = model_size;
    int vrc = cnn_validate(g_model_ptr, g_model_size);
    if (vrc != 0) {
        printf("[infer] ERROR: invalid model.bin (rc=%d, size=%u)\n",
               vrc, (unsigned)g_model_size);
        sys_exit(2);
    }

    uint32_t samples_addr = 0u;
    uint32_t samples_size = 0u;
    if (sys_res_find("mnist_samples.bin", &samples_addr, &samples_size) == SYS_OK) {
        int src = validate_samples((const void *)(uintptr_t)samples_addr, samples_size);
        if (src != 0) {
            printf("[infer] WARN: invalid mnist_samples.bin (rc=%d)\n", src);
        }
    } else {
        printf("[infer] WARN: mnist_samples.bin not found in RomFS\n");
    }

    printf("[infer] Ready: model=%u bytes, samples=%u\n",
           (unsigned)g_model_size, (unsigned)g_sample_count);

    if (g_sample_count > 0u) {
        g_mode = MODE_SAMPLE;
        g_sample_idx = 0u;
        run_sample_infer(g_sample_idx);
    } else {
        g_mode = MODE_DRAW;
        g_has_result = 0;
    }

    draw_ui();
    (void)sys_fb_flush();

    int was_drawing = 0;
    int prev_cx = 0;
    int prev_cy = 0;
    uint32_t prev_btn = 0u;

    for (;;) {
        uint32_t ev = sys_read_key();
        if (ev != 0u && (ev & KEY_DOWN_MASK) != 0u) {
            uint32_t code = ev & KEY_CODE_MASK;
            int need_redraw = 0;

            if (code == KEY_ESC || code == 'q' || code == 'Q') {
                printf("[infer] Exiting cleanly via sys_exit(0).\n");
                sys_exit(0);
            } else if (code == KEY_TAB || code == 'd' || code == 'D') {
                g_mode = (g_mode == MODE_SAMPLE) ? MODE_DRAW : MODE_SAMPLE;
                was_drawing = 0;
                if (g_mode == MODE_SAMPLE) {
                    run_sample_infer(g_sample_idx);
                } else {
                    run_draw_infer();
                }
                need_redraw = 1;
            } else if (code == KEY_LEFT) {
                if (g_mode == MODE_SAMPLE && g_sample_count > 0u) {
                    g_sample_idx = (g_sample_idx == 0u)
                                       ? (g_sample_count - 1u)
                                       : (g_sample_idx - 1u);
                    run_sample_infer(g_sample_idx);
                    need_redraw = 1;
                }
            } else if (code == KEY_RIGHT) {
                if (g_mode == MODE_SAMPLE && g_sample_count > 0u) {
                    g_sample_idx = (g_sample_idx + 1u) % g_sample_count;
                    run_sample_infer(g_sample_idx);
                    need_redraw = 1;
                }
            } else if (code == 'c' || code == 'C') {
                if (g_mode == MODE_DRAW) {
                    memset(g_canvas, 0, sizeof(g_canvas));
                    memset(g_draw_img28, 0, sizeof(g_draw_img28));
                    was_drawing = 0;
                    g_has_result = 0;
                    need_redraw = 1;
                }
            } else if (code == 'r' || code == 'R' || code == KEY_ENTER) {
                if (g_mode == MODE_DRAW) {
                    run_draw_infer();
                } else {
                    run_sample_infer(g_sample_idx);
                }
                need_redraw = 1;
            } else if (code == 'b' || code == 'B') {
                run_batch_verify();
                if (g_mode == MODE_SAMPLE) {
                    run_sample_infer(g_sample_idx);
                } else {
                    run_draw_infer();
                }
                need_redraw = 1;
            }

            if (need_redraw) {
                draw_ui();
                (void)sys_fb_flush();
            }
        }

        /* Mouse handling only in Draw mode; never spin sys_fb_flush() when idle */
        if (g_mode == MODE_DRAW) {
            uint32_t xy = 0u;
            uint32_t btn = 0u;
            (void)sys_read_mouse(&xy, &btn);

            int mx = (int)(xy & 0xFFFFu);
            int my = (int)((xy >> 16) & 0xFFFFu);
            int cx = mx - CANVAS_X;
            int cy = my - CANVAS_Y;
            int in_canvas = (cx >= 0 && cx < CANVAS_SIZE && cy >= 0 && cy < CANVAS_SIZE);

            if ((btn & MOUSE_BTN_RIGHT) != 0u && (prev_btn & MOUSE_BTN_RIGHT) == 0u) {
                memset(g_canvas, 0, sizeof(g_canvas));
                memset(g_draw_img28, 0, sizeof(g_draw_img28));
                was_drawing = 0;
                g_has_result = 0;
                draw_ui();
                (void)sys_fb_flush();
            } else if ((btn & MOUSE_BTN_LEFT) != 0u) {
                if (in_canvas) {
                    int changed;
                    if (was_drawing) {
                        changed = draw_stroke(prev_cx, prev_cy, cx, cy);
                    } else {
                        changed = stamp_brush(cx, cy);
                    }
                    was_drawing = 1;
                    prev_cx = cx;
                    prev_cy = cy;
                    if (changed) {
                        (void)sys_fb_flush();
                    }
                }
            } else if (was_drawing) {
                was_drawing = 0;
                run_draw_infer();
                draw_ui();
                (void)sys_fb_flush();
            }

            prev_btn = btn;
        }
    }
}
