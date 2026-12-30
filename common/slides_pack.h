/*
 * slides_pack.h - Binary format for slides.pack (M4 QOI slide deck bundle).
 *
 * Shared by tools/pack_slides.py (generator) and guest/apps/slides/ (player).
 * Pure C11, freestanding-safe, 4-byte aligned throughout (-mstrict-align).
 *
 * Layout (docs/PROJECT_PLAN.md §4.5):
 *   [0 .. 19]                  slides_pack_header_t (20 bytes)
 *   [20 .. 20 + 8*N - 1]       slides_pack_entry_t[slide_count] (8 bytes each)
 *   [4-byte aligned payloads]  QOI images for slide 0 .. slide_count-1
 */
#ifndef COMMON_SLIDES_PACK_H
#define COMMON_SLIDES_PACK_H

#include <stdint.h>

#define SLIDES_PACK_MAGIC   0x50444C53u /* little-endian "SLDP" */
#define SLIDES_PACK_VERSION 1u

typedef struct {
    uint32_t magic;       /* SLIDES_PACK_MAGIC */
    uint32_t version;     /* SLIDES_PACK_VERSION (1) */
    uint32_t slide_count; /* Number of slides (>= 1) */
    uint32_t width;       /* Slide width in pixels (960) */
    uint32_t height;      /* Slide height in pixels (540) */
} slides_pack_header_t;   /* 20 bytes */

typedef struct {
    uint32_t offset;      /* Byte offset from start of slides.pack (4-byte aligned) */
    uint32_t size;        /* Exact byte size of QOI payload */
} slides_pack_entry_t;    /* 8 bytes */

_Static_assert(sizeof(slides_pack_header_t) == 20, "slides_pack_header_t must be 20 bytes");
_Static_assert(sizeof(slides_pack_entry_t) == 8, "slides_pack_entry_t must be 8 bytes");

#endif /* COMMON_SLIDES_PACK_H */
