/*
 * uvg-record.c - UVGH v1 container (see uvg-record.h).  Compiled into the shim, every core and the tests; hidden
 * symbols, so co-resident copies never bind each other's.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "uvg-record.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t uvg_crc32(const void *data, size_t len)
{
    static uint32_t table[256];
    static int ready;
    const uint8_t *p = data;
    uint32_t c = 0xffffffffu;

    if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) {
                v = (v & 1) ? 0xedb88320u ^ (v >> 1) : v >> 1;
            }
            table[i] = v;   /* idempotent: concurrent first callers write the same values */
        }
        __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
    }
    for (size_t i = 0; i < len; i++) {
        c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    }
    return c ^ 0xffffffffu;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* ---------------------------------------------------------------------------------------------- writer */
void uvg_w_init(uvg_wbuf *w)
{
    memset(w, 0, sizeof(*w));
    w->tag_at = (size_t)-1;
}

void uvg_w_free(uvg_wbuf *w)
{
    free(w->p);
    uvg_w_init(w);
}

static uint8_t *w_room(uvg_wbuf *w, size_t n)
{
    if (w->oom) {
        return NULL;
    }
    if (w->len + n > w->cap) {
        size_t cap = w->cap ? w->cap : 256;
        uint8_t *p;

        while (cap < w->len + n) {
            cap *= 2;
        }
        p = realloc(w->p, cap);
        if (!p) {
            w->oom = true;
            return NULL;
        }
        w->p = p;
        w->cap = cap;
    }
    w->len += n;
    return w->p + w->len - n;
}

static void w_pad8(uvg_wbuf *w)
{
    size_t pad = (8 - (w->len & 7)) & 7;
    uint8_t *z = w_room(w, pad);

    if (z && pad) {
        memset(z, 0, pad);
    }
}

void uvg_w_begin(uvg_wbuf *w, uint32_t tag)
{
    uint8_t *h;

    if (w->tag_at != (size_t)-1) {
        uvg_w_end(w);
    }
    h = w_room(w, 8);
    if (!h) {
        return;
    }
    put_le32(h, tag);
    put_le32(h + 4, 0);
    w->tag_at = w->len - 8;
}

void uvg_w_end(uvg_wbuf *w)
{
    if (w->tag_at == (size_t)-1) {
        return;
    }
    if (!w->oom) {
        put_le32(w->p + w->tag_at + 4, (uint32_t)(w->len - w->tag_at - 8));
    }
    w->tag_at = (size_t)-1;
    w_pad8(w);
}

void uvg_p_u64(uvg_wbuf *w, uint64_t v)
{
    uint8_t *p = w_room(w, 8);

    if (p) {
        put_le32(p, (uint32_t)v);
        put_le32(p + 4, (uint32_t)(v >> 32));
    }
}

void uvg_p_bytes(uvg_wbuf *w, const void *src, uint32_t len)
{
    uint8_t *p = w_room(w, 4 + (size_t)len);

    if (p) {
        put_le32(p, len);
        if (len) {
            memcpy(p + 4, src, len);
        }
    }
}

void uvg_p_str(uvg_wbuf *w, const char *s)
{
    uvg_p_bytes(w, s ? s : "", s ? (uint32_t)strlen(s) : 0);
}

void uvg_w_tag(uvg_wbuf *w, uint32_t tag, const void *payload, uint32_t len)
{
    uint8_t *p;

    uvg_w_begin(w, tag);
    p = w_room(w, len);
    if (p && len) {
        memcpy(p, payload, len);
    }
    uvg_w_end(w);
}

int uvg_w_finish(uvg_wbuf *w, uint8_t **out, size_t *out_len)
{
    size_t body;
    uint8_t *f;

    uvg_w_end(w);
    body = w->len;
    f = w_room(w, UVGH_FOOTER_LEN);
    if (!f || w->oom || body > UINT32_MAX) {
        uvg_w_free(w);
        return -ENOMEM;
    }
    put_le32(f, UVGH_MAGIC);
    put_le16(f + 4, UVGH_VERSION);
    put_le16(f + 6, 0);
    put_le32(f + 8, (uint32_t)body);
    put_le32(f + 12, uvg_crc32(w->p, body));
    *out = w->p;
    *out_len = w->len;
    uvg_w_init(w);   /* ownership moved to *out */
    return 0;
}

