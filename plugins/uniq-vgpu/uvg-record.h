/*
 * uvg-record.h - UVGH v1, the container of a uniq-vgpu core's hand-over record (UD-1 H-A, FIX_CANDIDATE section 2.4).
 *
 *   body   := entry*
 *   entry  := u32 tag | u32 len | payload[len] | zero pad to a multiple of 8
 *   footer := u32 magic "UVGH" | u16 version (1) | u16 flags (0) | u32 body length | u32 crc32 (IEEE, of the body)
 *
 * All little-endian.  tag bit 31 (UVG_TAG_MUST_UNDERSTAND): a reader that does not know the tag must refuse the
 * record; an unknown tag without it is skipped (and logged).  A version, length or CRC mismatch, nonzero footer flags
 * or a nonzero padding byte is a refusal, never silent (the v1 framing, ruling 20261203T131554Z item 5).  The QMetal Session blob (DSGP v2 + QMXT) travels as one opaque tag.
 *
 * Payloads are field lists: each field a u64 (uvg_p_u64) or a length-prefixed byte string (uvg_p_bytes), in an order
 * fixed per tag; a later writer appends fields, a reader takes the fields it knows and ignores the rest.  A field the
 * tag's v1 schema requires is read with uvg_f_req_* (absent = the record is refused); only a field a later version
 * appended is read with a versioned default (uvg_f_u64 def).  A tag id appears at most once (uvg_r_unique).  Plain C, no allocator but the caller's malloc/free (each core frees what it made).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef UVG_RECORD_H
#define UVG_RECORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UVG_TAG_MUST_UNDERSTAND  0x80000000u
#define UVG_TAG_ID(t)            ((t) & ~UVG_TAG_MUST_UNDERSTAND)
#define UVGH_MAGIC               0x48475655u   /* "UVGH" */
#define UVGH_VERSION             1u
#define UVGH_FOOTER_LEN          16u

uint32_t uvg_crc32(const void *data, size_t len);

/* ---------------------------------------------------------------------------------------------- writer */
typedef struct uvg_wbuf {
    uint8_t *p;
    size_t   len, cap;
    bool     oom;
    size_t   tag_at;       /* offset of the open tag's header, (size_t)-1 when none */
} uvg_wbuf;

void uvg_w_init(uvg_wbuf *w);
void uvg_w_free(uvg_wbuf *w);
/* a whole tag at once */
void uvg_w_tag(uvg_wbuf *w, uint32_t tag, const void *payload, uint32_t len);
/* or field by field: begin, uvg_p_*, end */
void uvg_w_begin(uvg_wbuf *w, uint32_t tag);
void uvg_p_u64(uvg_wbuf *w, uint64_t v);
void uvg_p_bytes(uvg_wbuf *w, const void *p, uint32_t len);
void uvg_p_str(uvg_wbuf *w, const char *s);
void uvg_w_end(uvg_wbuf *w);
/* append the footer; 0 and the container in *out (malloc'ed, the caller's to free), or -ENOMEM */
int  uvg_w_finish(uvg_wbuf *w, uint8_t **out, size_t *out_len);

/* ---------------------------------------------------------------------------------------------- reader */
typedef struct uvg_tag_view {
    uint32_t       tag;    /* with the must-understand bit */
    uint32_t       len;
    const uint8_t *payload;
} uvg_tag_view;

/* Footer (magic, version, flags 0, body length), CRC and entry framing (headers, padded lengths in 64 bits, zero
 * padding) of a whole container.  0 and the body length, or -EPROTO (why says what). */
int  uvg_r_check(const uint8_t *p, size_t len, size_t *body_len, char *why, size_t whylen);
/* The next entry of a checked body at *off: 1 (got *t), 0 (end). */
int  uvg_r_next(const uint8_t *body, size_t body_len, size_t *off, uvg_tag_view *t);
/* The first entry with this tag id (either must-understand state), or false. */
bool uvg_r_find(const uint8_t *body, size_t body_len, uint32_t tag_id, uvg_tag_view *t);

/* Every tag id at most once: 0, or -EPROTO naming the first repeated id (a record with two entries of one tag is
 * ambiguous and never adopted). */
int  uvg_r_unique(const uint8_t *body, size_t body_len, char *why, size_t whylen);

/* field reader over one payload */
typedef struct uvg_fields {
    const uint8_t *p;
    size_t         len, off;
    bool           bad;     /* a field ran past the payload */
    bool           missing; /* a required field (uvg_f_req_*) was absent */
} uvg_fields;

void uvg_f_init(uvg_fields *f, const uvg_tag_view *t);
/* the next u64; *present = false (value def) when the payload has no more fields */
uint64_t uvg_f_u64(uvg_fields *f, uint64_t def);
/* the next byte string (borrowed); NULL and *len = 0 when absent */
const uint8_t *uvg_f_bytes(uvg_fields *f, uint32_t *len);
/* the next string copied into buf (NUL-terminated, truncated to bufsz - 1); false when absent */
bool uvg_f_str(uvg_fields *f, char *buf, size_t bufsz);
/* Required fields (a v1 field every v1 writer writes): absent sets f->missing (value 0 / NULL / ""). */
uint64_t       uvg_f_req_u64(uvg_fields *f);
const uint8_t *uvg_f_req_bytes(uvg_fields *f, uint32_t *len);
bool           uvg_f_req_str(uvg_fields *f, char *buf, size_t bufsz);
/* every field read so far was present and well framed */
bool           uvg_f_ok(const uvg_fields *f);

/* "tag:crc32,..." of every entry (tag in hex with the MU bit, crc of its payload) into buf, for status/evidence. */
void uvg_r_digest(const uint8_t *body, size_t body_len, char *buf, size_t bufsz);

#endif /* UVG_RECORD_H */
