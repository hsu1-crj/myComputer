/*
 * m1_demo.c - M1 bare-metal RV32IM C11 acceptance & mini-libc self-test demo.
 *
 * Exercises and self-verifies:
 *   1. Banner output via printf -> __libc_putchar -> MMIO_UART_TX
 *   2. Fibonacci sequence F(0)..F(20) computation, recurrence & sum check
 *   3. Sorting array with negative, zero, duplicate, positive & extreme ints,
 *      verifying non-decreasing order and order-independent multiset checksums
 *   4. Freestanding mini-libc: memcpy, memset, memmove (left & right overlap),
 *      memcmp (unsigned char), strlen, strcmp (unsigned char), snprintf
 *      (truncation, dry-run, padding, NULL %s, INT32_MIN), and printf
 *   5. Full RV32M instruction suite: mul, mulh, mulhsu, mulhu, div, divu,
 *      rem, remu (including architectural div-by-zero & INT32_MIN / -1 cases)
 *
 * Returns 0 on full pass, or a distinct non-zero exit code (1..99) on failure.
 */
#include <stddef.h>
#include <stdint.h>

#include "libc.h"

/* Volatile RV32M operands prevent compile-time constant folding under -O2. */
static volatile int32_t  g_s_a   = -123456;
static volatile int32_t  g_s_b   = 789;
static volatile int32_t  g_s_big = -123456789;
static volatile int32_t  g_s_mul = 987654321;
static volatile uint32_t g_u_a   = 0xFEDCBA98u;
static volatile uint32_t g_u_b   = 0x00012345u;
static volatile uint32_t g_u_max = 0xFFFFFFFFu;

static uint32_t mix32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

static void quicksort_i32(int32_t *arr, int lo, int hi) {
    if (lo >= hi) {
        return;
    }
    int32_t pivot = arr[lo + (hi - lo) / 2];
    int i = lo;
    int j = hi;
    while (i <= j) {
        while (arr[i] < pivot) {
            i++;
        }
        while (arr[j] > pivot) {
            j--;
        }
        if (i <= j) {
            int32_t tmp = arr[i];
            arr[i] = arr[j];
            arr[j] = tmp;
            i++;
            j--;
        }
    }
    if (lo < j) {
        quicksort_i32(arr, lo, j);
    }
    if (i < hi) {
        quicksort_i32(arr, i, hi);
    }
}

static void print_i32_array(const char *label, const int32_t *arr, size_t n) {
    printf("%s [", label);
    for (size_t i = 0; i < n; i++) {
        printf("%s%d", (i == 0u) ? "" : ", ", (int)arr[i]);
    }
    printf("]\n");
}

static int test_fibonacci(void) {
    static const uint32_t expected_fib[21] = {
        0u, 1u, 1u, 2u, 3u, 5u, 8u, 13u, 21u, 34u, 55u,
        89u, 144u, 233u, 377u, 610u, 987u, 1597u, 2584u, 4181u, 6765u
    };
    uint32_t fib[21];
    memset(fib, 0, sizeof(fib));

    fib[0] = 0u;
    fib[1] = 1u;
    for (size_t i = 2u; i <= 20u; i++) {
        fib[i] = fib[i - 1u] + fib[i - 2u];
    }

    printf("Fibonacci F(0)..F(20):");
    uint32_t sum = 0u;
    for (size_t i = 0u; i <= 20u; i++) {
        printf(" %u", (unsigned int)fib[i]);
        sum += fib[i];
        if (fib[i] != expected_fib[i]) {
            return 10;
        }
    }
    printf(" (sum=%u)\n", (unsigned int)sum);

    /* Identity: sum_{i=0..20} F(i) = F(22) - 1 = 17711 - 1 = 17710 */
    if (fib[20] != 6765u || sum != 17710u) {
        return 11;
    }
    return 0;
}

