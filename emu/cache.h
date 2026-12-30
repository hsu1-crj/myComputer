/*
 * cache.h - M5-A2 configurable L1 data-cache timing model (pure C11).
 *
 * Shadow timing model: it tracks tags/dirty/LRU state and statistics only;
 * the actual data access always goes through the existing bus path, so
 * functional behaviour is bit-identical whether the cache is on or off.
 *
 * Write policy: WRITE-BACK + WRITE-ALLOCATE, with a dirty bit per line and a
 * writeback counted on victim eviction. Rationale (docs/m5_a2_cache.md):
 *   - The M5 target workloads (Conv2 im2col+GEMM) stream writes into compact
 *     output tiles that are re-read by the next consumer; write-back keeps the
 *     store traffic on-chip exactly like a real L1D and matches the E31-class
 *     core profile of the cycle model.
 *   - Write-through would serialize every store to memory and would make the
 *     store CPI independent of locality, hiding the tiling effects M5-A2 is
 *     meant to expose.
 * Replacement: true LRU for 1/2-way, tree-PLRU (4-bit state per set) for 4-way.
 *
 * Replacement/miss penalty: CPI_DCACHE_MISS_PENALTY cycles per miss (the Wave-1
 * placeholder constant, now owned here). When the cache model is DISABLED
 * (default) no penalty is charged at all, preserving legacy mcycle == minstret.
 *
 * Non-cacheable: everything below KERNEL_RAM_BASE (CLINT, MMIO, framebuffer,
 * unmapped). Kernel RAM, User RAM and RomFS are cacheable.
 */
#ifndef EMU_CACHE_H
#define EMU_CACHE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Miss penalty cycles charged to mcycle per D-cache miss (Wave-2 value for the
 * Wave-1 placeholder; L2-class access latency for an E31/Ibex-class core). */
#define CPI_DCACHE_MISS_PENALTY 12u

typedef struct {
    uint32_t capacity;  /* bytes: 4096, 8192 or 16384       */
    uint32_t line_size; /* bytes: 32 or 64                  */
    uint32_t ways;      /* associativity: 1, 2 or 4         */
} DCacheConfig;

typedef struct {
    DCacheConfig cfg;
    uint32_t num_sets;
    uint32_t line_shift; /* log2(line_size)               */
    uint32_t tag_shift;  /* line_shift + log2(num_sets)   */
    uint32_t *tags;      /* [num_sets * ways]             */
    uint8_t *valid;      /* [num_sets * ways]             */
    uint8_t *dirty;      /* [num_sets * ways]             */
    uint8_t *lru;        /* [num_sets] 2-way bit / PLRU   */
    uint64_t hits;
    uint64_t misses;
    uint64_t writebacks;
    uint64_t mem_stall_cycles; /* total miss-penalty cycles */
} DCache;

bool dcache_init(DCache *d, uint32_t capacity, uint32_t line_size, uint32_t ways);
void dcache_destroy(DCache *d);

/* Probe/update the cache for one data access. Returns the stall cycles the
 * access costs (CPI_DCACHE_MISS_PENALTY on a miss, 0 otherwise). Non-cacheable
 * addresses (everything below KERNEL_RAM_BASE: CLINT, MMIO, FB) always return 0
 * and touch no state. */
uint32_t dcache_access(DCache *d, uint32_t addr, bool is_store);

/* Append cache statistics to the --stats line; d may be NULL (no-op). */
void dcache_print_stats(const DCache *d, FILE *out);

#endif /* EMU_CACHE_H */
