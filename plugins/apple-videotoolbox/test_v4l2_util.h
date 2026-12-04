/*
 * test_v4l2_util.h - shared by the backend=v4l2 tests (test_v4l2_payload.c, test_v4l2_engine.c): an RFC 1321 MD5
 * (self-tested), the check counter, the gva-payload loader and the guest surface the device's direct landing writes
 * (vt_scatter_resolve + vt_land_planes into scattered 4 KiB guest pages, the '420v' layout seen live). Test-only;
 * not linked into the plugin.
 */
#ifndef TEST_V4L2_UTIL_H
#define TEST_V4L2_UTIL_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "vtpv_v4l2.h"
#include "vt_scatter.h"
#include "vt_land.h"

#define PS 4096u
#define MAXU 256

/* ---- MD5 (RFC 1321), self-tested in each test's main ---- */
typedef struct { uint32_t a, b, c, d; uint64_t n; uint8_t buf[64]; } md5c;
static const uint32_t MD5K[64] = {
 0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
 0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
 0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
 0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
static const uint8_t MD5R[64] = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                                 4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
static void md5_blk(md5c *c, const uint8_t *p)
{
    uint32_t w[16], a = c->a, b = c->b, cc = c->c, d = c->d, f, g, t;
    int i;
    for (i = 0; i < 16; i++) w[i] = p[i * 4] | p[i * 4 + 1] << 8 | p[i * 4 + 2] << 16 | (uint32_t)p[i * 4 + 3] << 24;
    for (i = 0; i < 64; i++) {
        if (i < 16) { f = (b & cc) | (~b & d); g = (uint32_t)i; }
        else if (i < 32) { f = (d & b) | (~d & cc); g = (5u * i + 1) & 15; }
        else if (i < 48) { f = b ^ cc ^ d; g = (3u * i + 5) & 15; }
        else { f = cc ^ (b | ~d); g = (7u * i) & 15; }
        t = d; d = cc; cc = b; f += a + MD5K[i] + w[g]; b += (f << MD5R[i]) | (f >> (32 - MD5R[i])); a = t;
    }
    c->a += a; c->b += b; c->c += cc; c->d += d;
}
static void md5_init(md5c *c) { c->a = 0x67452301; c->b = 0xefcdab89; c->c = 0x98badcfe; c->d = 0x10325476; c->n = 0; }
static void md5_upd(md5c *c, const uint8_t *p, size_t n)
{
    while (n) {
        size_t o = c->n & 63, k = 64 - o < n ? 64 - o : n;
        memcpy(c->buf + o, p, k); c->n += k; p += k; n -= k;
        if (!(c->n & 63)) md5_blk(c, c->buf);
    }
}
static void md5_hex(md5c *c, char *hex)
{
    uint64_t bits = c->n * 8;
    uint8_t pad = 0x80, z = 0, L[8];
    int i;
    md5_upd(c, &pad, 1);
    while ((c->n & 63) != 56) md5_upd(c, &z, 1);
    for (i = 0; i < 8; i++) L[i] = (uint8_t)(bits >> (8 * i));
    md5_upd(c, L, 8);
    uint32_t v[4] = { c->a, c->b, c->c, c->d };
    for (i = 0; i < 16; i++) sprintf(hex + 2 * i, "%02x", (v[i / 4] >> (8 * (i % 4))) & 0xff);
}
static int md5_selftest(void)
{
    md5c m;
    char hex[33];
    md5_init(&m); md5_upd(&m, (const uint8_t *)"abc", 3); md5_hex(&m, hex);
    return !strcmp(hex, "900150983cd24fb0d6963f7d28e17f72");
}

static int failures, checks;
static void check(int ok, const char *fmt, ...) __attribute__((format(printf, 2, 3), unused));
static void check(int ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("%s: ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
    checks++;
    failures += !ok;
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* ---- gva-payload (codec.txt "avc1 W H N", record.bin avcC, samples.bin, md5.txt = the x86 software oracle per
 * DECODE index; see test_lavc_payload.c) ---- */
typedef struct payload {
    char dir[512], codec[8];
    int W, H, N, refuse;
    int reorder;               /* ":reorder": a POC type != 2 stream, admitted only with decode order (V4L2-ADMIT-02) */
    char exp[MAXU][33];
    uint8_t *rec, *smp;
    size_t rl, sl;
    size_t uoff[MAXU], ulen[MAXU];
} payload;

static uint8_t *slurp(const char *dir, const char *name, size_t *n)
{
    char p[1024];
    FILE *f;
    uint8_t *b;
    long l;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    if (!(f = fopen(p, "rb"))) return NULL;
    fseek(f, 0, SEEK_END); l = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc((size_t)l + 1);
    if (b && fread(b, 1, (size_t)l, f) != (size_t)l) { free(b); b = NULL; }
    fclose(f);
    *n = (size_t)l;
    return b;
}

static int __attribute__((unused)) load(payload *p, const char *arg)
{
    char path[1024];
    FILE *f;
    const char *colon = strrchr(arg, ':');
    size_t off = 0;
    int i;
    memset(p, 0, sizeof *p);
    p->refuse = colon && !strcmp(colon, ":refuse");
    p->reorder = colon && !strcmp(colon, ":reorder");
    snprintf(p->dir, sizeof p->dir, "%.*s", (int)(p->refuse || p->reorder ? (size_t)(colon - arg) : strlen(arg)), arg);
    snprintf(path, sizeof path, "%s/codec.txt", p->dir);
    if (!(f = fopen(path, "r")) || fscanf(f, "%4s %d %d %d", p->codec, &p->W, &p->H, &p->N) != 4) {
        if (f) fclose(f);
        return -1;
    }
    fclose(f);
    if (p->N > MAXU) p->N = MAXU;
    snprintf(path, sizeof path, "%s/md5.txt", p->dir);
    if (!(f = fopen(path, "r"))) return -1;
    for (i = 0; i < p->N; i++) if (fscanf(f, "%32s", p->exp[i]) != 1) { fclose(f); return -1; }
    fclose(f);
    p->rec = slurp(p->dir, "record.bin", &p->rl);
    p->smp = slurp(p->dir, "samples.bin", &p->sl);
    if (!p->rec || !p->smp) return -1;
    for (i = 0; i < p->N; i++) {
        if (off + 4 > p->sl) return -1;
        p->ulen[i] = (size_t)p->smp[off] << 24 | (size_t)p->smp[off + 1] << 16 | (size_t)p->smp[off + 2] << 8 | p->smp[off + 3];
        p->uoff[i] = off + 4;
        off += 4 + p->ulen[i];
        if (off > p->sl) return -1;
    }
    return 0;
}

/* ---- the guest surface: '420v' layout seen live (y_off 256, rows = width rounded to 64, CbCr after the luma),
 * guest pages in shuffled 4-page chunks (as test_lavc_payload) ---- */
typedef struct surf {
    uint8_t *ram; size_t ram_len, total, yoff, ystride, uvoff, uvstride;
    uint32_t np, W, H; uint64_t *pg; void **ptrs; size_t *runv;
    vt_land_geom geom;
} surf;
static void *map_ram(void *ctx, uint64_t gpa, uint64_t len)
{
    surf *s = ctx;
    if (gpa + len > s->ram_len || gpa + len < gpa) return NULL;
    return s->ram + gpa;
}

static void surf_init(surf *s, int W, int H, unsigned seed)
{
    uint32_t nchunk, c, *perm;
    memset(s, 0, sizeof *s);
    s->W = (uint32_t)W; s->H = (uint32_t)H;
    s->ystride = ((size_t)W + 63) / 64 * 64; s->yoff = 256; s->uvoff = s->yoff + s->ystride * (size_t)H;
    s->uvstride = s->ystride;
    s->total = (s->uvoff + s->uvstride * (((size_t)H + 1) / 2) + PS - 1) / PS * PS;
    s->np = (uint32_t)(s->total / PS); nchunk = (s->np + 3) / 4;
    s->pg = malloc(sizeof(uint64_t) * s->np);
    perm = malloc(sizeof(uint32_t) * nchunk);
    for (c = 0; c < nchunk; c++) perm[c] = c;
    srand(seed);
    for (c = nchunk; c > 1; c--) { uint32_t j = (uint32_t)rand() % c, t = perm[c - 1]; perm[c - 1] = perm[j]; perm[j] = t; }
    for (uint32_t q = 0; q < s->np; q++) s->pg[q] = ((uint64_t)perm[q / 4] * 4 + q % 4 + 8) * PS;
    free(perm);
    s->ram_len = ((size_t)nchunk * 4 + 16) * PS;
    s->ram = malloc(s->ram_len);
    s->ptrs = malloc(sizeof(void *) * s->np);
    s->runv = malloc(sizeof(size_t) * s->np);
    s->geom = (vt_land_geom){ s->total, s->yoff, s->ystride, (uint32_t)W, (uint32_t)H, s->uvoff, s->uvstride,
                              (uint32_t)(W + 1) / 2, (uint32_t)(H + 1) / 2 };
}
static void surf_free(surf *s) { free(s->pg); free(s->ram); free(s->ptrs); free(s->runv); memset(s, 0, sizeof *s); }

/* The device's direct landing (apple-videotoolbox.c vt_land_direct: vt_get_planes -> vtpv_v4l2_get_frame, then
 * vt_land_bpp, vt_scatter_resolve, vt_land_planes) of surface sid's current picture into s; 0 ok. *fr gets the
 * picture. */
static int land_direct(vtpv_v4l2 *v, uint32_t sid, surf *s, vtpv_v4l2_frame *fr)
{
    vt_land_rows lr;
    if (vtpv_v4l2_get_frame(v, sid, fr) != VTPV_OK) return -1;
    int bpp = vt_land_bpp(fr->pixfmt, VTPV_CV_420V);
    if (bpp != 1) return -2;
    for (size_t k = 0; k < s->ram_len; k++) s->ram[k] = (uint8_t)(k * 29u + 3u);
    if (vt_scatter_resolve(s->ptrs, s->runv, s->total, s->pg, s->np, PS, map_ram, s) != 0 ||
        vt_land_planes(s->ptrs, s->runv, PS, &s->geom, fr->plane[0], fr->stride[0], fr->plane[1], fr->stride[1],
                       fr->width, fr->height, 1, &lr) != 0 || lr.cropped)
        return -3;
    return 0;
}

/* the guest's view of a landed w x h picture: packed NV12 (w*h luma, then ceil(h/2) rows of even(w) CbCr bytes)
 * read back from the scattered pages; returns its size (out NULL: size only) */
static size_t surf_packed(const surf *s, uint32_t w, uint32_t h, uint8_t *out)
{
    size_t n = 0, cw = ((size_t)w + 1) / 2 * 2, ch = ((size_t)h + 1) / 2;
    for (size_t r = 0; r < h; r++)
        for (size_t b = 0; b < w; b++, n++) {
            size_t o = s->yoff + s->ystride * r + b;
            if (out) out[n] = s->ram[s->pg[o / PS] + o % PS];
        }
    for (size_t r = 0; r < ch; r++)
        for (size_t b = 0; b < cw; b++, n++) {
            size_t o = s->uvoff + s->uvstride * r + b;
            if (out) out[n] = s->ram[s->pg[o / PS] + o % PS];
        }
    return n;
}

static void __attribute__((unused)) surf_md5(const surf *s, uint32_t w, uint32_t h, char *hex)
{
    size_t n = surf_packed(s, w, h, NULL);
    uint8_t *b = malloc(n);
    md5c m;
    surf_packed(s, w, h, b);
    md5_init(&m); md5_upd(&m, b, n); md5_hex(&m, hex);
    free(b);
}

#endif /* TEST_V4L2_UTIL_H */