static int test_sorting(void) {
    static const int32_t init_vals[16] = {
        42, -7, 0, 2147483647, -1024, 42, INT32_MIN, 1,
        0, -7, 99999, -1, -99999, 1024, 7, -42
    };
    static const int32_t expected_sorted[16] = {
        INT32_MIN, -99999, -1024, -42, -7, -7, -1, 0,
        0, 1, 7, 42, 42, 1024, 99999, 2147483647
    };
    int32_t arr[16];
    memcpy(arr, init_vals, sizeof(arr));

    uint32_t sum_before = 0u;
    uint32_t hash_before = 0u;
    for (size_t i = 0u; i < 16u; i++) {
        sum_before += (uint32_t)arr[i];
        hash_before ^= mix32((uint32_t)arr[i]);
    }

    print_i32_array("Sort before:", arr, 16u);
    quicksort_i32(arr, 0, 15);
    print_i32_array("Sort after: ", arr, 16u);

    uint32_t sum_after = 0u;
    uint32_t hash_after = 0u;
    for (size_t i = 0u; i < 16u; i++) {
        if (i > 0u && arr[i - 1u] > arr[i]) {
            return 20;
        }
        if (arr[i] != expected_sorted[i]) {
            return 21;
        }
        sum_after += (uint32_t)arr[i];
        hash_after ^= mix32((uint32_t)arr[i]);
    }

    if (sum_before != sum_after || hash_before != hash_after) {
        return 22;
    }
    return 0;
}

static int test_string_and_mem(void) {
    /* 1. memset at unaligned offset + guard byte preservation + int-to-u8 mask */
    uint8_t guard_buf[32];
    for (size_t i = 0u; i < sizeof(guard_buf); i++) {
        guard_buf[i] = 0x5Au;
    }
    void *mret = memset(guard_buf + 3, 0x1AB, 17u);
    if (mret != (void *)(guard_buf + 3)) {
        return 30;
    }
    for (size_t i = 0u; i < sizeof(guard_buf); i++) {
        uint8_t exp = (i >= 3u && i < 20u) ? 0xABu : 0x5Au;
        if (guard_buf[i] != exp) {
            return 31;
        }
    }

    /* 2. memcpy between distinct unaligned offsets (+1 -> +3, odd length 19) */
    uint8_t src_buf[32];
    uint8_t dst_buf[32];
    for (size_t i = 0u; i < sizeof(src_buf); i++) {
        src_buf[i] = (uint8_t)(0x30u + i);
        dst_buf[i] = 0xEEu;
    }
    void *cret = memcpy(dst_buf + 3, src_buf + 1, 19u);
    if (cret != (void *)(dst_buf + 3)) {
        return 32;
    }
    for (size_t i = 0u; i < sizeof(dst_buf); i++) {
        uint8_t exp = (i >= 3u && i < 22u) ? src_buf[1u + (i - 3u)] : 0xEEu;
        if (dst_buf[i] != exp) {
            return 33;
        }
    }

    /* 3. memmove overlapping left (dst < src) */
    char mv_left[24];
    memcpy(mv_left, "0123456789abcdefghij", 21u);
    if (memmove(mv_left + 1, mv_left + 4, 14u) != (void *)(mv_left + 1)) {
        return 34;
    }
    if (strcmp(mv_left, "0456789abcdefghfghij") != 0) {
        return 35;
    }

    /* 4. memmove overlapping right (dst > src) and n == 0 / dst == src */
    char mv_right[24];
    memcpy(mv_right, "0123456789abcdefghij", 21u);
    if (memmove(mv_right + 4, mv_right + 1, 14u) != (void *)(mv_right + 4)) {
        return 36;
    }
    if (strcmp(mv_right, "0123123456789abcdeij") != 0) {
        return 37;
    }
    if (memmove(mv_right, mv_right, 10u) != (void *)mv_right ||
        memmove(mv_right + 2, mv_right + 5, 0u) != (void *)(mv_right + 2) ||
        strcmp(mv_right, "0123123456789abcdeij") != 0) {
        return 38;
    }

    /* 5. memcmp including unsigned char high-bit ordering (0x80 > 0x7F) */
    const uint8_t hi_a[4] = {0x10u, 0x80u, 0x00u, 0xFFu};
    const uint8_t hi_b[4] = {0x10u, 0x7Fu, 0xFFu, 0x00u};
    if (memcmp(hi_a, hi_a, 4u) != 0 ||
        memcmp(hi_a, hi_b, 0u) != 0 ||
        memcmp(hi_a, hi_b, 1u) != 0 ||
        memcmp(hi_a, hi_b, 4u) <= 0 ||
        memcmp(hi_b, hi_a, 4u) >= 0) {
        return 39;
    }

    /* 6. strlen & strcmp (including unsigned char high-bit comparison) */
    if (strlen("") != 0u ||
        strlen("x") != 1u ||
        strlen("Hello from MyComputer") != 21u) {
        return 40;
    }
    if (strcmp("", "") != 0 ||
        strcmp("riscv32", "riscv32") != 0 ||
        strcmp("riscv", "riscv32") >= 0 ||
        strcmp("riscv32", "riscv") <= 0 ||
        strcmp("\x80", "\x7f") <= 0 ||
        strcmp("\x7f", "\x80") >= 0) {
        return 41;
    }

    return 0;
}