/* ---------------------------------------------------------------------------------------------- reader */
int uvg_r_check(const uint8_t *p, size_t len, size_t *body_len, char *why, size_t whylen)
{
    const uint8_t *f;
    uint32_t body, off;

    if (!p || len < UVGH_FOOTER_LEN) {
        snprintf(why, whylen, "record shorter than its footer (%zu bytes)", len);
        return -EPROTO;
    }
    f = p + len - UVGH_FOOTER_LEN;
    if (get_le32(f) != UVGH_MAGIC) {
        snprintf(why, whylen, "record magic 0x%08x is not UVGH", get_le32(f));
        return -EPROTO;
    }
    if (get_le16(f + 4) != UVGH_VERSION) {
        snprintf(why, whylen, "record version %u, this reader knows %u", get_le16(f + 4), UVGH_VERSION);
        return -EPROTO;
    }
    if (get_le16(f + 6) != 0) {
        /* v1 declares the footer flags 0: a set flag is outside the v1 framing, never ignored */
        snprintf(why, whylen, "record footer flags 0x%x (v1 has none)", get_le16(f + 6));
        return -EPROTO;
    }
    body = get_le32(f + 8);
    if ((size_t)body != len - UVGH_FOOTER_LEN) {
        snprintf(why, whylen, "record body length %u, container holds %zu", body, len - UVGH_FOOTER_LEN);
        return -EPROTO;
    }
    if (uvg_crc32(p, body) != get_le32(f + 12)) {
        snprintf(why, whylen, "record CRC mismatch (0x%08x, footer 0x%08x)", uvg_crc32(p, body), get_le32(f + 12));
        return -EPROTO;
    }
    for (uint64_t o64 = 0; o64 < body; off = (uint32_t)o64) {
        uint64_t l;

        off = (uint32_t)o64;
        if ((uint64_t)body - o64 < 8) {
            snprintf(why, whylen, "record entry header at %u runs past the body", off);
            return -EPROTO;
        }
        l = get_le32(p + off + 4);
        /* the padded length, in 64 bits: never wraps */
        if (l + 8 + ((8 - (l & 7)) & 7) > (uint64_t)body - o64) {
            snprintf(why, whylen, "record tag 0x%08x at %u: length %u (padded) runs past the body", get_le32(p + off),
                     off, (uint32_t)l);
            return -EPROTO;
        }
        /* v1 pads each entry with zeros: a nonzero padding byte is outside the v1 framing */
        for (uint64_t k = l; k < ((l + 7) & ~(uint64_t)7); k++) {
            if (p[o64 + 8 + k] != 0) {
                snprintf(why, whylen, "record tag 0x%08x at %u: nonzero padding byte at payload offset %u",
                         get_le32(p + off), off, (unsigned)k);
                return -EPROTO;
            }
        }
        o64 += 8 + ((l + 7) & ~(uint64_t)7);
        if (o64 > body) {
            snprintf(why, whylen, "record padding runs past the body");
            return -EPROTO;
        }
    }
    *body_len = body;
    return 0;
}

int uvg_r_next(const uint8_t *body, size_t body_len, size_t *off, uvg_tag_view *t)
{
    uint32_t l;

    if (*off + 8 > body_len) {
        return 0;
    }
    t->tag = get_le32(body + *off);
    l = get_le32(body + *off + 4);
    if ((uint64_t)*off + 8 + l > body_len) {
        return 0;
    }
    t->len = l;
    t->payload = body + *off + 8;
    *off += 8 + (((size_t)l + 7) & ~(size_t)7);
    return 1;
}

bool uvg_r_find(const uint8_t *body, size_t body_len, uint32_t tag_id, uvg_tag_view *t)
{
    size_t off = 0;

    while (uvg_r_next(body, body_len, &off, t)) {
        if (UVG_TAG_ID(t->tag) == UVG_TAG_ID(tag_id)) {
            return true;
        }
    }
    return false;
}

