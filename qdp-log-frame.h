/* W6 record framing: one complete, self-identifying line per bounded write.
 * Sink callbacks run only on a consumer; producer admission stays separate. */
#ifndef QDP_LOG_FRAME_H
#define QDP_LOG_FRAME_H
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#define QDP_LOG_INPUT_MAX 16384u
#define QDP_LOG_FRAME_MAX 4096u
#define QDP_LOG_RECORD_MAX (QDP_LOG_INPUT_MAX + 128u)

typedef ssize_t (*qdp_log_frame_write_fn)(void *opaque, const void *bytes, size_t len);
typedef bool (*qdp_log_frame_continue_fn)(void *opaque);
typedef struct qdp_log_frame_result {
    uint32_t written;
    uint32_t dropped; /* failed/remaining fragments; never delivery admission */
    uint32_t positive_short; /* actual short writes only */
    int error;
} qdp_log_frame_result;

/* identity is a bounded, internally generated writer/core/severity label.
 * bytes/len are caller-owned only for this call. Each successful sink call
 * starts and ends with newline and is at most bound bytes. Payload bytes other
 * than newline remain literal; explicit byte length and newline count allow a
 * reader to distinguish payload marker text and reconstruct embedded NULs
 * and newlines without interpreting a C string. */
static inline qdp_log_frame_result qdp_log_frame_emit_controlled(qdp_log_frame_write_fn write_once, void *opaque,
                                                                 qdp_log_frame_continue_fn can_start,
                                                                 size_t bound, const char *identity, uint64_t seq,
                                                                 const void *bytes, size_t len)
{
    static const char metadata[] = " more=0 len=00000 nl=00000] ";
    static const char suffix[] = " [W6-END]\n";
    const unsigned char *src = bytes;
    qdp_log_frame_result result = { 0 };
    size_t pos = 0;
    unsigned part = 0;
    bool discard = false;

    if (!write_once || !identity || (!src && len) || len > QDP_LOG_RECORD_MAX ||
        bound > QDP_LOG_FRAME_MAX || bound < 128 ||
        strnlen(identity, 97) > 96) {
        result.dropped = 1;
        result.error = EINVAL;
        return result;
    }
    do {
        char line[QDP_LOG_FRAME_MAX];
        size_t used, begin = pos, payload_len = 0, newlines = 0;
        char *more, *length_field, *newline_field;
        /* Pre-worker shutdown must not build the next body after expiry. */
        if (can_start && !can_start(opaque)) {
            result.dropped++;
            result.error = EAGAIN;
            return result;
        }
        int n = snprintf(line, bound, "\n[W6 %s seq=%" PRIu64 " part=%u",
                         identity, seq, ++part);
        if (n < 0 || (size_t)n + sizeof(metadata) - 1 + sizeof(suffix) - 1 > bound) {
            result.dropped++;
            result.error = EMSGSIZE;
            return result;
        }
        used = (size_t)n;
        memcpy(line + used, metadata, sizeof(metadata) - 1);
        more = line + used + sizeof(" more=") - 1;
        length_field = line + used + sizeof(" more=0 len=") - 1;
        newline_field = line + used + sizeof(" more=0 len=00000 nl=") - 1;
        used += sizeof(metadata) - 1;
        while (pos < len && src[pos] != '\n' && used + sizeof(suffix) - 1 < bound) {
            line[used++] = (char)src[pos];
            pos++;
            payload_len++;
        }
        while (pos < len && src[pos] == '\n') { pos++; newlines++; }
        if (pos == begin && pos < len) {
            result.dropped++;
            result.error = EMSGSIZE;
            return result;
        }
        *more = pos < len ? '1' : '0';
        for (int i = 4; i >= 0; --i) {
            length_field[i] = (char)('0' + payload_len % 10);
            newline_field[i] = (char)('0' + newlines % 10);
            payload_len /= 10;
            newlines /= 10;
        }
        memcpy(line + used, suffix, sizeof(suffix) - 1);
        used += sizeof(suffix) - 1;
        if (!discard) {
            ssize_t r;
            do { r = write_once(opaque, line, used); } while (r < 0 && errno == EINTR);
            if (r != (ssize_t)used) {
                if (r > 0) result.positive_short++;
                result.error = r < 0 ? errno : EIO;
                if (can_start) { result.dropped++; return result; }
                discard = true; /* never wait/retry a short write or EAGAIN */
            }
        }
        if (discard) result.dropped++;
        else result.written++;
    } while (pos < len);
    return result;
}

static inline qdp_log_frame_result qdp_log_frame_emit(qdp_log_frame_write_fn write_once, void *opaque,
                                                      size_t bound, const char *identity, uint64_t seq,
                                                      const void *bytes, size_t len)
{
    return qdp_log_frame_emit_controlled(write_once, opaque, NULL, bound, identity, seq, bytes, len);
}
#endif
