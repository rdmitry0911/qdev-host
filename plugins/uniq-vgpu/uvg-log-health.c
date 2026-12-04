/* Bounded byte health tap; no fmt/va_list assumptions. */
#define _GNU_SOURCE
#include "uvg-log-health.h"
#include "../../qdp-log-frame.h"
#include <string.h>

static const unsigned char *find_bytes(const unsigned char *body, size_t len,
                                       const char *needle, size_t needle_len)
{
    if (len < needle_len) return NULL;
    for (size_t i = 0; i <= len - needle_len; ++i)
        if (!memcmp(body + i, needle, needle_len)) return body + i;
    return NULL;
}

bool qdp_qmu_health_kept_v1(const void *input, size_t kept_len,
                            char *banner, size_t banner_cap, bool *restart)
{
    const unsigned char *body = input, *found;
    bool hit;
    if ((!body && kept_len) || kept_len > QDP_LOG_INPUT_MAX || (!banner && banner_cap) || !restart)
        return false;
    hit = find_bytes(body, kept_len, "gpuRestart", sizeof("gpuRestart") - 1) ||
          find_bytes(body, kept_len, "GPU_HANG", sizeof("GPU_HANG") - 1) ||
          find_bytes(body, kept_len, "gpu_hang", sizeof("gpu_hang") - 1);
    found = find_bytes(body, kept_len, "libmlapi built", sizeof("libmlapi built") - 1);
    if (found && banner_cap) {
        size_t available = kept_len - (size_t)(found - body), n = 0;
        while (n + 1 < banner_cap && n < available && found[n] != '\n' && found[n] != '\0') {
            banner[n] = (char)found[n];
            ++n;
        }
        banner[n] = '\0';
    }
    *restart = hit;
    return true;
}
