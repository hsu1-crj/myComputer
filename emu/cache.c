/*
 * cache.c - M5-A2 configurable L1 data-cache timing model (pure C11).
 * See cache.h for the design and policy rationale.
 */
#include "cache.h"

#include <stdlib.h>

#include "mmio.h"

static uint32_t ilog2_u32(uint32_t v) {
    uint32_t r = 0u;
    while ((1u << r) < v) {
        r++;
    }
    return r;
}

bool dcache_init(DCache *d, uint32_t capacity, uint32_t line_size, uint32_t ways) {
    if ((capacity != 4096u && capacity != 8192u && capacity != 16384u) ||
        (line_size != 32u && line_size != 64u) ||
        (ways != 1u && ways != 2u && ways != 4u)) {
        return false;
    }
    d->cfg.capacity = capacity;
    d->cfg.line_size = line_size;
    d->cfg.ways = ways;
    d->num_sets = capacity / (line_size * ways);
    d->line_shift = ilog2_u32(line_size);
    d->tag_shift = d->line_shift + ilog2_u32(d->num_sets);
    d->tags = (uint32_t *)calloc((size_t)d->num_sets * ways, sizeof(uint32_t));
    d->valid = (uint8_t *)calloc((size_t)d->num_sets * ways, 1u);
    d->dirty = (uint8_t *)calloc((size_t)d->num_sets * ways, 1u);
    d->lru = (uint8_t *)calloc(d->num_sets, 1u);
    d->hits = 0u;
    d->misses = 0u;
    d->writebacks = 0u;
    d->mem_stall_cycles = 0u;
    return d->tags != NULL && d->valid != NULL && d->dirty != NULL && d->lru != NULL;
}

void dcache_destroy(DCache *d) {
    free(d->tags);
    free(d->valid);
    free(d->dirty);
    free(d->lru);
    d->tags = NULL;
    d->valid = NULL;
    d->dirty = NULL;
    d->lru = NULL;
}

/* Tree-PLRU for 4 ways: bits [2:0] of lru[set]; bit0 splits {0,1}/{2,3},
 * bit1 is the left node, bit2 the right node. A bit set to 1 means "the most
 * recent use was in the LEFT half", so the victim search goes right. */
static uint32_t plru_pick(const uint8_t st) {
    if ((st & 0x1u) == 0u) {
        return ((st & 0x2u) != 0u) ? 1u : 0u;
    }
    return ((st & 0x4u) != 0u) ? 3u : 2u;
}

/* Mark way w as most recently used along the PLRU path. */
static uint8_t plru_touch(uint8_t st, uint32_t w) {
    if (w < 2u) {
        st |= 0x1u;
        if (w == 0u) {
            st |= 0x2u;
        } else {
            st &= (uint8_t)~0x2u;
        }
    } else {
        st &= (uint8_t)~0x1u;
        if (w == 2u) {
            st |= 0x4u;
        } else {
            st &= (uint8_t)~0x4u;
        }
    }
    return st;
}

uint32_t dcache_access(DCache *d, uint32_t addr, bool is_store) {
    /* Non-cacheable: CLINT, MMIO, framebuffer, unmapped (all < KERNEL_RAM_BASE). */
    if (addr < KERNEL_RAM_BASE) {
        return 0u;
    }

    const uint32_t set = (addr >> d->line_shift) & (d->num_sets - 1u);
    const uint32_t tag = addr >> d->tag_shift;
    uint32_t *tags = d->tags + (size_t)set * d->cfg.ways;
    uint8_t *valid = d->valid + (size_t)set * d->cfg.ways;
    uint8_t *dirty = d->dirty + (size_t)set * d->cfg.ways;
    uint32_t hit_way = d->cfg.ways;

    for (uint32_t w = 0u; w < d->cfg.ways; w++) {
        if (valid[w] && tags[w] == tag) {
            hit_way = w;
            break;
        }
    }

    if (hit_way != d->cfg.ways) {
        d->hits++;
        if (is_store) {
            dirty[hit_way] = 1u;
        }
        if (d->cfg.ways == 2u) {
            d->lru[set] = (uint8_t)(hit_way ^ 1u); /* victim hint = other way */
        } else if (d->cfg.ways == 4u) {
            d->lru[set] = plru_touch(d->lru[set], hit_way);
        }
        return 0u;
    }

    /* Miss: pick victim, count a writeback if it is valid+dirty, refill. */
    d->misses++;
    uint32_t victim = d->cfg.ways;
    if (d->cfg.ways == 1u) {
        victim = 0u;
    } else if (d->cfg.ways == 2u) {
        victim = d->lru[set] & 0x1u;
    } else {
        victim = plru_pick(d->lru[set]);
    }
    if (valid[victim] && dirty[victim]) {
        d->writebacks++;
    }
    valid[victim] = 1u;
    tags[victim] = tag;
    dirty[victim] = is_store ? 1u : 0u;
    if (d->cfg.ways == 2u) {
        d->lru[set] = (uint8_t)(victim ^ 1u);
    } else if (d->cfg.ways == 4u) {
        d->lru[set] = plru_touch(d->lru[set], victim);
    }

    d->mem_stall_cycles += CPI_DCACHE_MISS_PENALTY;
    return CPI_DCACHE_MISS_PENALTY;
}

void dcache_print_stats(const DCache *d, FILE *out) {
    if (d == NULL) {
        return;
    }
    uint64_t accesses = d->hits + d->misses;
    double miss_rate = (accesses > 0u)
                           ? (100.0 * (double)d->misses / (double)accesses)
                           : 0.0;
    fprintf(out,
            " dcache=%uKB/%uB/%uway hits=%llu misses=%llu miss_rate=%.2f%%"
            " writebacks=%llu mem_stall=%llu\n",
            d->cfg.capacity / 1024u, d->cfg.line_size, d->cfg.ways,
            (unsigned long long)d->hits, (unsigned long long)d->misses,
            miss_rate, (unsigned long long)d->writebacks,
            (unsigned long long)d->mem_stall_cycles);
}
