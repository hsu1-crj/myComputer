/*
 * printf.c - Minimal freestanding printf / vprintf / snprintf / vsnprintf.
 *
 * Supported conversions:
 *   %d, %i : signed 32-bit decimal (INT32_MIN safe, zero signed-overflow UB)
 *   %u     : unsigned 32-bit decimal
 *   %x, %X : unsigned 32-bit lowercase / uppercase hexadecimal
 *   %p     : 32-bit pointer formatted as 0x<hex>
 *   %s     : NUL-terminated string (NULL safely prints "(null)")
 *   %c     : single character
 *   %%     : literal '%'
 *
 * Supported flags & modifiers:
 *   '-'    : left-align within field width
 *   '0'    : zero-pad numeric conversions on the left
 *   width  : decimal minimum field width (e.g., %08x, %6d, %-12s)
 *   'l','z': 32-bit length modifiers on RV32 ilp32 (%ld, %lu, %lx, %zu, %zx)
 *
 * Toolchain red line:
 *   Strictly 32-bit arithmetic ONLY (divu / remu / shifts). ZERO 64-bit
 *   division or modulo (__divdi3 / __udivdi3 are never emitted).
 */
#include "libc.h"

typedef struct {
    char  *buf;
    size_t size;
    size_t pos;
    int    to_putchar;
} fmt_sink_t;

static void sink_putc(fmt_sink_t *sink, char c) {
    if (sink->to_putchar) {
        __libc_putchar(c);
    } else if (sink->buf != NULL && sink->size > 0u && (sink->pos + 1u) < sink->size) {
        sink->buf[sink->pos] = c;
    }
    sink->pos++;
}

static void sink_emit_padded(fmt_sink_t *sink,
                             const char *prefix, size_t prefix_len,
                             const char *body, size_t body_len,
                             size_t width, int left_align, int zero_pad) {
    size_t total = prefix_len + body_len;
    size_t pad = (width > total) ? (width - total) : 0u;

    if (!left_align && !zero_pad) {
        for (size_t i = 0; i < pad; i++) {
            sink_putc(sink, ' ');
        }
    }
    for (size_t i = 0; i < prefix_len; i++) {
        sink_putc(sink, prefix[i]);
    }
    if (!left_align && zero_pad) {
        for (size_t i = 0; i < pad; i++) {
            sink_putc(sink, '0');
        }
    }
    for (size_t i = 0; i < body_len; i++) {
        sink_putc(sink, body[i]);
    }
    if (left_align) {
        for (size_t i = 0; i < pad; i++) {
            sink_putc(sink, ' ');
        }
    }
}

static void fmt_u32_dec(fmt_sink_t *sink, uint32_t uval,
                        const char *prefix, size_t prefix_len,
                        size_t width, int left_align, int zero_pad) {
    char rev[12];
    char digits[12];
    size_t n = 0;

    if (uval == 0u) {
        digits[0] = '0';
        n = 1u;
    } else {
        while (uval != 0u) {
            uint32_t q = uval / 10u;
            uint32_t r = uval - (q * 10u);
            rev[n++] = (char)('0' + r);
            uval = q;
        }
        for (size_t i = 0; i < n; i++) {
            digits[i] = rev[n - 1u - i];
        }
    }

    sink_emit_padded(sink, prefix, prefix_len, digits, n, width, left_align, zero_pad);
}

static void fmt_u32_hex(fmt_sink_t *sink, uint32_t uval, int upper,
                        const char *prefix, size_t prefix_len,
                        size_t width, int left_align, int zero_pad) {
    static const char hex_lo[] = "0123456789abcdef";
    static const char hex_hi[] = "0123456789ABCDEF";
    const char *alphabet = upper ? hex_hi : hex_lo;
    char rev[8];
    char digits[8];
    size_t n = 0;

    if (uval == 0u) {
        digits[0] = '0';
        n = 1u;
    } else {
        while (uval != 0u) {
            rev[n++] = alphabet[uval & 0xFu];
            uval >>= 4;
        }
        for (size_t i = 0; i < n; i++) {
            digits[i] = rev[n - 1u - i];
        }
    }

    sink_emit_padded(sink, prefix, prefix_len, digits, n, width, left_align, zero_pad);
}

