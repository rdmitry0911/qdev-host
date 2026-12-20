/* display-verb: the control-socket "display <k> attach|detach" verb of a VM's gpu0r (L118 U6a); see display-verb.h.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "display-verb.h"

/* a whole decimal number in [lo, hi], the whole token */
static bool dec(const char *s, size_t n, unsigned long lo, unsigned long hi, unsigned long *out)
{
    if (!n || n > 10) return false;
    unsigned long v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (unsigned long)(s[i] - '0');
    }
    if (v < lo || v > hi) return false;
    *out = v;
    return true;
}

/* "<W>x<H>" with each side in [1, 65535] */
static bool size_pair(const char *s, size_t n, unsigned long *w, unsigned long *h)
{
    const char *x = memchr(s, 'x', n);
    return x && dec(s, (size_t)(x - s), 1, 65535, w) && dec(x + 1, n - (size_t)(x - s) - 1, 1, 65535, h);
}

/* "<W>x<H>@<Hz>": Hz a positive decimal number below 1000 */
static bool mode(const char *s, size_t n, qdp_display_mode *m)
{
    const char *at = memchr(s, '@', n);
    unsigned long w, h;
    if (!at || !size_pair(s, (size_t)(at - s), &w, &h)) return false;
    size_t hn = n - (size_t)(at - s) - 1;
    char hz[32];
    if (!hn || hn >= sizeof(hz)) return false;
    memcpy(hz, at + 1, hn);
    hz[hn] = 0;
    for (size_t i = 0; i < hn; i++)
        if (!((hz[i] >= '0' && hz[i] <= '9') || hz[i] == '.')) return false;
    char *end;
    double v = strtod(hz, &end);
    if (*end || !(v > 0.0) || v >= 1000.0) return false;
    m->width = (uint32_t)w;
    m->height = (uint32_t)h;
    m->refresh_hz = v;
    return true;
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* percent-decoded into out (at most QDP_DISPLAY_NAME_MAX - 1 bytes, no NUL byte) */
static bool name(const char *s, size_t n, char out[QDP_DISPLAY_NAME_MAX])
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '%') {
            if (i + 2 >= n) return false;        /* two hex digits follow */
            int hi = hexval(s[i + 1]), lo = hexval(s[i + 2]);
            if (hi < 0 || lo < 0) return false;
            c = (unsigned char)(hi << 4 | lo);
            i += 2;
        }
        if (!c || o + 1 >= QDP_DISPLAY_NAME_MAX) return false;
        out[o++] = (char)c;
    }
    out[o] = 0;
    return o > 0;
}

int display_verb_parse(const char *args, display_verb_t *v, const char **why)
{
    memset(v, 0, sizeof(*v));
    v->a.size = sizeof(v->a);
    v->a.modes = v->modes;
    const char *p = args ? args : "";
    const char *tok[8];
    size_t len[8];
    int nt = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (nt == 8) { *why = "too many words"; return -EINVAL; }
        const char *b = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        tok[nt] = b;
        len[nt++] = (size_t)(p - b);
    }
    unsigned long k;
    if (nt < 2) { *why = "a slot and attach, detach or status are needed"; return -EINVAL; }
    if (!dec(tok[0], len[0], 0, DISPLAY_VERB_SLOT_MAX, &k)) { *why = "the slot is a number 0..15"; return -EINVAL; }
    v->slot = (unsigned)k;
    if (len[1] == 6 && !memcmp(tok[1], "detach", 6)) {
        if (nt != 2) { *why = "detach takes no arguments"; return -EINVAL; }
        return 0;
    }
    if (len[1] == 6 && !memcmp(tok[1], "status", 6)) {   /* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE */
        if (nt != 2) { *why = "status takes no arguments"; return -EINVAL; }
        v->status = true;
        return 0;
    }
    if (!(len[1] == 6 && !memcmp(tok[1], "attach", 6))) { *why = "attach, detach or status"; return -EINVAL; }
    v->attach = true;
    if (nt < 3) { *why = "attach needs the mode list"; return -EINVAL; }
    /* the mode list: comma separated, no empty entry */
    const char *s = tok[2], *e = tok[2] + len[2];
    while (s <= e) {
        const char *c = memchr(s, ',', (size_t)(e - s));
        const char *end = c ? c : e;
        if (v->a.nmodes == QDP_DISPLAY_MODES_MAX) { *why = "more than 128 modes"; return -EINVAL; }
        if (!mode(s, (size_t)(end - s), &v->modes[v->a.nmodes])) { *why = "a mode is <W>x<H>@<Hz>"; return -EINVAL; }
        v->a.nmodes++;
        if (!c) break;
        s = c + 1;
    }
    bool mm = false, serial = false, nm = false;
    for (int i = 3; i < nt; i++) {
        const char *eq = memchr(tok[i], '=', len[i]);
        size_t kl = eq ? (size_t)(eq - tok[i]) : len[i], vl = eq ? len[i] - kl - 1 : 0;
        const char *val = eq ? eq + 1 : "";
        unsigned long w, h, n;
        if (kl == 2 && !memcmp(tok[i], "mm", 2) && !mm && eq && size_pair(val, vl, &w, &h)) {
            v->a.width_mm = (uint16_t)w;
            v->a.height_mm = (uint16_t)h;
            mm = true;
        } else if (kl == 6 && !memcmp(tok[i], "serial", 6) && !serial && eq && dec(val, vl, 0, UINT32_MAX, &n)) {
            v->a.has_serial = true;
            v->a.serial = (uint32_t)n;
            serial = true;
        } else if (kl == 4 && !memcmp(tok[i], "name", 4) && !nm && eq && name(val, vl, v->a.name)) {
            nm = true;
        } else {
            *why = "an option is mm=<W>x<H>, serial=<n> or name=<percent-encoded, at most 13 bytes>, each once";
            return -EINVAL;
        }
    }
    return 0;
}

const char *display_verb_kept_reply(const display_verb_t *v, char *buf, size_t len)
{
    snprintf(buf, len, "ok kept %u %u mode(s)", v->slot, v->a.nmodes);
    return buf;
}

const char *display_verb_status_word(const char *val, size_t vlen)
{
    static const char *const words[] = { "pending", "attached", "refused" };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++)
        if (vlen == strlen(words[i]) && !memcmp(val, words[i], vlen)) return words[i];
    return NULL;
}

const char *display_verb_reply(const display_verb_t *v, int r, char *buf, size_t len)
{
    if (r == 0 && v->attach) snprintf(buf, len, "ok attached %u %u mode(s)", v->slot, v->a.nmodes);
    else if (r == 0) snprintf(buf, len, "ok detached %u", v->slot);
    else if (r == -ENOENT) snprintf(buf, len, "err no-slot");
    else if (r == -ENOTCONN && !v->attach) snprintf(buf, len, "err not-attached");
    else if (r == -ENOTSUP) snprintf(buf, len, "err unsupported");
    else if (r == -ENODEV) snprintf(buf, len, "err stopped");
    else if (r == -EINVAL) snprintf(buf, len, "err invalid");
    else snprintf(buf, len, "err %s", strerror(r < 0 ? -r : EIO));
    return buf;
}
