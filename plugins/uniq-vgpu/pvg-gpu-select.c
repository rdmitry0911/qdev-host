/* uniq-vgpu plugin: the physical GPU of the backend Session (contract in pvg-gpu-select.h). */
#include "pvg-gpu-select.h"

#include <errno.h>
#include <glib.h>
#include <stdlib.h>
#include <string.h>

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 1..max hex digits at *p; advances *p. */
static bool read_hex(const char **p, size_t max, unsigned long long *out)
{
    unsigned long long v = 0;
    size_t n = 0;
    while (n < max && hex_value(**p) >= 0) {
        v = v * 16 + (unsigned long long)hex_value(**p);
        (*p)++;
        n++;
    }
    if (!n) return false;
    *out = v;
    return true;
}

/* QMetal parse_pci: dddd:bb:dd.f or bb:dd.f, device <= 0x1f, function <= 7. */
static bool valid_pci(const char *text)
{
    size_t colons = 0;
    for (const char *q = text; *q; q++) colons += *q == ':';
    if (colons != 1 && colons != 2) return false;
    const char *p = text;
    unsigned long long domain = 0, bus = 0, dev = 0, fn = 0;
    if (colons == 2 && (!read_hex(&p, 8, &domain) || *p++ != ':')) return false;
    if (!read_hex(&p, 2, &bus) || *p++ != ':') return false;
    if (!read_hex(&p, 2, &dev) || *p++ != '.') return false;
    if (!read_hex(&p, 1, &fn) || *p != '\0') return false;
    return dev <= 0x1f && fn <= 7;
}

/* QMetal parse_uuid: 32 hex digits, plain or 8-4-4-4-12. */
static bool valid_uuid(const char *text)
{
    const size_t len = strlen(text);
    const bool dashed = len == 36;
    if (len != 32 && !dashed) return false;
    size_t nibbles = 0;
    for (size_t i = 0; i < len; i++) {
        if (dashed && (i == 8 || i == 13 || i == 18 || i == 23)) {
            if (text[i] != '-') return false;
            continue;
        }
        if (hex_value(text[i]) < 0) return false;
        nibbles++;
    }
    return nibbles == 32;
}

bool pvg_gpu_selector_valid(const char *sel)
{
    return !sel || !*sel || valid_pci(sel) || valid_uuid(sel);
}

int pvg_reload_target_split(const char *token, char **path_out, char **gpu_out)
{
    static const char suffix[] = ",gpu=";
    if (!path_out || !gpu_out) return -EINVAL;
    *path_out = NULL;
    *gpu_out = NULL;
    if (!token || !*token) return -EINVAL;
    const char *last = NULL;
    for (const char *q = strstr(token, suffix); q; q = strstr(q + 1, suffix)) last = q;
    if (!last) {
        *path_out = g_strdup(token);
        return 0;
    }
    const char *sel = last + sizeof(suffix) - 1;
    if (last == token || !*sel || !pvg_gpu_selector_valid(sel)) return -EINVAL;
    *path_out = g_strndup(token, (gsize)(last - token));
    *gpu_out = g_strdup(sel);
    return 0;
}

void pvg_gpu_selector_apply(const char *sel, char **prev_out)
{
    if (prev_out) {
        const char *old = getenv("QMU_GPU");
        *prev_out = old ? g_strdup(old) : NULL;
    }
    if (sel && *sel) setenv("QMU_GPU", sel, 1);
    else unsetenv("QMU_GPU");
}

int pvg_gpu_create_with_selector(const struct qmu_private_physical_gpu_v1 *api, const char *sel,
                                 void *(*create)(void *arg), void *arg, void **out)
{
    (void)api; (void)sel; (void)create; (void)arg;   /* RED */
    if (out) *out = NULL;
    return -EINVAL;
}

void pvg_gpu_report_tokens(const struct qmu_physical_identity_v1 *id, char *buf, size_t len)
{
    (void)id;   /* RED */
    if (buf && len) buf[0] = '\0';
}
