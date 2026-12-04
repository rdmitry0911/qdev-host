/* Candidate bounded printf domain. See qdp-log-format.h and the native
 * contract test; host-only wiring is under review and core wiring remains open. */
#define _GNU_SOURCE
#include "qdp-log-format.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <limits.h>
#include <sys/types.h>

#define F_MINUS (1u << 0)
#define F_PLUS  (1u << 1)
#define F_SPACE (1u << 2)
#define F_HASH  (1u << 3)
#define F_ZERO  (1u << 4)

enum Length { L_NONE, L_HH, L_H, L_L, L_LL, L_J, L_Z, L_T };
typedef struct FormatSpec {
    unsigned flags;
    int width, precision;
    bool width_present, width_arg, precision_arg;
    enum Length length;
    char conversion;
} FormatSpec;

static bool decimal(const char **cursor, int *out)
{
    const char *p = *cursor;
    unsigned value = 0;
    while (*p >= '0' && *p <= '9') {
        unsigned digit = (unsigned)(*p++ - '0');
        if (value > (QDP_FORMAT_INPUT_MAX - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    *out = (int)value;
    *cursor = p;
    return true;
}

/* p points just after '%'. Syntax is fully checked before any va_arg. */
static bool parse_spec(const char **cursor, FormatSpec *s)
{
    const char *p = *cursor;
    *s = (FormatSpec){ .precision = -1 };
    for (;;) {
        unsigned flag = *p == '-' ? F_MINUS : *p == '+' ? F_PLUS : *p == ' ' ? F_SPACE :
                        *p == '#' ? F_HASH : *p == '0' ? F_ZERO : 0;
        if (!flag) break;
        s->flags |= flag;
        ++p;
    }
    if (*p == '*') { s->width_present = s->width_arg = true; ++p; }
    else if (*p >= '1' && *p <= '9') { s->width_present = true; if (!decimal(&p, &s->width)) return false; }
    if (*p == '.') {
        ++p;
        if (*p == '*') { s->precision_arg = true; s->precision = 0; ++p; }
        else { s->precision = 0; if (!decimal(&p, &s->precision)) return false; }
    }
    if (*p == 'h') { ++p; s->length = *p == 'h' ? (++p, L_HH) : L_H; }
    else if (*p == 'l') { ++p; s->length = *p == 'l' ? (++p, L_LL) : L_L; }
    else if (*p == 'j') { ++p; s->length = L_J; }
    else if (*p == 'z') { ++p; s->length = L_Z; }
    else if (*p == 't') { ++p; s->length = L_T; }
    s->conversion = *p;
    if (!*p) return false;
    ++p;
    switch (s->conversion) {
    case 'd': case 'i':
        if (s->flags & F_HASH) return false;
        break;
    case 'u':
        if ((s->flags & (F_PLUS | F_SPACE | F_HASH)) || s->length == L_T) return false;
        break;
    case 'o': case 'x': case 'X':
        if ((s->flags & (F_PLUS | F_SPACE)) || s->length == L_T) return false;
        break;
    case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
        if (s->length != L_NONE && s->length != L_L) return false;
        if (!s->precision_arg && s->precision > 6) return false;
        break;
    case 's':
        if (s->length != L_NONE || (s->flags & ~F_MINUS)) return false;
        break;
    case 'c':
        if (s->length != L_NONE || (s->flags & ~F_MINUS) || s->precision >= 0) return false;
        break;
    case 'p':
        if (s->length != L_NONE || s->flags || s->width_present || s->precision >= 0) return false;
        break;
    case '%':
        if (s->length != L_NONE || s->flags || s->width_present || s->precision >= 0) return false;
        break;
    default: return false;
    }
    *cursor = p;
    return true;
}

static bool dynamic_spec(FormatSpec *s, va_list *args)
{
    if (s->width_arg) {
        int width = va_arg(*args, int);
        if (width == INT_MIN || width > (int)QDP_FORMAT_INPUT_MAX || width < -(int)QDP_FORMAT_INPUT_MAX) return false;
        if (width < 0) { s->flags |= F_MINUS; width = -width; }
        s->width = width;
    }
    if (s->precision_arg) {
        int precision = va_arg(*args, int);
        if (precision > (int)QDP_FORMAT_INPUT_MAX) return false;
        s->precision = precision < 0 ? -1 : precision;
    }
    if ((s->conversion == 'f' || s->conversion == 'F' || s->conversion == 'e' ||
         s->conversion == 'E' || s->conversion == 'g' || s->conversion == 'G') && s->precision > 6) return false;
    return true;
}

static bool skip_value(const FormatSpec *s, va_list *args)
{
    switch (s->conversion) {
    case 'd': case 'i':
        switch (s->length) {
        case L_L: (void)va_arg(*args, long); break;
        case L_LL: (void)va_arg(*args, long long); break;
        case L_J: (void)va_arg(*args, intmax_t); break;
        case L_Z: (void)va_arg(*args, ssize_t); break;
        case L_T: (void)va_arg(*args, ptrdiff_t); break;
        default: (void)va_arg(*args, int); break;
        } break;
    case 'u': case 'o': case 'x': case 'X':
        switch (s->length) {
        case L_L: (void)va_arg(*args, unsigned long); break;
        case L_LL: (void)va_arg(*args, unsigned long long); break;
        case L_J: (void)va_arg(*args, uintmax_t); break;
        case L_Z: (void)va_arg(*args, size_t); break;
        default: (void)va_arg(*args, unsigned int); break;
        } break;
    case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': (void)va_arg(*args, double); break;
    case 's': return va_arg(*args, const char *) != NULL;
    case 'c': (void)va_arg(*args, int); break;
    case 'p': (void)va_arg(*args, void *); break;
    default: break;
    }
    return true;
}

static bool validate(const char *fmt, va_list args)
{
    va_list copy;
    const char *p = fmt;
    bool ok = true;
    va_copy(copy, args);
    while (*p) {
        FormatSpec s;
        if (*p++ != '%') continue;
        if (!parse_spec(&p, &s) || !dynamic_spec(&s, &copy)) { ok = false; break; }
        if (!skip_value(&s, &copy)) { ok = false; break; }
    }
    va_end(copy);
    return ok;
}

static bool validate_syntax(const char *fmt)
{
    const char *p = fmt;
    while (*p) {
        FormatSpec s;
        if (*p++ == '%' && !parse_spec(&p, &s)) return false;
    }
    return true;
}

static void add(char *out, size_t *used, bool *oversize, const void *bytes, size_t len)
{
    size_t take = QDP_FORMAT_INPUT_MAX - *used;
    if (take > len) take = len;
    if (take) memcpy(out + *used, bytes, take);
    *used += take;
    if (take < len) *oversize = true;
}
static void padding(char *out, size_t *used, bool *oversize, size_t n)
{
    size_t take = QDP_FORMAT_INPUT_MAX - *used;
    if (take > n) take = n;
    memset(out + *used, ' ', take);
    *used += take;
    if (take < n) *oversize = true;
}

static void make_spec(char *out, const FormatSpec *s)
{
    char *p = out;
    *p++ = '%';
    if (s->flags & F_MINUS) *p++ = '-';
    if (s->flags & F_PLUS) *p++ = '+';
    if (s->flags & F_SPACE) *p++ = ' ';
    if (s->flags & F_HASH) *p++ = '#';
    if (s->flags & F_ZERO) *p++ = '0';
    if (s->width_present) p += sprintf(p, "%d", s->width);
    if (s->precision >= 0) { *p++ = '.'; p += sprintf(p, "%d", s->precision); }
    switch (s->length) {
    case L_HH: *p++ = 'h'; *p++ = 'h'; break;
    case L_H: *p++ = 'h'; break;
    case L_L: *p++ = 'l'; break;
    case L_LL: *p++ = 'l'; *p++ = 'l'; break;
    case L_J: *p++ = 'j'; break;
    case L_Z: *p++ = 'z'; break;
    case L_T: *p++ = 't'; break;
    default: break;
    }
    *p++ = s->conversion;
    *p = '\0';
}

#define PRINT_VALUE(type) do { type value = va_arg(copy, type); n = snprintf(tmp, sizeof(tmp), spec, value); } while (0)
void qdp_format_v1(char *out, qdp_format_result *result, const char *fmt, va_list args)
{
    char fmt_copy[QDP_FORMAT_INPUT_MAX + 1], tmp[QDP_FORMAT_INPUT_MAX + 1], spec[64];
    size_t fmt_len, used = 0, examined = 0;
    bool oversize = false, bad = false;
    const char *p;
    va_list copy;
    if (!result) return;
    *result = (qdp_format_result){ .status = QDP_FORMAT_DOMAIN, .total_len = QDP_FORMAT_TOTAL_UNKNOWN };
    if (!out || !fmt) return;
    out[0] = '\0';
    fmt_len = strnlen(fmt, QDP_FORMAT_INPUT_MAX + 1u);
    if (fmt_len > QDP_FORMAT_INPUT_MAX) return;
    memcpy(fmt_copy, fmt, fmt_len + 1);
    examined = fmt_len + 1;
    if (!validate_syntax(fmt_copy) || !validate(fmt_copy, args)) return;
    p = fmt_copy;
    va_copy(copy, args);
    while (*p && !oversize && !bad) {
        FormatSpec s;
        int n = 0;
        if (*p != '%') { add(out, &used, &oversize, p++, 1); continue; }
        ++p;
        if (!parse_spec(&p, &s) || !dynamic_spec(&s, &copy)) { bad = true; break; }
        if (s.conversion == '%') { add(out, &used, &oversize, "%", 1); continue; }
        if (s.conversion == 's') {
            const char *value = va_arg(copy, const char *);
            size_t limit = s.precision >= 0 ? (size_t)s.precision : QDP_FORMAT_INPUT_MAX + 1u;
            if (!value) { bad = true; break; }
            size_t len = strnlen(value, limit);
            size_t pad = s.width > 0 && (size_t)s.width > len ? (size_t)s.width - len : 0;
            examined += len + (len < limit ? 1u : 0u);
            if (!(s.flags & F_MINUS)) padding(out, &used, &oversize, pad);
            add(out, &used, &oversize, value, len);
            if (s.flags & F_MINUS) padding(out, &used, &oversize, pad);
            continue;
        }
        make_spec(spec, &s);
        switch (s.conversion) {
        case 'd': case 'i':
            switch (s.length) {
            case L_L: PRINT_VALUE(long); break;
            case L_LL: PRINT_VALUE(long long); break;
            case L_J: PRINT_VALUE(intmax_t); break;
            case L_Z: PRINT_VALUE(ssize_t); break;
            case L_T: PRINT_VALUE(ptrdiff_t); break;
            default: PRINT_VALUE(int); break;
            } break;
        case 'u': case 'o': case 'x': case 'X':
            switch (s.length) {
            case L_L: PRINT_VALUE(unsigned long); break;
            case L_LL: PRINT_VALUE(unsigned long long); break;
            case L_J: PRINT_VALUE(uintmax_t); break;
            case L_Z: PRINT_VALUE(size_t); break;
            default: PRINT_VALUE(unsigned int); break;
            } break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': PRINT_VALUE(double); break;
        case 'c': PRINT_VALUE(int); break;
        case 'p': PRINT_VALUE(void *); break;
        default: bad = true; break;
        }
        if (n < 0) { bad = true; break; }
        size_t length = (size_t)n;
        size_t present = length < sizeof(tmp) ? length : sizeof(tmp) - 1;
        add(out, &used, &oversize, tmp, present);
        if (length > present) oversize = true;
    }
    va_end(copy);
    if (bad) { out[0] = '\0'; return; }
    out[used] = '\0';
    result->kept_len = used;
    result->examined_bytes = examined;
    result->status = oversize ? QDP_FORMAT_OVERSIZE_UNKNOWN : QDP_FORMAT_COMPLETE;
    result->total_len = oversize ? QDP_FORMAT_TOTAL_UNKNOWN : used;
}
#undef PRINT_VALUE