static int test_printf_and_snprintf(void) {
    char buf[128];
    memset(buf, 0xCC, sizeof(buf));

    int n1 = snprintf(buf, sizeof(buf),
                      "d=%d min=%d u=%u x=%x X=%X p=%08x s=%s nil=%s c=%c %%",
                      -42, (int)INT32_MIN, 4294967295u, 0xdeadbeefu, 0xCafeBabeu,
                      0x1au, "ok", (const char *)NULL, 'Z');
    const char *exp1 =
        "d=-42 min=-2147483648 u=4294967295 x=deadbeef X=CAFEBABE "
        "p=0000001a s=ok nil=(null) c=Z %";
    if (n1 != (int)strlen(exp1) || strcmp(buf, exp1) != 0) {
        return 50;
    }

    /* Negative zero-padding (%06d -> "-00042") and left-align (%-5s -> "hi   ") */
    int n2 = snprintf(buf, sizeof(buf), "[%06d|%-5s|%5d]", -42, "hi", -42);
    const char *exp2 = "[-00042|hi   |  -42]";
    if (n2 != (int)strlen(exp2) || strcmp(buf, exp2) != 0) {
        return 51;
    }

    /* Truncation & sentinel check */
    char tiny[8];
    memset(tiny, 0x7Eu, sizeof(tiny));
    int n3 = snprintf(tiny, 5u, "123456789");
    if (n3 != 9 || strcmp(tiny, "1234") != 0 || (uint8_t)tiny[5] != 0x7Eu) {
        return 52;
    }

    /* Zero-size dry-run check */
    int n4 = snprintf(NULL, 0u, "val=%d", (int)INT32_MIN);
    if (n4 != 15) {
        return 53;
    }

    /* Live printf check through __libc_putchar */
    int n5 = printf("libc self-test: %s (INT32_MIN=%d, hex=0x%08x, char=%c, 100%%)\n",
                    "PASS", (int)INT32_MIN, 0x00c0ffeeu, '!');
    if (n5 <= 0) {
        return 54;
    }

    return 0;
}

__attribute__((noinline))
static int32_t rv32m_mul(int32_t a, int32_t b) {
    return a * b;
}

__attribute__((noinline))
static int64_t rv32m_mul_s64(int32_t a, int32_t b) {
    return (int64_t)a * (int64_t)b; /* emits mul + mulh */
}

__attribute__((noinline))
static uint64_t rv32m_mul_u64(uint32_t a, uint32_t b) {
    return (uint64_t)a * (uint64_t)b; /* emits mul + mulhu */
}

__attribute__((noinline))
static int32_t rv32m_div(int32_t a, int32_t b) {
    return a / b;
}

__attribute__((noinline))
static int32_t rv32m_rem(int32_t a, int32_t b) {
    return a % b;
}

__attribute__((noinline))
static uint32_t rv32m_divu(uint32_t a, uint32_t b) {
    return a / b;
}

__attribute__((noinline))
static uint32_t rv32m_remu(uint32_t a, uint32_t b) {
    return a % b;
}

