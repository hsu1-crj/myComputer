/*
 * qoi.c - Minimal freestanding QOI decoder (RV32IM, -mstrict-align safe).
 *
 * Implements the QOI specification (https://qoiformat.org/qoi-specification.pdf):
 *   Header (14B): "qoif", be32 width, be32 height, u8 channels, u8 colorspace
 *   Chunks: QOI_OP_RGB, QOI_OP_RGBA, QOI_OP_INDEX, QOI_OP_DIFF, QOI_OP_LUMA, QOI_OP_RUN
 *   End marker (8B): 0x00*7, 0x01
 */
#include "qoi.h"

#include <stddef.h>

#define QOI_HEADER_SIZE   14u
#define QOI_END_SIZE      8u
#define QOI_MAGIC         0x716F6966u /* "qoif" big-endian */

#define QOI_OP_INDEX      0x00u
#define QOI_OP_DIFF       0x40u
#define QOI_OP_LUMA       0x80u
#define QOI_OP_RUN        0xC0u
#define QOI_OP_RGB        0xFEu
#define QOI_OP_RGBA       0xFFu
#define QOI_MASK_2        0xC0u

static inline uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

static inline uint32_t pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) |
           ((uint32_t)a << 24);
}

static inline uint32_t qoi_hash(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return ((uint32_t)r * 3u + (uint32_t)g * 5u + (uint32_t)b * 7u +
            (uint32_t)a * 11u) & 63u;
}

int qoi_decode_rgba(const uint8_t *data,
                    uint32_t       size,
                    uint32_t      *out_rgba,
                    uint32_t       expected_w,
                    uint32_t       expected_h) {
    if (data == NULL || out_rgba == NULL || expected_w == 0u || expected_h == 0u) {
        return -1;
    }
    if (size < QOI_HEADER_SIZE + QOI_END_SIZE) {
        return -2;
    }

    uint32_t magic = read_be32(data + 0u);
    uint32_t w     = read_be32(data + 4u);
    uint32_t h     = read_be32(data + 8u);
    uint8_t  ch    = data[12];
    uint8_t  cs    = data[13];

    if (magic != QOI_MAGIC || w != expected_w || h != expected_h) {
        return -3;
    }
    if ((ch != 3u && ch != 4u) || cs > 1u) {
        return -4;
    }

    uint32_t index[64];
    for (uint32_t i = 0u; i < 64u; i++) {
        index[i] = 0u;
    }

    uint8_t  r = 0u, g = 0u, b = 0u, a = 255u;
    uint32_t px = pack_rgba(r, g, b, a);
    uint32_t run = 0u;
    uint32_t p = QOI_HEADER_SIZE;
    uint32_t chunks_end = size - QOI_END_SIZE;
    uint32_t total = expected_w * expected_h;

    for (uint32_t i = 0u; i < total; i++) {
        if (run > 0u) {
            run--;
        } else if (p < chunks_end) {
            uint8_t b1 = data[p++];
            if (b1 == QOI_OP_RGB) {
                if (p + 3u > chunks_end) {
                    return -5;
                }
                r = data[p++];
                g = data[p++];
                b = data[p++];
                px = pack_rgba(r, g, b, a);
                index[qoi_hash(r, g, b, a)] = px;
            } else if (b1 == QOI_OP_RGBA) {
                if (p + 4u > chunks_end) {
                    return -5;
                }
                r = data[p++];
                g = data[p++];
                b = data[p++];
                a = data[p++];
                px = pack_rgba(r, g, b, a);
                index[qoi_hash(r, g, b, a)] = px;
            } else if ((b1 & QOI_MASK_2) == QOI_OP_INDEX) {
                px = index[b1];
                r = (uint8_t)(px & 0xFFu);
                g = (uint8_t)((px >> 8) & 0xFFu);
                b = (uint8_t)((px >> 16) & 0xFFu);
                a = (uint8_t)((px >> 24) & 0xFFu);
            } else if ((b1 & QOI_MASK_2) == QOI_OP_DIFF) {
                r = (uint8_t)(r + ((b1 >> 4) & 0x03u) - 2u);
                g = (uint8_t)(g + ((b1 >> 2) & 0x03u) - 2u);
                b = (uint8_t)(b + (b1 & 0x03u) - 2u);
                px = pack_rgba(r, g, b, a);
                index[qoi_hash(r, g, b, a)] = px;
            } else if ((b1 & QOI_MASK_2) == QOI_OP_LUMA) {
                if (p >= chunks_end) {
                    return -5;
                }
                uint8_t b2 = data[p++];
                int vg = (int)(b1 & 0x3Fu) - 32;
                r = (uint8_t)((int)r + vg - 8 + (int)((b2 >> 4) & 0x0Fu));
                g = (uint8_t)((int)g + vg);
                b = (uint8_t)((int)b + vg - 8 + (int)(b2 & 0x0Fu));
                px = pack_rgba(r, g, b, a);
                index[qoi_hash(r, g, b, a)] = px;
            } else {
                /* QOI_OP_RUN */
                run = (uint32_t)(b1 & 0x3Fu);
            }
        } else {
            return -6;
        }
        out_rgba[i] = px;
    }

    return 0;
}