static int format_core(fmt_sink_t *sink, const char *fmt, va_list ap) {
    if (fmt == NULL) {
        return 0;
    }

    const char *p = fmt;
    while (*p != '\0') {
        if (*p != '%') {
            sink_putc(sink, *p++);
            continue;
        }
        p++; /* skip '%' */
        if (*p == '\0') {
            break;
        }

        /* Parse flags ('-' and '0') */
        int left_align = 0;
        int zero_pad = 0;
        for (;;) {
            if (*p == '-') {
                left_align = 1;
                p++;
            } else if (*p == '0') {
                zero_pad = 1;
                p++;
            } else {
                break;
            }
        }
        if (left_align) {
            zero_pad = 0; /* C11: '-' overrides '0' */
        }

        /* Parse optional decimal field width (capped to avoid overflow) */
        size_t width = 0;
        while (*p >= '0' && *p <= '9') {
            size_t digit = (size_t)(*p - '0');
            if (width < 4096u) {
                width = width * 10u + digit;
            }
            p++;
        }

        /* Parse optional 32-bit length modifiers on RV32 ilp32 ('l' or 'z') */
        if (*p == 'l' || *p == 'z') {
            p++;
        }

        if (*p == '\0') {
            break;
        }

        char spec = *p++;
        switch (spec) {
        case 'd':
        case 'i': {
            int32_t val = (int32_t)va_arg(ap, int);
            char prefix[1];
            size_t prefix_len = 0;
            uint32_t uval;
            if (val < 0) {
                prefix[0] = '-';
                prefix_len = 1u;
                /* Unsigned negation avoids signed overflow on INT32_MIN. */
                uval = 0u - (uint32_t)val;
            } else {
                uval = (uint32_t)val;
            }
            fmt_u32_dec(sink, uval, prefix, prefix_len, width, left_align, zero_pad);
            break;
        }
        case 'u': {
            uint32_t uval = (uint32_t)va_arg(ap, unsigned int);
            fmt_u32_dec(sink, uval, "", 0u, width, left_align, zero_pad);
            break;
        }
        case 'x': {
            uint32_t uval = (uint32_t)va_arg(ap, unsigned int);
            fmt_u32_hex(sink, uval, 0, "", 0u, width, left_align, zero_pad);
            break;
        }
        case 'X': {
            uint32_t uval = (uint32_t)va_arg(ap, unsigned int);
            fmt_u32_hex(sink, uval, 1, "", 0u, width, left_align, zero_pad);
            break;
        }
        case 'p': {
            uint32_t uval = (uint32_t)(uintptr_t)va_arg(ap, void *);
            fmt_u32_hex(sink, uval, 0, "0x", 2u, width, left_align, zero_pad);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (s == NULL) {
                s = "(null)";
            }
            size_t slen = strlen(s);
            sink_emit_padded(sink, "", 0u, s, slen, width, left_align, 0);
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            sink_emit_padded(sink, "", 0u, &c, 1u, width, left_align, 0);
            break;
        }
        case '%': {
            sink_putc(sink, '%');
            break;
        }
        default: {
            sink_putc(sink, '%');
            sink_putc(sink, spec);
            break;
        }
        }
    }

    return (int)sink->pos;
}

int vprintf(const char *fmt, va_list ap) {
    fmt_sink_t sink = {
        .buf = NULL,
        .size = 0u,
        .pos = 0u,
        .to_putchar = 1,
    };
    return format_core(&sink, fmt, ap);
}

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vprintf(fmt, ap);
    va_end(ap);
    return ret;
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    fmt_sink_t sink = {
        .buf = buf,
        .size = size,
        .pos = 0u,
        .to_putchar = 0,
    };
    int ret = format_core(&sink, fmt, ap);
    if (buf != NULL && size > 0u) {
        size_t term = (sink.pos < size) ? sink.pos : (size - 1u);
        buf[term] = '\0';
    }
    return ret;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return ret;
}
