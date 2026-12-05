/* Native owner-domain checks: libc is the independent oracle only on finite,
 * valid, explicitly admitted formats. Out-of-domain cases have no guessed
 * output. No sink, host, guest, GPU, reload or health substitute is used. */
#define _GNU_SOURCE
#define QDP_FORMAT_OPTIONAL 1
#include "../../qdp-log-format.h"
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char output[QDP_FORMAT_INPUT_MAX + 1], expected[QDP_FORMAT_INPUT_MAX + 1];
static char long_text[QDP_FORMAT_INPUT_MAX + 17];
static char huge_text[1024 * 1024];
static size_t observed_huge_limit, observed_huge_calls;
extern size_t __real_strnlen(const char *, size_t);
size_t __wrap_strnlen(const char *text, size_t limit)
{
    if (text == huge_text) { observed_huge_limit = limit; observed_huge_calls++; }
    return __real_strnlen(text, limit);
}
static int checks, failures;
static void check(bool passed, const char *what)
{
    printf("%s %s\n", passed ? "PASS" : "FAIL", what);
    ++checks; failures += !passed;
}
static qdp_format_result render(const char *fmt, ...)
{
    qdp_format_result result;
    va_list ap;
    memset(output, '!', sizeof(output));
    memset(&result, 0, sizeof(result));
    va_start(ap, fmt); qdp_format_v1(output, &result, fmt, ap); va_end(ap);
    return result;
}
int main(void)
{
    qdp_format_result r;
    int n = 123, finite;
    if (!qdp_format_v1) { fputs("RED: bounded formatter is absent\n", stderr); return 1; }
    finite = snprintf(expected, sizeof(expected), "[%+08d][%#08x][%-12.5s][%.3f][%%]", -17, 0x42u, "abcdef", 2.5);
    r = render("[%+08d][%#08x][%-12.5s][%.3f][%%]", -17, 0x42u, "abcdef", 2.5);
    check(r.status == QDP_FORMAT_COMPLETE && r.kept_len == (size_t)finite && r.total_len == (uint64_t)finite &&
          !memcmp(output, expected, (size_t)finite), "finite numeric, flags, string precision and float match libc bytes");
    finite = snprintf(expected, sizeof(expected), "[QMU ERROR] Guest copy marked invalid while host invalid for id: %u", UINT_MAX);
    r = render("[QMU ERROR] Guest copy marked invalid while host invalid for id: %u", UINT_MAX);
    check(r.status == QDP_FORMAT_COMPLETE && r.kept_len == (size_t)finite && !memcmp(output, expected, (size_t)finite),
          "the source-qualified QMU numeric format preserves exact bytes");
    finite = snprintf(expected, sizeof(expected), "[%*.*s][%jd][%zu]", -8, 3, "abcdef", (intmax_t)-9, (size_t)12);
    r = render("[%*.*s][%jd][%zu]", -8, 3, "abcdef", (intmax_t)-9, (size_t)12);
    check(r.status == QDP_FORMAT_COMPLETE && r.kept_len == (size_t)finite && !memcmp(output, expected, (size_t)finite),
          "bounded dynamic width/precision and integer lengths match libc bytes");
    finite = snprintf(expected, sizeof(expected), "a%cb", 0);
    r = render("a%cb", 0);
    check(r.status == QDP_FORMAT_COMPLETE && r.kept_len == (size_t)finite && !memcmp(output, expected, (size_t)finite),
          "an admitted embedded NUL remains part of the kept byte body");
    memset(long_text, 'L', sizeof(long_text) - 1); long_text[sizeof(long_text) - 1] = '\0';
    r = render("%s", long_text);
    check(r.status == QDP_FORMAT_OVERSIZE_UNKNOWN && r.kept_len == QDP_FORMAT_INPUT_MAX &&
          r.total_len == QDP_FORMAT_TOTAL_UNKNOWN && output[0] == 'L' && output[QDP_FORMAT_INPUT_MAX - 1] == 'L',
          "long unbounded string preserves the exact kept prefix with unknown total");
    memset(huge_text, 'H', sizeof(huge_text) - 1); huge_text[sizeof(huge_text) - 1] = '\0';
    r = render("%s", huge_text);
    check(r.status == QDP_FORMAT_OVERSIZE_UNKNOWN && r.kept_len == QDP_FORMAT_INPUT_MAX &&
          observed_huge_calls == 1 && observed_huge_limit <= QDP_FORMAT_INPUT_MAX + 1u,
          "a valid megabyte string is scanned only through the observable bounded strnlen boundary");
    r = render("%s%s", long_text, (const char *)NULL);
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0,
          "an unqualified later NULL string rejects even after an oversize prefix");
    r = render("%.*s", (int)QDP_FORMAT_INPUT_MAX, long_text);
    check(r.status == QDP_FORMAT_COMPLETE && r.kept_len == QDP_FORMAT_INPUT_MAX &&
          r.total_len == QDP_FORMAT_INPUT_MAX && output[QDP_FORMAT_INPUT_MAX - 1] == 'L',
          "a precision-capped long string is exactly complete at the boundary");
    r = render("%*s", (int)QDP_FORMAT_INPUT_MAX + 1, long_text);
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0, "oversize dynamic width is rejected without a guessed prefix");
    r = render("%.*s", (int)QDP_FORMAT_INPUT_MAX + 1, long_text);
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0, "oversize dynamic precision is explicitly out of domain");
    r = render("%*s", INT_MIN, "x");
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0, "INT_MIN width is rejected without integer overflow");
    finite = snprintf(expected, sizeof(expected), "[%.*s]", -1, "abc");
    r = render("[%.*s]", -1, "abc");
    check(r.status == QDP_FORMAT_COMPLETE && r.kept_len == (size_t)finite && !memcmp(output, expected, (size_t)finite),
          "negative dynamic string precision is omitted as in libc");
    r = render("%.*f", 7, 1.0);
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0, "unqualified floating precision is explicitly rejected");
    r = render("prefix%n", &n);
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0 && n == 123, "percent-n is rejected without modifying its pointer");
    r = render("%1$d", 7);
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0, "positional formats are explicitly out of domain");
    r = render("%ls", L"wide");
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0, "wide strings are explicitly out of domain");
    r = render("bad%");
    check(r.status == QDP_FORMAT_DOMAIN && r.kept_len == 0, "malformed format is rejected without a guessed prefix");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