static int test_rv32m(void) {
    int32_t sa = g_s_a;     /* -123456 */
    int32_t sb = g_s_b;     /* 789 */
    int32_t sbig = g_s_big; /* -123456789 */
    int32_t smul = g_s_mul; /* 987654321 */
    uint32_t ua = g_u_a;    /* 0xFEDCBA98u */
    uint32_t ub = g_u_b;    /* 0x00012345u */
    uint32_t umax = g_u_max;/* 0xFFFFFFFFu */

    /* 1. mul, mulh, mulhu from C expressions */
    if (rv32m_mul(sa, sb) != -97406784) {
        return 60;
    }
    if (rv32m_mul_s64(sbig, smul) != -121932631112635269LL) {
        return 61;
    }
    if (rv32m_mul_u64(umax, umax) != 0xFFFFFFFE00000001ULL) {
        return 62;
    }

    /* 2. mulhsu explicitly via inline asm (signed * unsigned upper 32 bits) */
    uint32_t hsu1 = 0u;
    uint32_t hsu2 = 0u;
    int32_t neg_one = -1;
    uint32_t two = 2u;
    int32_t neg_q = -0x40000000;       /* -2^30 */
    uint32_t pos_h = 0x80000000u;      /* +2^31 -> product = -2^61 */
    __asm__ volatile("mulhsu %0, %1, %2" : "=r"(hsu1) : "r"(neg_one), "r"(two));
    __asm__ volatile("mulhsu %0, %1, %2" : "=r"(hsu2) : "r"(neg_q), "r"(pos_h));
    if (hsu1 != 0xFFFFFFFFu || hsu2 != 0xE0000000u) {
        return 63;
    }

    /* 3. Signed div / rem across all 4 sign quadrants */
    int32_t q1 = rv32m_div(sa, sb);
    int32_t r1 = rv32m_rem(sa, sb);
    int32_t q2 = rv32m_div(-sa, -sb);
    int32_t r2 = rv32m_rem(-sa, -sb);
    int32_t q3 = rv32m_div(sa, -sb);
    int32_t r3 = rv32m_rem(sa, -sb);
    if (q1 != -156 || r1 != -372 || (q1 * sb + r1) != sa) {
        return 64;
    }
    if (q2 != -156 || r2 != 372 || (q2 * (-sb) + r2) != (-sa)) {
        return 65;
    }
    if (q3 != 156 || r3 != -372 || (q3 * (-sb) + r3) != sa) {
        return 66;
    }

    /* 4. Unsigned divu / remu */
    uint32_t uq = rv32m_divu(ua, ub);
    uint32_t ur = rv32m_remu(ua, ub);
    if (uq != 0x0000E000u || ur != 0x00005A98u || (uq * ub + ur) != ua) {
        return 67;
    }

    /*
     * 5. RISC-V architectural division edge cases (tested via inline asm so
     *    the Guest C11 program itself invokes zero C undefined behavior):
     *    - div  x, 0         -> -1 (0xFFFFFFFF)
     *    - rem  x, 0         -> x
     *    - divu x, 0         -> 0xFFFFFFFF
     *    - remu x, 0         -> x
     *    - div  INT32_MIN,-1 -> INT32_MIN
     *    - rem  INT32_MIN,-1 -> 0
     */
    int32_t zero_s = 0;
    uint32_t zero_u = 0u;
    int32_t smin = INT32_MIN;
    int32_t dq0 = 0, dr0 = 0, dq_ovf = 0, dr_ovf = 1;
    uint32_t uq0 = 0u, ur0 = 0u;

    __asm__ volatile("div  %0, %1, %2" : "=r"(dq0)    : "r"(sa),   "r"(zero_s));
    __asm__ volatile("rem  %0, %1, %2" : "=r"(dr0)    : "r"(sa),   "r"(zero_s));
    __asm__ volatile("divu %0, %1, %2" : "=r"(uq0)    : "r"(ua),   "r"(zero_u));
    __asm__ volatile("remu %0, %1, %2" : "=r"(ur0)    : "r"(ua),   "r"(zero_u));
    __asm__ volatile("div  %0, %1, %2" : "=r"(dq_ovf) : "r"(smin), "r"(neg_one));
    __asm__ volatile("rem  %0, %1, %2" : "=r"(dr_ovf) : "r"(smin), "r"(neg_one));

    if (dq0 != -1 || dr0 != sa ||
        uq0 != 0xFFFFFFFFu || ur0 != ua ||
        dq_ovf != INT32_MIN || dr_ovf != 0) {
        return 68;
    }

    printf("RV32M self-test: PASS (q=%d, r=%d, uq=0x%x, ur=0x%x)\n",
           (int)q1, (int)r1, (unsigned int)uq, (unsigned int)ur);
    return 0;
}

int main(void) {
    if (printf("Hello from MyComputer\n") != 22) {
        return 1;
    }

    int rc = test_fibonacci();
    if (rc != 0) {
        printf("FAIL: test_fibonacci rc=%d\n", rc);
        return rc;
    }

    rc = test_sorting();
    if (rc != 0) {
        printf("FAIL: test_sorting rc=%d\n", rc);
        return rc;
    }

    rc = test_string_and_mem();
    if (rc != 0) {
        printf("FAIL: test_string_and_mem rc=%d\n", rc);
        return rc;
    }

    rc = test_printf_and_snprintf();
    if (rc != 0) {
        printf("FAIL: test_printf_and_snprintf rc=%d\n", rc);
        return rc;
    }

    rc = test_rv32m();
    if (rc != 0) {
        printf("FAIL: test_rv32m rc=%d\n", rc);
        return rc;
    }

    printf("M1 demo ALL CHECKS PASSED\n");
    return 0;
}
