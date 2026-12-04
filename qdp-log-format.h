/* Candidate bounded printf-domain interface. A DOMAIN result is not a
 * formatted prefix: the caller counts/drops the input, emits its fixed marker
 * to the selected sink, and records health unavailable. */
#ifndef QDP_LOG_FORMAT_H
#define QDP_LOG_FORMAT_H
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define QDP_FORMAT_INPUT_MAX 16384u
#define QDP_FORMAT_TOTAL_UNKNOWN UINT64_MAX

enum qdp_format_status {
    QDP_FORMAT_COMPLETE = 0,
    QDP_FORMAT_OVERSIZE_EXACT = 1,
    QDP_FORMAT_OVERSIZE_UNKNOWN = 2,
    QDP_FORMAT_DOMAIN = 3,
};
typedef struct qdp_format_result {
    enum qdp_format_status status;
    size_t kept_len;
    uint64_t total_len;
    size_t examined_bytes; /* recorded source/format scan bytes, not total work */
} qdp_format_result;

/* Input must satisfy the C va_list type contract for its format. The output
 * buffer has QDP_FORMAT_INPUT_MAX+1 bytes and must not overlap fmt or any
 * input string (the usual printf nonoverlap precondition). It may contain
 * embedded NUL; use kept_len, not strlen. On DOMAIN kept_len=0 and no health
 * is inferred. examined_bytes is not a total-work measurement. */
#if defined(QDP_FORMAT_OPTIONAL) && defined(__GNUC__)
__attribute__((weak))
#endif
void qdp_format_v1(char *out, qdp_format_result *result, const char *fmt, va_list args);
#endif
