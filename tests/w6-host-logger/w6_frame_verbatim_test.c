/* FRAME/MAXIN native contract: retain literal single-line bytes, use bounded
 * newline-framed writes, and reconstruct arbitrary bytes by an explicit length
 * and newline count. Header spelling is this fixture's proposed protocol,
 * not a separately claimed owner requirement. The sink is a boundary double. */
#define main w6_prior_frame_fixture_main
#include "w6_frame_codec_native_test.c"
#undef main

static bool decode_verbatim(const Sink *s, unsigned char *out, size_t *out_len)
{
    size_t at = 0, used = 0;
    unsigned expected_part = 1;
    bool complete = false;
    static const char suffix[] = " [W6-END]\n";
    while (at < s->used) {
        char header[256];
        const char *end;
        size_t header_len;
        unsigned long long seq;
        unsigned part, more, len, nl;
        int consumed = 0;
        if (complete || s->bytes[at++] != '\n') return false;
        end = memmem(s->bytes + at, s->used - at, "] ", 2);
        if (!end || (header_len = (size_t)(end - (s->bytes + at)) + 1) >= sizeof(header)) return false;
        memcpy(header, s->bytes + at, header_len);
        header[header_len] = '\0';
        if (sscanf(header, "[W6 host level=2 seq=%llu part=%u more=%u len=%u nl=%u]%n",
                   &seq, &part, &more, &len, &nl, &consumed) != 5 ||
            consumed != (int)header_len || seq != 42 || part != expected_part++ || more > 1 ||
            len > QDP_LOG_INPUT_MAX || nl > QDP_LOG_INPUT_MAX) return false;
        at += header_len + 1;
        if (len > s->used - at || sizeof(suffix) - 1 > s->used - at - len ||
            memchr(s->bytes + at, '\n', len) ||
            memcmp(s->bytes + at + len, suffix, sizeof(suffix) - 1) ||
            used + len + nl > *out_len) return false;
        memcpy(out + used, s->bytes + at, len);
        used += len;
        memset(out + used, '\n', nl);
        used += nl;
        at += len + sizeof(suffix) - 1;
        complete = !more;
    }
    *out_len = used;
    return complete;
}

int main(void)
{
    static const char literal[] = "qdev-host: [ERROR] path=C:\\work\\item";
    static const unsigned char mixed[] = "a\0b [W6-END] [W6 forged] \\\n\nnext\0tail";
    unsigned char long_input[8204], decoded[QDP_LOG_RECORD_MAX];
    Sink plain = { .bound = 512, .shape_ok = true };
    Sink hostile = { .bound = 512, .shape_ok = true };
    Sink long_sink = { .bound = 512, .shape_ok = true };
    Sink short_sink = { .bound = 512, .shape_ok = true, .fault = 2 };
    qdp_log_frame_result r;
    size_t n;

    r = qdp_log_frame_emit(write_sink, &plain, plain.bound, "host level=2", 42, literal, sizeof(literal) - 1);
    n = sizeof(decoded);
    check(r.written == 1 && !r.dropped && plain.shape_ok &&
          memmem(plain.bytes, plain.used, literal, sizeof(literal) - 1) &&
          decode_verbatim(&plain, decoded, &n) && n == sizeof(literal) - 1 && !memcmp(decoded, literal, n),
          "single-line bracket and backslash bytes remain literal and decode exactly");

    r = qdp_log_frame_emit(write_sink, &hostile, hostile.bound, "host level=2", 42, mixed, sizeof(mixed) - 1);
    n = sizeof(decoded);
    check(r.written >= 2 && !r.dropped && hostile.shape_ok &&
          decode_verbatim(&hostile, decoded, &n) && n == sizeof(mixed) - 1 && !memcmp(decoded, mixed, n),
          "embedded NUL, newlines and marker text reconstruct exactly");

    memset(long_input, 'x', sizeof(long_input));
    memcpy(long_input + 1000, "[ERROR]\\path\n\n", sizeof("[ERROR]\\path\n\n") - 1);
    r = qdp_log_frame_emit(write_sink, &long_sink, long_sink.bound, "host level=2", 42,
                           long_input, sizeof(long_input));
    n = sizeof(decoded);
    check(r.written > 1 && !r.dropped && long_sink.shape_ok &&
          decode_verbatim(&long_sink, decoded, &n) && n == sizeof(long_input) && !memcmp(decoded, long_input, n),
          "all long-record writes fit the atomic bound and reconstruct in order");

    Sink malformed = hostile;
    char *length_field = memmem(malformed.bytes, malformed.used, "len=", 4);
    bool changed = length_field && (size_t)(length_field - malformed.bytes) + 9 <= malformed.used;
    if (changed) memcpy(length_field + 4, "99999", 5);
    n = sizeof(decoded);
    check(changed && !decode_verbatim(&malformed, decoded, &n),
          "marker text inside data is not accepted as a terminator when the length is invalid");

    r = qdp_log_frame_emit(write_sink, &short_sink, short_sink.bound, "host level=2", 42,
                           literal, sizeof(literal) - 1);
    n = sizeof(decoded);
    check(r.positive_short == 1 && r.dropped && short_sink.calls == 1 &&
          !decode_verbatim(&short_sink, decoded, &n),
          "a positive short is counted and a truncated marker is not a valid frame");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