int uvg_r_unique(const uint8_t *body, size_t body_len, char *why, size_t whylen)
{
    size_t off = 0;
    uvg_tag_view t;

    while (uvg_r_next(body, body_len, &off, &t)) {
        size_t off2 = off;
        uvg_tag_view u;

        while (uvg_r_next(body, body_len, &off2, &u)) {
            if (UVG_TAG_ID(u.tag) == UVG_TAG_ID(t.tag)) {
                snprintf(why, whylen, "record tag id 0x%x appears more than once", UVG_TAG_ID(t.tag));
                return -EPROTO;
            }
        }
    }
    return 0;
}

void uvg_f_init(uvg_fields *f, const uvg_tag_view *t)
{
    f->p = t ? t->payload : NULL;
    f->len = t ? t->len : 0;
    f->off = 0;
    f->bad = false;
    f->missing = false;
}

uint64_t uvg_f_req_u64(uvg_fields *f)
{
    if (f->off == f->len) {
        f->missing = true;
        return 0;
    }
    return uvg_f_u64(f, 0);
}

const uint8_t *uvg_f_req_bytes(uvg_fields *f, uint32_t *len)
{
    if (f->off == f->len) {
        f->missing = true;
        *len = 0;
        return NULL;
    }
    return uvg_f_bytes(f, len);
}

bool uvg_f_req_str(uvg_fields *f, char *buf, size_t bufsz)
{
    if (f->off == f->len) {
        f->missing = true;
        if (bufsz) {
            buf[0] = '\0';
        }
        return false;
    }
    return uvg_f_str(f, buf, bufsz);
}

bool uvg_f_ok(const uvg_fields *f)
{
    return !f->bad && !f->missing;
}

uint64_t uvg_f_u64(uvg_fields *f, uint64_t def)
{
    uint64_t v;

    if (f->off == f->len) {
        return def;   /* an older writer: the field is absent */
    }
    if (f->len - f->off < 8) {
        f->bad = true;
        f->off = f->len;
        return def;
    }
    v = (uint64_t)get_le32(f->p + f->off) | ((uint64_t)get_le32(f->p + f->off + 4) << 32);
    f->off += 8;
    return v;
}

const uint8_t *uvg_f_bytes(uvg_fields *f, uint32_t *len)
{
    uint32_t l;
    const uint8_t *p;

    *len = 0;
    if (f->off == f->len) {
        return NULL;
    }
    if (f->len - f->off < 4) {
        f->bad = true;
        f->off = f->len;
        return NULL;
    }
    l = get_le32(f->p + f->off);
    if ((uint64_t)l > f->len - f->off - 4) {
        f->bad = true;
        f->off = f->len;
        return NULL;
    }
    p = f->p + f->off + 4;
    f->off += 4 + (size_t)l;
    *len = l;
    return p;
}

bool uvg_f_str(uvg_fields *f, char *buf, size_t bufsz)
{
    uint32_t l;
    const uint8_t *p = uvg_f_bytes(f, &l);

    if (!bufsz) {
        return false;
    }
    buf[0] = '\0';
    if (!p) {
        return false;
    }
    if (l >= bufsz) {
        l = (uint32_t)bufsz - 1;
    }
    memcpy(buf, p, l);
    buf[l] = '\0';
    return true;
}

void uvg_r_digest(const uint8_t *body, size_t body_len, char *buf, size_t bufsz)
{
    size_t off = 0, n = 0;
    uvg_tag_view t;

    if (!bufsz) {
        return;
    }
    buf[0] = '\0';
    while (uvg_r_next(body, body_len, &off, &t) && n + 1 < bufsz) {
        int k = snprintf(buf + n, bufsz - n, "%s%x:%08x", n ? "," : "", t.tag, uvg_crc32(t.payload, t.len));

        if (k < 0 || (size_t)k >= bufsz - n) {
            buf[n] = '\0';
            break;
        }
        n += (size_t)k;
    }
}
