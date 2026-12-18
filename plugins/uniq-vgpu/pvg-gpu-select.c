/* uniq-vgpu plugin: the physical GPU of the backend Session (contract in pvg-gpu-select.h). */
#include "pvg-gpu-select.h"

#include <errno.h>
#include <glib.h>
#include <stdlib.h>
#include <stdint.h>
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

int pvg_gpu_create_with_selector(const struct qmu_private_physical_gpu_v1 *api, const char *sel,
                                 void *(*create)(void *arg), void *arg, void **out)
{
    if (!out || !create) return -EINVAL;
    *out = NULL;
    if (!sel || !*sel) {
        *out = create(arg);
        return 0;
    }
    if (!api) return -ENOTSUP;               /* the instance cannot select: never the default GPU instead */
    if (!pvg_gpu_selector_valid(sel) || api->set_thread_selector(sel) != 0) return -EINVAL;
    *out = create(arg);
    (void)api->set_thread_selector(NULL);    /* the Session recorded it; nothing else on this thread inherits it */
    return 0;
}

void pvg_gpu_report_tokens(const struct qmu_physical_identity_v1 *id, char *buf, size_t len)
{
    if (!buf || !len) return;
    if (!id) {
        g_snprintf(buf, len, "gpu_uuid=? gpu_pci=? device_lost=?");
        return;
    }
    const uint8_t *u = id->device_uuid;
    char pci[24];
    if (id->has_pci) {
        g_snprintf(pci, sizeof pci, "%04x:%02x:%02x.%x", id->pci_domain, id->pci_bus, id->pci_device, id->pci_function);
    } else {
        g_strlcpy(pci, "none", sizeof pci);
    }
    g_snprintf(buf, len,
               "gpu_uuid=%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x gpu_pci=%s "
               "gpu_vendor=0x%04x gpu_device=0x%04x gpu_driver=%u/0x%08x device_lost=%u",
               u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15],
               pci, id->vendor_id, id->device_id, id->driver_id, id->driver_version, id->device_lost ? 1u : 0u);
}
