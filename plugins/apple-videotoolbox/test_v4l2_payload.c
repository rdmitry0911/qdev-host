/*
 * test_v4l2_payload.c - backend=v4l2 (vtpv_v4l2) on recorded payloads against a live V4L2 stateful decoder
 * (the arm64 laptop's iris VPU). No libavcodec: it runs on the target host with the plugin's own sources.
 *
 *   test-v4l2-payload DEVICE PAYLOAD_DIR[:refuse]...
 *     PAYLOAD_DIR: the gva-payload layout (codec.txt "avc1 W H N", record.bin avcC, samples.bin, md5.txt = the x86
 *     software libavcodec oracle per DECODE index), see test_lavc_payload.c.
 *     :refuse - the stream reorders pictures (its SPS has pic_order_cnt_type != 2): open_decoder must refuse it
 *     with VTPV_ERR_UNSUPPORTED before the device sees a byte (V4L2-ADMIT-01).
 *
 * Contracts (apple-virgl analysis/20261204-L22-LAPTOP-HW-VIDEO-PLAN.md B1):
 *  VT-V4L2-DECODE-01: every unit of an admitted payload, through the backend vtable exactly as the device calls it
 *    (open_decoder, decode -> surface id, vtpv_v4l2_get_frame -> planes), lands with the device's direct landing
 *    (vt_scatter_resolve + vt_land_planes, '420v' pool from output_format) into scattered guest pages; the landed
 *    packed cropped NV12 MD5 equals the oracle's for THAT decode index (one picture per unit, decode order, before
 *    the next unit is queued).
 *  VT-V4L2-ADMIT-01: a :refuse payload is refused at open; an admitted one opens.
 *  VT-V4L2-INBAND-01 (first admitted payload): a unit with only parameter sets (its record's SPS/PPS) -> VTPV_DROPPED
 *    and the stream then decodes bit-exact; a unit carrying a refused SPS in-band -> VTPV_ERR_UNSUPPORTED.
 *  VT-V4L2-SESSIONS-01 (first admitted payload): two sessions decoding the same stream interleaved unit by unit each
 *    land every picture bit-exact (surface ids distinct).
 * Exit 0 all PASS, 1 a failure, 77 the device is not available (nothing decoded; the admission part still runs).
 */
#define _GNU_SOURCE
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

