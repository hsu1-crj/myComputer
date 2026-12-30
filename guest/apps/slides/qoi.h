/*
 * qoi.h - Freestanding QOI (Quite OK Image) decoder for MyComputer guest.
 *
 * Pure C11, zero heap, -mstrict-align safe. Decodes directly into RGBA
 * framebuffer words (0xAABBGGRR = R,G,B,A bytes in little-endian memory).
 */
#ifndef GUEST_APPS_SLIDES_QOI_H
#define GUEST_APPS_SLIDES_QOI_H

#include <stdint.h>

/*
 * Decode a QOI image into out_rgba (expected_w * expected_h uint32_t pixels).
 * Returns 0 on success, or a negative error code on invalid/truncated input.
 */
int qoi_decode_rgba(const uint8_t *data,
                    uint32_t       size,
                    uint32_t      *out_rgba,
                    uint32_t       expected_w,
                    uint32_t       expected_h);

#endif /* GUEST_APPS_SLIDES_QOI_H */
