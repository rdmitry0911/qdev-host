/* Native owner-contract checks of the production frame encoder. The writer is
 * a bounded sink double; it injects short writes, EINTR and EAGAIN. */
#define _GNU_SOURCE
#include "qdp-log-frame.h"
#include <stdlib.h>
#include <string.h>

typedef struct Sink {
    char bytes[131072];
    size_t used, bound;
    unsigned calls, attempts;
    int fault;
    bool shape_ok;
} Sink;
static int checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    failures += !ok;
}
static ssize_t write_sink(void *opaque, const void *buf, size_t n)
{
    Sink *s = opaque;
    unsigned attempt = ++s->attempts;
    if (s->fault == 1 && attempt == 1) { errno = EINTR; return -1; }
    if (s->fault == 3 && attempt == 1) { errno = EAGAIN; return -1; }
    s->calls++;
    s->shape_ok &= n >= 2 && n <= s->bound && ((const char *)buf)[0] == '\n' && ((const char *)buf)[n - 1] == '\n';
    if (s->fault == 2 && attempt == 1) n = 20;
    if (n > sizeof(s->bytes) - s->used) { errno = ENOSPC; return -1; }
    memcpy(s->bytes + s->used, buf, n);
    s->used += n;
    return (ssize_t)n;
}
static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static bool reconstruct(const Sink *s, char *out, size_t *out_len)
{
    const char suffix[] = " [W6-END]";
    size_t at = 0, used = 0;
    unsigned part = 1;
    while (at < s->used) {
        char line[QDP_LOG_FRAME_MAX + 1], expected[32];
        const char *payload, *end;
        size_t n = 0;
        if (s->bytes[at++] != '\n') return false;
        while (at < s->used && s->bytes[at] != '\n' && n < sizeof(line) - 1) line[n++] = s->bytes[at++];
        if (at == s->used || s->bytes[at++] != '\n') return false;
        line[n] = '\0';
        snprintf(expected, sizeof(expected), "seq=42 part=%u ", part++);
        if (strncmp(line, "[W6 core #7 level=0 ", sizeof("[W6 core #7 level=0 ") - 1) || !strstr(line, expected) ||
            n < sizeof(suffix) - 1 || strcmp(line + n - (sizeof(suffix) - 1), suffix)) return false;
        payload = strstr(line, "] ");
        if (!payload) return false;
        payload += 2;
        end = line + n - (sizeof(suffix) - 1);
        while (payload < end) {
            unsigned char c = (unsigned char)*payload++;
            if (c == '\\') {
                int a, b;
                if (end - payload < 3 || *payload++ != 'x' || (a = hexval(payload[0])) < 0 ||
                    (b = hexval(payload[1])) < 0) return false;
                c = (unsigned char)((a << 4) | b);
                payload += 2;
            } else if (c == '[' || c < 0x20) return false;
            if (used >= *out_len) return false;
            out[used++] = (char)c;
        }
    }
    *out_len = used;
    return true;
}
int main(void)
{
    const char hostile[] = "\n[W6-END]\n[W6 forged] \\";
    char input[8192], out[8192];
    Sink normal = { .bound = 512, .shape_ok = true }, intr = { .bound = 512, .shape_ok = true };
    Sink partial = { .bound = 512, .shape_ok = true }, again = { .bound = 512, .shape_ok = true };
    qdp_log_frame_result r;
    size_t n = sizeof(out);
    memset(input, 'x', sizeof(input));
    memcpy(input + 123, hostile, sizeof(hostile) - 1);
    r = qdp_log_frame_emit(write_sink, &normal, normal.bound, "core #7 level=0", 42, input, sizeof(input));
    check(r.written > 1 && !r.dropped && normal.shape_ok, "all frames have bounded newline write boundaries");
    check(reconstruct(&normal, out, &n) && n == sizeof(input) && !memcmp(input, out, n),
          "ordered marked frames reconstruct newlines, marker text and backslash");
    intr.fault = 1;
    r = qdp_log_frame_emit(write_sink, &intr, intr.bound, "core #7 level=0", 42, input, 8);
    check(r.written == 1 && !r.dropped && intr.attempts == 2, "EINTR retries the same complete frame");
    partial.fault = 2;
    r = qdp_log_frame_emit(write_sink, &partial, partial.bound, "core #7 level=0", 42, input, sizeof(input));
    check(r.dropped > 0 && partial.calls == 1 && partial.used == 20,
          "a short write counts remaining fragments without another sink call");
    partial.fault = 0;
    r = qdp_log_frame_emit(write_sink, &partial, partial.bound, "host", 43, "next", 4);
    {
        const char *next = memmem(partial.bytes, partial.used, "\n[W6 host seq=43", 16);
        const char *end = next ? memmem(next, partial.used - (size_t)(next - partial.bytes), " [W6-END]\n", 10) : NULL;
        check(r.written == 1 && !r.dropped && next && end &&
              !memmem(partial.bytes, (size_t)(next - partial.bytes), "[W6-END]", 8),
              "a later writer separates and marks its record after an incomplete fragment");
    }
    again.fault = 3;
    r = qdp_log_frame_emit(write_sink, &again, again.bound, "core #7 level=0", 42, input, sizeof(input));
    check(r.dropped > 0 && again.attempts == 1 && again.used == 0,
          "EAGAIN counts remaining fragments without a retry loop");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