/* ---- MD5 (RFC 1321), self-tested below ---- */
typedef struct { uint32_t a, b, c, d; uint64_t n; uint8_t buf[64]; } md5c;
static const uint32_t K[64] = {
 0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
 0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
 0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
 0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
static const uint8_t R[64] = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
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
        t = d; d = cc; cc = b; f += a + K[i] + w[g]; b += (f << R[i]) | (f >> (32 - R[i])); a = t;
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

static int failures, checks;
static void check(int ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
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

typedef struct payload {
    char dir[512], codec[8];
    int W, H, N, refuse;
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

static int load(payload *p, const char *arg)
{
    char path[1024];
    FILE *f;
    const char *colon = strrchr(arg, ':');
    size_t off = 0;
    int i;
    memset(p, 0, sizeof *p);
    p->refuse = colon && !strcmp(colon, ":refuse");
    snprintf(p->dir, sizeof p->dir, "%.*s", (int)(p->refuse ? (size_t)(colon - arg) : strlen(arg)), arg);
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

/* the first SPS of an avcC record (pointer + length), or NULL */
static const uint8_t *rec_sps(const payload *p, size_t *len)
{
    if (p->rl < 8 || (p->rec[5] & 0x1f) < 1) return NULL;
    *len = (size_t)p->rec[6] << 8 | p->rec[7];
    return 8 + *len <= p->rl ? p->rec + 8 : NULL;
}

/* ---- the guest surface: '420v' layout seen live (y_off 256, rows = width rounded to 64, CbCr after the luma),
 * guest pages in shuffled 4-page chunks (as test_lavc_payload) ---- */
typedef struct surf {
    uint8_t *ram; size_t ram_len, total, yoff, ystride, uvoff, uvstride;
    uint32_t np; uint64_t *pg; void **ptrs; size_t *runv; uint8_t *row;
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
    s->row = malloc(s->ystride + 4);
    s->geom = (vt_land_geom){ s->total, s->yoff, s->ystride, (uint32_t)W, (uint32_t)H, s->uvoff, s->uvstride,
                              (uint32_t)(W + 1) / 2, (uint32_t)(H + 1) / 2 };
}
static void surf_free(surf *s) { free(s->pg); free(s->ram); free(s->ptrs); free(s->runv); free(s->row); }

/* land the session's current picture the device's way and MD5 the packed cropped NV12; 0 ok */
static int land_md5(vtpv_v4l2 *v, uint32_t sid, surf *s, char *hex, uint32_t *w_out, uint32_t *h_out)
{
    vtpv_v4l2_frame fr;
    vt_land_rows lr;
    md5c m;
    size_t r;
    if (vtpv_v4l2_get_frame(v, sid, &fr) != VTPV_OK) return -1;
    int bpp = vt_land_bpp(fr.pixfmt, VTPV_CV_420V);
    if (bpp != 1) return -2;
    for (size_t k = 0; k < s->ram_len; k++) s->ram[k] = (uint8_t)(k * 29u + 3u);
    if (vt_scatter_resolve(s->ptrs, s->runv, s->total, s->pg, s->np, PS, map_ram, s) != 0 ||
        vt_land_planes(s->ptrs, s->runv, PS, &s->geom, fr.plane[0], fr.stride[0], fr.plane[1], fr.stride[1],
                       fr.width, fr.height, 1, &lr) != 0 || lr.cropped)
        return -3;
    md5_init(&m);
    for (r = 0; r < fr.height; r++) {
        size_t o = s->yoff + s->ystride * r;
        for (size_t b = 0; b < fr.width; b++) s->row[b] = s->ram[s->pg[(o + b) / PS] + (o + b) % PS];
        md5_upd(&m, s->row, fr.width);
    }
    size_t cw = ((size_t)fr.width + 1) / 2 * 2, ch = ((size_t)fr.height + 1) / 2;
    for (r = 0; r < ch; r++) {
        size_t o = s->uvoff + s->uvstride * r;
        for (size_t b = 0; b < cw; b++) s->row[b] = s->ram[s->pg[(o + b) / PS] + (o + b) % PS];
        md5_upd(&m, s->row, cw);
    }
    md5_hex(&m, hex);
    *w_out = fr.width; *h_out = fr.height;
    return 0;
}

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

/* VT-V4L2-DECODE-01 / ADMIT-01 on one payload */
static void run_payload(vtpv_v4l2 *v, const vtpv_decoder_backend *be, payload *p)
{
    void *dec = NULL;
    int rc = be->open_decoder(v, VTPV_CODEC_H264, (uint32_t)p->W, (uint32_t)p->H, p->rec, p->rl, &dec);
    if (p->refuse) {
        check(rc == VTPV_ERR_UNSUPPORTED && !dec, "%s: reordering stream refused at open (rc %d, want %d)", p->dir, rc,
              VTPV_ERR_UNSUPPORTED);
        if (dec) be->close_decoder(dec);
        return;
    }
    check(rc == VTPV_OK && dec, "%s: open_decoder (rc %d)", p->dir, rc);
    if (!dec) return;
    check(be->output_format(dec) == VTPV_CV_420V, "%s: pool format '420v' (%#x)", p->dir, be->output_format(dec));
    surf s;
    surf_init(&s, p->W, p->H, 11);
    int ok = 0, pics = 0;
    double lat[MAXU], first = 0;
    for (int i = 0; i < p->N; i++) {
        vtpv_decoded_frame out;
        char hex[33] = "";
        uint32_t w = 0, h = 0;
        double t0 = now_ms();
        rc = be->decode(dec, p->smp + p->uoff[i], p->ulen[i], &out);
        lat[i] = now_ms() - t0;
        if (!i) first = lat[0];
        if (rc != VTPV_OK) { printf("  unit %d: decode rc %d\n", i, rc); continue; }
        pics++;
        int lr = land_md5(v, out.surface_id, &s, hex, &w, &h);
        if (lr || w != (uint32_t)p->W || h != (uint32_t)p->H || out.width != w || out.height != h) {
            printf("  unit %d: landing rc %d, %ux%u (frame %ux%u)\n", i, lr, w, h, out.width, out.height);
            continue;
        }
        if (!strcmp(hex, p->exp[i])) ok++;
        else if (i < 4 || getenv("PAYLOAD_VERBOSE")) printf("  unit %d: md5 %s != oracle %s\n", i, hex, p->exp[i]);
    }
    vtpv_v4l2_stats st;
    vtpv_v4l2_get_stats(dec, &st);
    be->close_decoder(dec);
    surf_free(&s);
    qsort(lat + 1, (size_t)(p->N - 1), sizeof(double), cmp_d);
    check(ok == p->N && pics == p->N && !st.foreign && !st.timeouts && !st.reopens,
          "%s: VT-V4L2-DECODE-01 %dx%d pictures %d/%d, md5==oracle %d/%d in decode order, one per unit before the next "
          "(foreign %u, timeouts %u, reopens %u); latency unit0 %.2f ms, steady median %.2f max %.2f ms",
          p->dir, p->W, p->H, pics, p->N, ok, p->N, st.foreign, st.timeouts, st.reopens, first,
          p->N > 1 ? lat[1 + (p->N - 1) / 2] : 0.0, p->N > 1 ? lat[p->N - 1] : 0.0);
}

/* VT-V4L2-INBAND-01 */
static void run_inband(vtpv_v4l2 *v, const vtpv_decoder_backend *be, payload *p, const payload *refused)
{
    void *dec = NULL;
    uint8_t *ps = malloc(p->rl + 16);
    size_t pl = 0, q = 5, sl = 0;
    int n, i, rc, ok = 0;
    vtpv_decoded_frame out;
    /* the record's SPS/PPS as one length-prefixed unit (4-byte lengths: the gva-payload records use NAL length 4) */
    for (int pass = 0; pass < 2 && q < p->rl; pass++) {
        n = pass ? p->rec[q] : (p->rec[q] & 0x1f);
        q++;
        for (i = 0; i < n; i++) {
            size_t l = (size_t)p->rec[q] << 8 | p->rec[q + 1];
            q += 2;
            ps[pl] = (uint8_t)(l >> 24); ps[pl + 1] = (uint8_t)(l >> 16); ps[pl + 2] = (uint8_t)(l >> 8); ps[pl + 3] = (uint8_t)l;
            memcpy(ps + pl + 4, p->rec + q, l);
            pl += 4 + l; q += l;
        }
    }
    if ((p->rec[4] & 3) != 3) { check(0, "inband: the record's NAL length size is not 4"); free(ps); return; }
    rc = be->open_decoder(v, VTPV_CODEC_H264, (uint32_t)p->W, (uint32_t)p->H, p->rec, p->rl, &dec);
    if (rc != VTPV_OK) { check(0, "inband: open_decoder rc %d", rc); free(ps); return; }
    rc = be->decode(dec, ps, pl, &out);
    check(rc == VTPV_DROPPED, "VT-V4L2-INBAND-01: a unit with only SPS/PPS -> VTPV_DROPPED (rc %d)", rc);
    surf s;
    surf_init(&s, p->W, p->H, 5);
    for (i = 0; i < p->N; i++) {
        char hex[33] = "";
        uint32_t w, h;
        if (be->decode(dec, p->smp + p->uoff[i], p->ulen[i], &out) == VTPV_OK &&
            !land_md5(v, out.surface_id, &s, hex, &w, &h) && !strcmp(hex, p->exp[i]))
            ok++;
    }
    check(ok == p->N, "VT-V4L2-INBAND-01: after the parameter-set unit every picture md5==oracle (%d/%d)", ok, p->N);
    const uint8_t *bad = refused ? rec_sps(refused, &sl) : NULL;
    if (bad) {
        uint8_t *u = malloc(sl + 4 + p->ulen[0]);
        u[0] = (uint8_t)(sl >> 24); u[1] = (uint8_t)(sl >> 16); u[2] = (uint8_t)(sl >> 8); u[3] = (uint8_t)sl;
        memcpy(u + 4, bad, sl);
        memcpy(u + 4 + sl, p->smp + p->uoff[0], p->ulen[0]);
        vtpv_v4l2_stats a, b;
        vtpv_v4l2_get_stats(dec, &a);
        rc = be->decode(dec, u, sl + 4 + p->ulen[0], &out);
        vtpv_v4l2_get_stats(dec, &b);
        check(rc == VTPV_ERR_UNSUPPORTED && b.pictures == a.pictures && b.reopens == a.reopens,
              "VT-V4L2-INBAND-01: an in-band SPS with pic_order_cnt_type != 2 -> VTPV_ERR_UNSUPPORTED, nothing decoded (rc %d)", rc);
        free(u);
    } else {
        printf("(no :refuse payload given: the in-band refusal case not run)\n");
    }
    be->close_decoder(dec);
    surf_free(&s);
    free(ps);
}

/* VT-V4L2-SESSIONS-01 */
static void run_two(vtpv_v4l2 *v, const vtpv_decoder_backend *be, payload *p)
{
    void *a = NULL, *b = NULL;
    int ok[2] = { 0, 0 }, i, k;
    uint32_t ids[2] = { 0, 0 };
    if (be->open_decoder(v, VTPV_CODEC_H264, (uint32_t)p->W, (uint32_t)p->H, p->rec, p->rl, &a) != VTPV_OK ||
        be->open_decoder(v, VTPV_CODEC_H264, (uint32_t)p->W, (uint32_t)p->H, p->rec, p->rl, &b) != VTPV_OK) {
        check(0, "VT-V4L2-SESSIONS-01: two sessions open");
        if (a) be->close_decoder(a);
        if (b) be->close_decoder(b);
        return;
    }
    surf s;
    surf_init(&s, p->W, p->H, 7);
    for (i = 0; i < p->N; i++) {
        for (k = 0; k < 2; k++) {
            vtpv_decoded_frame out;
            char hex[33] = "";
            uint32_t w, h;
            if (be->decode(k ? b : a, p->smp + p->uoff[i], p->ulen[i], &out) != VTPV_OK) continue;
            ids[k] = out.surface_id;
            if (!land_md5(v, out.surface_id, &s, hex, &w, &h) && !strcmp(hex, p->exp[i])) ok[k]++;
        }
    }
    check(ok[0] == p->N && ok[1] == p->N && ids[0] && ids[1] && ids[0] != ids[1],
          "VT-V4L2-SESSIONS-01: two sessions interleaved unit by unit: md5==oracle %d/%d and %d/%d, surface ids %u/%u",
          ok[0], p->N, ok[1], p->N, ids[0], ids[1]);
    be->close_decoder(a);
    be->close_decoder(b);
    surf_free(&s);
}

int main(int argc, char **argv)
{
    static payload pl[8];
    int np = 0, i, first_ok = -1, first_ref = -1;
    vtpv_v4l2 *v = NULL;
    char err[256] = "";
    const vtpv_decoder_backend *be = vtpv_v4l2_backend();
    double t0 = now_ms();

    if (argc < 3) { fprintf(stderr, "usage: %s DEVICE PAYLOAD_DIR[:refuse]...\n", argv[0]); return 2; }
    {
        md5c m;
        char hex[33];
        md5_init(&m); md5_upd(&m, (const uint8_t *)"abc", 3); md5_hex(&m, hex);
        check(!strcmp(hex, "900150983cd24fb0d6963f7d28e17f72"), "MD5 self-test (RFC 1321 A.5 \"abc\")");
    }
    for (i = 2; i < argc && np < 8; i++) {
        if (load(&pl[np], argv[i]) != 0 || strcmp(pl[np].codec, "avc1")) { check(0, "%s: payload loads (avc1)", argv[i]); continue; }
        size_t sl = 0;
        const uint8_t *sps = rec_sps(&pl[np], &sl);
        const char *why = NULL;
        int a = sps ? vtpv_v4l2_h264_admit(sps, sl, &why) : -1;
        check(a == (pl[np].refuse ? 0 : 1), "%s: V4L2-ADMIT-01 on the record's SPS: %s%s%s", pl[np].dir,
              a == 1 ? "admitted" : a == 0 ? "refused" : "malformed", why ? " - " : "", why ? why : "");
        if (pl[np].refuse && first_ref < 0) first_ref = np;
        if (!pl[np].refuse && first_ok < 0) first_ok = np;
        np++;
    }
    if (vtpv_v4l2_open(argv[1], &v, err, sizeof err) != VTPV_OK) {
        printf("SKIP: %s: %s (admission checks above: %d/%d)\n", argv[1], err, checks - failures, checks);
        return failures ? 1 : 77;
    }
    {
        uint8_t buf[sizeof(vtpv_caps) + 4 * sizeof(vtpv_codec_cap)];
        vtpv_caps *c = (vtpv_caps *)buf;
        vtpv_codec_cap *cc = (vtpv_codec_cap *)(c + 1);
        int n = be->query_caps(v, c, sizeof buf);
        check(n == 1 && c->n_codecs == 1 && cc->codec == VTPV_CODEC_H264 && cc->can_decode && cc->max_width >= 1920 &&
              cc->max_height >= 1080 && cc->out_pixfmt == VTPV_PIXFMT_NV12,
              "%s: caps: H.264 decode only, max %ux%u, NV12", vtpv_v4l2_dev(v), cc->max_width, cc->max_height);
    }
    for (i = 0; i < np; i++) run_payload(v, be, &pl[i]);
    if (first_ok >= 0) {
        run_inband(v, be, &pl[first_ok], first_ref >= 0 ? &pl[first_ref] : NULL);
        run_two(v, be, &pl[first_ok]);
    }
    vtpv_v4l2_close(v);
    for (i = 0; i < np; i++) { free(pl[i].rec); free(pl[i].smp); }
    printf("%s: %d/%d checks, %.0f ms wall\n", failures ? "FAIL" : "PASS", checks - failures, checks, now_ms() - t0);
    return failures ? 1 : 0;
}
