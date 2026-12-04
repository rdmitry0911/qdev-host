/*
 * test_v4l2_engine.c - backend=v4l2 (vtpv_v4l2) through its production code against a V4L2 boundary double
 * (test_v4l2_double.c, deterministic; no device), and through the AppleGVA session engine + decode worker the device
 * runs (aw_engine, vt_worker, vt_locked_backend) with the device's direct landing (vtpv_v4l2_get_frame ->
 * vt_scatter_resolve + vt_land_planes into scattered guest pages, as apple-videotoolbox.c vt_land_direct); with a
 * DEVICE argument the engine part also runs on that live V4L2 decoder with recorded payloads.
 *
 *   test-v4l2-engine                                  the double only
 *   test-v4l2-engine DEVICE PAYLOAD_A [PAYLOAD_B]     + the engine on the live device (gva-payload dirs, md5 oracle)
 *
 * Contracts (vtpv_v4l2.h; apple-virgl analysis/20261204-L22-LAPTOP-HW-VIDEO-PLAN.md B1 r2):
 *  V4L2-DOMAIN-01  frame-size range published (capped 4096), sizes outside refused; a discrete list / no
 *                  enumeration refused at device open; drain capability reported.
 *  V4L2-GEOM-01    nonzero compose origin + data_offset: the landed picture is exactly the rectangle; a payload short
 *                  of the rectangle fails that unit only; an odd origin / no compose rectangle: every unit fails,
 *                  bounded, nothing lands.
 *  VT-V4L2-SRC-01  mid-stream resolution change: the old sequence drained to LAST before CAPTURE is stopped, every
 *                  unit's picture at its own size.
 *  VT-V4L2-FATAL-01 POLLERR / OUTPUT dequeue error: the unit fails, one reopen, non-IDR units fail without device
 *                  work, the next IDR recovers; the reopened instance first gets the latest in-band PPS (not the
 *                  avcC one).
 *  VT-V4L2-DEFER-01 a decoder that holds pictures: drained per unit, every picture its own unit's, in decode order;
 *                  without drain support the unit fails within the bound.
 *  VT-V4L2-CARRY-01 carried non-picture units bounded at 64 KiB (TOO_LARGE, then decoding continues); a parameter set
 *                  over 1 KiB fails its unit.
 *  (B1 r5, the double's drain / resolution-change state from the iris driver source, test_v4l2_double.h)
 *  VT-V4L2-SRC-01  CAPTURE generations: classification before ownership, no picture of a retired pool published, no
 *                  buffer handed to the driver while the change's LAST is pending; QUALIFICATION HOLD: a drain the
 *                  firmware drops ends at the bound with one clean reset.
 *  VT-V4L2-ERR-01  an ERROR CAPTURE buffer fails its unit at once (no drain, no reset).
 *  VT-V4L2-RESYNC-01 / IDR-01 / V4L2-ADMIT-03  only a refused parameter set starts a resync; an admitted SPS in an
 *                  inter unit ends it; parameter sets of an inter unit waiting for an IDR are committed; a parameter
 *                  set after a slice is refused. CARRY-01: a refused picture unit empties the carry.
 *  V4L2-ADMIT-02   (B1b) without the display-delay controls a POC type 0 stream is refused at open without an
 *                  instance and an in-band one fails its unit; with them (accepted before OUTPUT STREAMON, on every
 *                  instance incl. a reopened one) it decodes, each unit's picture at once; a half-accepted or adjusted
 *                  pair is not decode order; a reordering session never decodes in display order.
 *  VT-V4L2-ENGINE-01 two sessions interleaved through the engine (sync and worker): one Demt per dfrm, decode order,
 *                  every landed picture exact (double) / md5 == oracle (live); distinct surfaces.
 *  VT-V4L2-ENGINE-02 terminal outcomes through the engine: a fatal unit and the units up to the next IDR get an error
 *                  Demt, a parameter-set unit a dropped Demt, the rest land exact; deferred pictures drained; no stall.
 * Exit 0 all PASS, 1 a failure.
 */
#define _GNU_SOURCE
#include "test_v4l2_util.h"
#include "test_v4l2_double.h"

#include <pthread.h>

#include "aw_session.h"
#include "aw_sbuf.h"
#include "aw_wire.h"
#include "vt_worker.h"

/* ---- synthetic H.264: SPS (profile 66, pic_order_cnt_type 2), PPS, slices of nonzero bytes; NAL length 4 ---- */
typedef struct bw { uint8_t b[256]; int pos; } bw;
static void wb(bw *w, uint32_t v, int n) { while (n--) { if ((v >> n) & 1) w->b[w->pos >> 3] |= (uint8_t)(0x80 >> (w->pos & 7)); w->pos++; } }
static void wue(bw *w, uint32_t v) { int n = 0; v++; for (uint32_t t = v; t > 1; t >>= 1) n++; wb(w, 0, n); wb(w, v, n + 1); }
static size_t nal_out(bw *w, uint8_t hdr, uint8_t *out)
{
    size_t n, o = 1;
    int z = 0;
    wb(w, 1, 1);                                           /* rbsp_stop_one_bit */
    n = (size_t)(w->pos + 7) / 8;
    out[0] = hdr;
    for (size_t i = 0; i < n; i++) {                       /* emulation prevention (7.4.1) */
        if (z >= 2 && w->b[i] <= 3) { out[o++] = 3; z = 0; }
        out[o++] = w->b[i];
        z = w->b[i] ? 0 : z + 1;
    }
    return o;
}
static size_t mk_sps(uint8_t *out, uint32_t W, uint32_t H, int poc)
{
    bw w; memset(&w, 0, sizeof w);
    uint32_t cw = (W + 15) / 16, ch = (H + 15) / 16;
    wb(&w, 66, 8); wb(&w, 0xC0, 8); wb(&w, 40, 8); wue(&w, 0);
    wue(&w, 0); wue(&w, (uint32_t)poc); if (poc == 0) wue(&w, 2);
    if (poc == 1) { wb(&w, 0, 1); wue(&w, 0); wue(&w, 0); wue(&w, 0); }   /* no cycle: se(0) = ue(0) */
    wue(&w, 1); wb(&w, 0, 1); wue(&w, cw - 1); wue(&w, ch - 1);
    wb(&w, 1, 1); wb(&w, 1, 1);                            /* frame_mbs_only, direct_8x8 */
    if (cw * 16 != W || ch * 16 != H) { wb(&w, 1, 1); wue(&w, 0); wue(&w, (cw * 16 - W) / 2); wue(&w, 0); wue(&w, (ch * 16 - H) / 2); }
    else wb(&w, 0, 1);
    wb(&w, 0, 1);                                          /* vui_parameters_present_flag */
    return nal_out(&w, 0x67, out);
}
static size_t mk_pps(uint8_t *out, int variant, size_t pad)
{
    bw w; memset(&w, 0, sizeof w);
    wue(&w, 0); wue(&w, 0); wb(&w, (uint32_t)variant, 8);
    size_t n = nal_out(&w, 0x68, out);
    for (size_t i = 0; i < pad; i++) out[n++] = (uint8_t)(0x55 + (i % 7));
    return n;
}
static size_t mk_slice(uint8_t *out, int idr, uint32_t seed, size_t n)
{
    out[0] = idr ? 0x65 : 0x41;
    for (size_t i = 1; i < n; i++) { seed = seed * 1103515245u + 12345u; out[i] = (uint8_t)(1 + (seed >> 16) % 255); }
    return n;
}
static size_t mk_sei(uint8_t *out, size_t n) { out[0] = 0x06; for (size_t i = 1; i < n; i++) out[i] = (uint8_t)(0x30 + i % 50); return n; }

typedef struct tunit { uint8_t *p; size_t n; int pic; uint32_t hash, w, h; } tunit;
typedef struct tstream { uint8_t rec[2048]; size_t rl; int n; tunit u[64]; uint32_t W, H, cw, ch; } tstream;

static void ts_init(tstream *s, uint32_t W, uint32_t H, int poc)
{
    uint8_t sps[64], pps[64];
    size_t sl = mk_sps(sps, W, H, poc), pl = mk_pps(pps, 0xA1, 0);
    memset(s, 0, sizeof *s);
    s->W = s->cw = W; s->H = s->ch = H;
    uint8_t *r = s->rec;
    r[0] = 1; r[1] = 66; r[2] = 0xC0; r[3] = 40; r[4] = 0xFF; r[5] = 0xE1;
    r[6] = (uint8_t)(sl >> 8); r[7] = (uint8_t)sl; memcpy(r + 8, sps, sl);
    size_t q = 8 + sl;
    r[q++] = 1; r[q++] = (uint8_t)(pl >> 8); r[q++] = (uint8_t)pl; memcpy(r + q, pps, pl);
    s->rl = q + pl;
}
/* a unit from up to 4 NALs (pointer, length); returns its index */
static int ts_add(tstream *s, const uint8_t *const *nal, const size_t *len, int k)
{
    tunit *u = &s->u[s->n];
    size_t n = 0;
    for (int i = 0; i < k; i++) n += 4 + len[i];
    u->p = malloc(n); u->n = n;
    n = 0;
    for (int i = 0; i < k; i++) {
        u->p[n] = (uint8_t)(len[i] >> 24); u->p[n + 1] = (uint8_t)(len[i] >> 16); u->p[n + 2] = (uint8_t)(len[i] >> 8); u->p[n + 3] = (uint8_t)len[i];
        memcpy(u->p + n + 4, nal[i], len[i]);
        n += 4 + len[i];
        int t = nal[i][0] & 0x1f;
        if (t >= 1 && t <= 5) u->pic = 1;
    }
    u->hash = v4d_hash_lp(u->p, u->n, 4);
    u->w = s->cw; u->h = s->ch;
    return s->n++;
}
static int ts_slice(tstream *s, int idr)
{
    uint8_t sl[96];
    const uint8_t *p[1] = { sl };
    size_t l[1] = { mk_slice(sl, idr, 7919u * (uint32_t)(s->n + 1) + s->W, sizeof sl) };
    return ts_add(s, p, l, 1);
}
static void ts_free(tstream *s) { for (int i = 0; i < s->n; i++) free(s->u[i].p); s->n = 0; }
/* n units: an IDR every idr_every (0: only the first) */
static void ts_simple(tstream *s, uint32_t W, uint32_t H, int n, int idr_every)
{
    ts_init(s, W, H, 2);
    for (int i = 0; i < n; i++) ts_slice(s, i == 0 || (idr_every && i % idr_every == 0));
}

/* ---- the backend through its vtable on the double, every picture landed and compared ---- */
typedef struct rres { int rc[64], exact[64], n; double ms[64]; vtpv_v4l2_stats st; int open_rc; } rres;

static int picture_exact(vtpv_v4l2 *v, uint32_t sid, const tunit *u, unsigned seed)
{
    surf s;
    vtpv_v4l2_frame fr;
    int ok = 0;
    surf_init(&s, (int)u->w, (int)u->h, seed);
    if (land_direct(v, sid, &s, &fr) == 0 && fr.width == u->w && fr.height == u->h) {
        size_t n = v4d_expected(u->hash, u->w, u->h, NULL);
        uint8_t *a = malloc(n), *b = malloc(n);
        v4d_expected(u->hash, u->w, u->h, a);
        surf_packed(&s, u->w, u->h, b);
        ok = !memcmp(a, b, n);
        free(a); free(b);
    }
    surf_free(&s);
    return ok;
}

static void run_be(const v4d_cfg *cfg, const tstream *s, unsigned wait_ms, unsigned drain_ms, rres *r)
{
    vtpv_v4l2 *v = NULL;
    void *dec = NULL;
    char err[200];
    const vtpv_decoder_backend *be = vtpv_v4l2_backend();
    memset(r, 0, sizeof *r);
    v4d_install(cfg);
    if ((r->open_rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err)) != VTPV_OK) { v4d_uninstall(); return; }
    vtpv_v4l2_set_wait_ms(v, wait_ms);
    vtpv_v4l2_set_drain_ms(v, drain_ms);
    if ((r->open_rc = be->open_decoder(v, VTPV_CODEC_H264, s->W, s->H, s->rec, s->rl, &dec)) != VTPV_OK) {
        vtpv_v4l2_close(v); v4d_uninstall(); return;
    }
    for (int i = 0; i < s->n; i++) {
        vtpv_decoded_frame out;
        double t0 = now_ms();
        r->rc[i] = be->decode(dec, s->u[i].p, s->u[i].n, &out);
        r->ms[i] = now_ms() - t0;
        if (r->rc[i] == VTPV_OK) r->exact[i] = out.width == s->u[i].w && out.height == s->u[i].h &&
                                               picture_exact(v, out.surface_id, &s->u[i], 3u + (unsigned)i);
    }
    r->n = s->n;
    vtpv_v4l2_get_stats(dec, &r->st);
    be->close_decoder(dec);
    vtpv_v4l2_close(v);
    check(v4d_get_stats()->opens == v4d_get_stats()->closes, "  (double: every fd closed: %d opens, %d closes)",
          v4d_get_stats()->opens, v4d_get_stats()->closes);
    v4d_uninstall();
}
static int count_exact(const rres *r, int from, int to) { int k = 0; for (int i = from; i < to; i++) k += r->rc[i] == VTPV_OK && r->exact[i]; return k; }

static void t_domain(void)
{
    v4d_cfg c; vtpv_v4l2 *v = NULL; char err[200] = "", d[160] = "";
    uint8_t buf[sizeof(vtpv_caps) + sizeof(vtpv_codec_cap)];
    vtpv_caps *caps = (vtpv_caps *)buf; vtpv_codec_cap *cc = (vtpv_codec_cap *)(caps + 1);
    vtpv_v4l2_dec *dec = NULL;
    tstream s;
    ts_init(&s, 640, 360, 2);

    memset(&c, 0, sizeof c);
    v4d_install(&c);
    int rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    vtpv_v4l2_describe(v, d, sizeof d);
    int qc = v ? vtpv_v4l2_query_caps(v, caps, sizeof buf) : -1;
    check(rc == VTPV_OK && qc == 1 && cc->max_width == 4096 && cc->max_height == 4096 &&
          strstr(d, "coded frame sizes 96x96..4096x4096 (device max 8192x8192, step 1x1), drain yes"),
          "V4L2-DOMAIN-01: stepwise 96..8192 -> caps max %ux%u (the H.264 domain cap 4096); %s", cc->max_width, cc->max_height, d);
    check(vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 64, 64, s.rec, s.rl, &dec) == VTPV_ERR_UNSUPPORTED && !dec &&
          vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 4112, 2160, s.rec, s.rl, &dec) == VTPV_ERR_UNSUPPORTED && !dec &&
          vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 640, 360, s.rec, s.rl, &dec) == VTPV_OK && dec,
          "V4L2-DOMAIN-01: a description below the device minimum or above the published maximum refused at open; 640x360 opens");
    vtpv_v4l2_close_decoder(dec);
    vtpv_v4l2_close(v); v = NULL;
    c.frmsize = 1; v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    check(rc == VTPV_ERR_UNSUPPORTED && !v && strstr(err, "discrete"), "V4L2-DOMAIN-01: a discrete frame-size list refused at open (%s)", err);
    c.frmsize = 2; v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    check(rc == VTPV_ERR_UNSUPPORTED && !v && strstr(err, "frame-size enumeration"), "V4L2-DOMAIN-01: no frame-size enumeration refused at open (%s)", err);
    c.frmsize = 3; c.no_drain = 1; v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    vtpv_v4l2_describe(v, d, sizeof d);
    qc = v ? vtpv_v4l2_query_caps(v, caps, sizeof buf) : -1;
    check(rc == VTPV_OK && qc == 1 && cc->max_width == 1920 && cc->max_height == 1088 &&
          strstr(d, "drain no"), "V4L2-DOMAIN-01: continuous 16..1920x1088 -> caps max %ux%u; %s", cc->max_width, cc->max_height, d);
    check(v && vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 1920, 1200, s.rec, s.rl, &dec) == VTPV_ERR_UNSUPPORTED,
          "V4L2-DOMAIN-01: 1920x1200 above that device's 1088 refused");
    vtpv_v4l2_close(v); v = NULL;

    /* coded vs visible size, step grids, the OUTPUT-first format query */
    struct { uint32_t mnw, mnh, mxw, mxh, sw, sh; int ok; uint32_t capw, caph; const char *what; } g[] = {
        { 96, 96, 4096, 2304, 16, 16, 1, 4096, 2304, "stepwise 96..4096x2304 step 16 (every coded size on the grid)" },
        { 96, 96, 4096, 4096, 32, 32, 0, 0, 0, "step 32 (1088 = 96 + 31x32 is on it, 1072 is not): refused" },
        { 90, 90, 4096, 4096, 4, 4, 0, 0, 0, "min 90 step 4 (no 16-aligned size on the grid): refused" },
        { 96, 96, 1912, 1080, 1, 1, 1, 1904, 1072, "max 1912x1080 step 1: published 1904x1072 (coded 16-aligned)" },
        { 96, 96, 1920, 1080, 3, 3, 0, 0, 0, "step 3: refused" },
    };
    for (unsigned k = 0; k < sizeof g / sizeof g[0]; k++) {
        memset(&c, 0, sizeof c);
        c.frmsize = 4; c.fs_min_w = g[k].mnw; c.fs_min_h = g[k].mnh; c.fs_max_w = g[k].mxw; c.fs_max_h = g[k].mxh;
        c.fs_step_w = g[k].sw; c.fs_step_h = g[k].sh;
        v4d_install(&c);
        err[0] = 0;
        rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
        qc = v ? vtpv_v4l2_query_caps(v, caps, sizeof buf) : -1;
        if (g[k].ok)
            check(rc == VTPV_OK && qc == 1 && cc->max_width == g[k].capw && cc->max_height == g[k].caph,
                  "V4L2-DOMAIN-01: %s -> caps max %ux%u", g[k].what, cc->max_width, cc->max_height);
        else
            check(rc == VTPV_ERR_UNSUPPORTED && !v && strstr(err, "grid"), "V4L2-DOMAIN-01: %s (%s)", g[k].what, err);
        if (k == 3 && v) {
            check(vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 1904, 1080, s.rec, s.rl, &dec) == VTPV_ERR_UNSUPPORTED && !dec &&
                  vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 1910, 1072, s.rec, s.rl, &dec) == VTPV_ERR_UNSUPPORTED && !dec &&
                  vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 1904, 1072, s.rec, s.rl, &dec) == VTPV_OK && dec,
                  "V4L2-DOMAIN-01: visible 1904x1080 (coded 1904x1088 > 1080) and 1910x1072 (coded 1920 > 1912) refused; "
                  "1904x1072 opens");
            vtpv_v4l2_close_decoder(dec); dec = NULL;
            check(vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 88, 88, s.rec, s.rl, &dec) == VTPV_OK && dec,
                  "V4L2-DOMAIN-01: visible 88x88 below the device minimum 96 has coded size 96x96: opens");
            vtpv_v4l2_close_decoder(dec); dec = NULL;
        }
        vtpv_v4l2_close(v); v = NULL;
    }
    memset(&c, 0, sizeof c); c.cap_after_out = 1;
    v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    check(rc == VTPV_OK && v, "V4L2-DOMAIN-01: a decoder listing CAPTURE formats only for the selected coded format: "
          "H.264 is set on OUTPUT before NV12 is looked for (rc %d %s)", rc, err);
    vtpv_v4l2_close(v);
    v4d_uninstall();
}

static void t_geom(void)
{
    v4d_cfg c; rres r; tstream s;
    ts_simple(&s, 1920, 1080, 8, 0);
    memset(&c, 0, sizeof c);
    run_be(&c, &s, 500, 50, &r);
    check(r.open_rc == VTPV_OK && count_exact(&r, 0, 8) == 8 && !r.st.drains && !r.st.reopens,
          "V4L2-GEOM-01: 1920x1080 at origin 0,0 (scanlines 1088): %d/8 pictures exact", count_exact(&r, 0, 8));
    c.org_x = 64; c.org_y = 32; c.data_offset = 4096;
    run_be(&c, &s, 500, 50, &r);
    check(r.open_rc == VTPV_OK && count_exact(&r, 0, 8) == 8,
          "V4L2-GEOM-01: compose origin 64,32 and data_offset 4096: %d/8 landed pictures are exactly the rectangle", count_exact(&r, 0, 8));
    c.short_seq = 3;
    run_be(&c, &s, 500, 50, &r);
    check(r.rc[2] == VTPV_ERR_BACKEND && count_exact(&r, 0, 2) == 2 && count_exact(&r, 3, 8) == 5 && r.st.bad_payload == 1 &&
          !r.st.reopens, "V4L2-GEOM-01: a picture payload one byte short of the rectangle fails that unit only (rc %d, bad payload %u, "
          "reopens %u, the other 7 exact)", r.rc[2], r.st.bad_payload, r.st.reopens);
    memset(&c, 0, sizeof c); c.org_x = 1;
    double t0 = now_ms();
    run_be(&c, &s, 60, 20, &r);
    int nfail = 0; for (int i = 0; i < 8; i++) nfail += r.rc[i] == VTPV_ERR_BACKEND;
    check(nfail == 8 && now_ms() - t0 < 8 * 130.0, "V4L2-GEOM-01: an odd compose origin: all 8 units fail (%d), nothing lands, "
          "bounded (%.0f ms; reopens %u)", nfail, now_ms() - t0, r.st.reopens);
    memset(&c, 0, sizeof c); c.no_selection = 1;
    run_be(&c, &s, 60, 20, &r);
    nfail = 0; for (int i = 0; i < 8; i++) nfail += r.rc[i] == VTPV_ERR_BACKEND;
    check(nfail == 8, "V4L2-GEOM-01: no compose rectangle: all 8 units fail (%d)", nfail);
    ts_free(&s);
}

static void t_src(void)
{
    v4d_cfg c; rres r; tstream s;
    uint8_t sps[64], pps[64], sl[96];
    memset(&c, 0, sizeof c);
    ts_simple(&s, 640, 360, 5, 0);
    s.cw = 1280; s.ch = 720;
    const uint8_t *p[3] = { sps, pps, sl };
    size_t l[3] = { mk_sps(sps, 1280, 720, 2), mk_pps(pps, 0xA1, 0), mk_slice(sl, 1, 99, sizeof sl) };
    ts_add(&s, p, l, 3);
    for (int i = 0; i < 4; i++) ts_slice(&s, 0);
    run_be(&c, &s, 500, 50, &r);
    const v4d_stats *d = v4d_get_stats();
    check(count_exact(&r, 0, 10) == 10 && r.st.src_changes == 1 && d->src_events == 2 && !d->src_streamoff_before_last &&
          d->lasts_dequeued == 1 && !r.st.reopens,
          "VT-V4L2-SRC-01: 640x360 -> in-band 1280x720 at unit 5: %d/10 pictures exact at their own size; old sequence drained "
          "to LAST before CAPTURE stopped (LAST dequeued %d, violations %d), reallocations %u", count_exact(&r, 0, 10),
          d->lasts_dequeued, d->src_streamoff_before_last, r.st.src_changes);
    ts_free(&s);
}

static int contains(const uint8_t *h, size_t hn, const uint8_t *n, size_t nn)
{
    for (size_t i = 0; i + nn <= hn; i++) if (!memcmp(h + i, n, nn)) return 1;
    return 0;
}

static void t_fatal(void)
{
    v4d_cfg c; rres r; tstream s;
    uint8_t ppsb[64], ppsa[64], sps[64];
    size_t lb = mk_pps(ppsb, 0xB2, 0), la = mk_pps(ppsa, 0xA1, 0), ls = mk_sps(sps, 640, 360, 2);
    ts_init(&s, 640, 360, 2);
    ts_slice(&s, 1); ts_slice(&s, 0); ts_slice(&s, 0);               /* units 0-2: seq 1-3 */
    { const uint8_t *p[1] = { ppsb }; size_t l[1] = { lb }; ts_add(&s, p, l, 1); }   /* unit 3: PPS B in-band, dropped */
    ts_slice(&s, 0); ts_slice(&s, 0);                                  /* units 4-5: seq 4-5 */
    ts_slice(&s, 0); ts_slice(&s, 1); ts_slice(&s, 0); ts_slice(&s, 0);  /* 6 P (waits for IDR), 7 IDR, 8-9 */
    memset(&c, 0, sizeof c); c.fatal_seq = 5;
    run_be(&c, &s, 300, 50, &r);
    const v4d_stats *d = v4d_get_stats();
    check(r.rc[3] == VTPV_DROPPED && r.rc[5] == VTPV_ERR_BACKEND && r.rc[6] == VTPV_ERR_BACKEND && count_exact(&r, 0, 3) == 3 &&
          r.rc[4] == VTPV_OK && count_exact(&r, 7, 10) == 3 && r.st.reopens == 1 && d->opens == 3 /* probe, session, reopen */,
          "VT-V4L2-FATAL-01: POLLERR at unit 5 -> rc %d, one reopen (%u), unit 6 (P) rc %d without device work, IDR unit 7 "
          "recovers (%d/3 exact after it)", r.rc[5], r.st.reopens, r.rc[6], count_exact(&r, 7, 10));
    check(d->first_out_len > 8 && contains(d->first_out, d->first_out_len, sps, ls) && contains(d->first_out, d->first_out_len, ppsb, lb) &&
          !contains(d->first_out, d->first_out_len, ppsa, la),
          "VT-V4L2-FATAL-01: the reopened instance's first bitstream buffer holds the SPS and the in-band PPS B, not the avcC PPS A");
    memset(&c, 0, sizeof c); c.outerr_seq = 3;
    run_be(&c, &s, 300, 50, &r);
    check(r.rc[2] == VTPV_ERR_BACKEND && r.st.reopens == 1 && r.rc[4] == VTPV_ERR_BACKEND && r.rc[5] == VTPV_ERR_BACKEND &&
          count_exact(&r, 7, 10) == 3 && count_exact(&r, 0, 2) == 2,
          "VT-V4L2-FATAL-01: an OUTPUT dequeue error (unit 2) -> rc %d, the fatal-reset path (reopens %u), recovery at IDR unit 7",
          r.rc[2], r.st.reopens);
    ts_free(&s);
}

static void t_defer(void)
{
    v4d_cfg c; rres r; tstream s;
    ts_simple(&s, 640, 360, 10, 0);
    memset(&c, 0, sizeof c); c.defer = 1;
    run_be(&c, &s, 300, 5, &r);
    const v4d_stats *d = v4d_get_stats();
    check(count_exact(&r, 0, 10) == 10 && r.st.drains == 10 && d->stops == 10 && d->starts == 10 && !r.st.foreign && !r.st.reopens,
          "VT-V4L2-DEFER-01: a decoder holding every picture: %d/10 units return their own picture in decode order (drains %u, "
          "STOP %d / START %d, foreign %u)", count_exact(&r, 0, 10), r.st.drains, d->stops, d->starts, r.st.foreign);
    /* independent queue order: the drain's LAST comes before the OUTPUT buffer is dequeueable; START only after both */
    memset(&c, 0, sizeof c); c.defer = 1; c.out_lag = 4;
    run_be(&c, &s, 300, 5, &r);
    check(count_exact(&r, 0, 10) == 10 && r.st.drains == 10 && d->drains_completed == 10 && d->starts == 10 &&
          !d->start_ebusy && !d->start_early && !d->stop_ebusy && !r.st.reopens,
          "VT-V4L2-DEFER-01: OUTPUT buffers completing after the drain's LAST: %d/10 exact, START only once both queues "
          "were drained (completed %d, START EBUSY %d, early %d, reopens %u)", count_exact(&r, 0, 10), d->drains_completed,
          d->start_ebusy, d->start_early, r.st.reopens);
    tstream s3;
    ts_simple(&s3, 640, 360, 3, 0);
    c.out_lag = 1000000;                                    /* the OUTPUT side never completes within the bound */
    run_be(&c, &s3, 60, 5, &r);
    check(r.rc[0] == VTPV_ERR_BACKEND && r.ms[0] < 2 * 60 + 40 && r.st.timeouts >= 1 && r.st.reopens >= 1 &&
          !d->start_ebusy && !d->start_early, "VT-V4L2-DEFER-01: a drain whose OUTPUT side does not complete: the unit "
          "fails at the bound (%.0f ms), the instance is reset, START never sent early (EBUSY %d, early %d)", r.ms[0],
          d->start_ebusy, d->start_early);
    ts_free(&s3);
    memset(&c, 0, sizeof c); c.defer = 1;
    c.no_drain = 1;
    run_be(&c, &s, 60, 5, &r);
    check(r.rc[0] == VTPV_ERR_BACKEND && r.ms[0] < 2 * 60 + 40 && r.st.timeouts >= 1 && r.st.reopens >= 1 && r.rc[1] == VTPV_ERR_BACKEND &&
          r.ms[1] < 5, "VT-V4L2-DEFER-01: without drain support the held unit fails at the bound (%.0f ms <= 2x60 ms + slack), the "
          "instance is reset, the next non-IDR unit fails at once (%.1f ms)", r.ms[0], r.ms[1]);
    ts_free(&s);
}

/* the stream of the resolution-change tests: 5 units 640x360, unit 5 = in-band SPS 1280x720 + IDR, 4 P units */
static void drc_stream(tstream *s)
{
    uint8_t sps[64], pps[64], sl[96];
    ts_simple(s, 640, 360, 5, 0);
    s->cw = 1280; s->ch = 720;
    const uint8_t *p[3] = { sps, pps, sl };
    size_t l[3] = { mk_sps(sps, 1280, 720, 2), mk_pps(pps, 0xA1, 0), mk_slice(sl, 1, 99, sizeof sl) };
    ts_add(s, p, l, 3);
    for (int i = 0; i < 4; i++) ts_slice(s, 0);
}

/* CAPTURE ownership across a CAPTURE reallocation, in every run: no QBUF of a buffer the driver owns (a stale index
 * of the retired pool lands on a queued buffer of the new one) and no buffer handed to the driver while the change's
 * LAST is pending - neither the dequeued old LAST requeued nor the new pool queued before STREAMON (iris returns it
 * at once as another LAST, iris_vb2.c:321-336, vb2 hands pre-STREAMON buffers over before start_streaming). Only a
 * drain whose LAST came with the change's (combined) is completed by such a LAST: `immediate` of them expected. */
static int cap_owner_ok(const v4d_stats *d, int immediate) { return !d->cap_qbuf_owned && d->immediate_lasts == immediate; }

/* VT-V4L2-DEFER-01 x VT-V4L2-SRC-01: a resolution change reached DURING a drain, in every independent order of the
 * queues the client observes - the SOURCE_CHANGE event before or after the old sequence's LAST buffer, the picture
 * with the change or only at the drain, the OUTPUT buffers before or after the LASTs, a picture riding on a LAST -
 * on the iris drain model (test_v4l2_double.h: STOP EBUSY while DRAIN is set, even after the drain's LAST; START only
 * after a LAST), for the firmware outcomes of the CAPTURE STREAMOFF the change needs that complete: the drain
 * continues to its own LAST, ends with the change's LAST (one buffer, both firmware flags), or (a generic driver) is
 * aborted. (B1 r5) Every LAST is classified before its buffer is held or requeued; the new pool is queued after
 * CAPTURE STREAMON (so no buffer reaches iris while the change's LAST is pending); after the change the client STOPs
 * again: accepted = a new drain; EBUSY = a drain in progress, whose LAST follows - from the firmware, or, if it ended
 * with the change's LAST, as the first buffer queued after STREAMON (iris_common.c:163 + iris_vb2.c:321-336). After
 * START one sweep collects a picture already done. A combined end of a drain that still holds this unit's picture
 * (defer) cannot return it: that unit fails without a reset (qualification hold). */
static void t_drc_drain(void)
{
    v4d_cfg c; rres r; tstream s;
    drc_stream(&s);
    const v4d_stats *d = v4d_get_stats();
    int all = 1, n = 0;
    static const char *const mname[4] = { "no-hold", "drain-continues", "generic-abort", "combined-LAST" };
    for (int mode = 0; mode < 4; mode++)
        for (int defer = 0; defer < 2; defer++)
            for (int evl = 0; evl < 2; evl++)
                for (int lag = 0; lag < 2; lag++)
                    for (int lp = 0; lp < 2; lp++) {
                        memset(&c, 0, sizeof c);
                        c.hold_until_stop = mode > 0; c.drc_aborts_drain = mode == 2; c.combined_last = mode == 3;
                        c.defer = defer; c.ev_at_last = evl; c.out_lag = lag ? 4 : 0; c.last_payload = lp;
                        /* the drain timer: short where a drain is part of the order, long where none is wanted (a
                         * 5 ms timer can fire under load before the change is seen - then it is a drain-held order) */
                        run_be(&c, &s, 300, mode ? 5 : defer ? 20 : 100, &r);
                        int lost = mode == 3 && defer;       /* the combined drain ended before the deferred picture */
                        int ok = count_exact(&r, 0, 10) == 10 - lost && (!lost || r.rc[5] == VTPV_ERR_BACKEND) &&
                                 r.st.src_changes == 1 && !r.st.reopens && !r.st.timeouts &&
                                 !d->src_streamoff_before_last && cap_owner_ok(d, mode == 3) && !d->start_early &&
                                 !d->drain_cleared_by_streamon && !d->start_ebusy &&
                                 d->stops == (int)(r.st.drains + r.st.drain_restops) &&
                                 d->stops == d->starts + d->drains_aborted && !r.st.old_seq_pictures && !r.st.pic_errors;
                        if (mode == 0)
                            ok &= !d->stop_ebusy && !d->drains_aborted && !r.st.drain_restops && !r.st.drain_busy;
                        else if (mode == 1 || mode == 3)
                            ok &= d->drc_in_drain == 1 && r.st.drains == 10 && d->stop_ebusy == 1 && !d->drains_aborted &&
                                  r.st.drain_busy == 1 && r.st.drain_continued == 1 && !r.st.drain_restops &&
                                  d->drains_combined == (mode == 3);
                        else
                            ok &= d->drc_in_drain == 1 && r.st.drains == 10 && !d->stop_ebusy && d->drains_aborted == 1 &&
                                  r.st.drain_restops == 1 && !r.st.drain_busy;
                        if (!ok)
                            printf("    drc-in-drain case %s defer %d event-at-LAST %d out_lag %d LAST-payload %d: exact %d/10 "
                                   "(rc[5] %d), reallocations %u, reopens %u, timeouts %u, drains %u (re-STOP accepted %u / "
                                   "EBUSY %u -> its LAST %u; STOP %d START %d aborted %d combined %d, DRC in drain %d), EBUSY "
                                   "START %d STOP %d, START early %d, cleared by STREAMON %d, stale QBUF %d, immediate LAST "
                                   "%d, old-sequence pictures %u, picture errors %u\n",
                                   mname[mode], defer, evl, c.out_lag, lp, count_exact(&r, 0, 10), r.rc[5], r.st.src_changes,
                                   r.st.reopens, r.st.timeouts, r.st.drains, r.st.drain_restops, r.st.drain_busy,
                                   r.st.drain_continued, d->stops, d->starts, d->drains_aborted,
                                   d->drains_combined, d->drc_in_drain, d->start_ebusy, d->stop_ebusy, d->start_early,
                                   d->drain_cleared_by_streamon, d->cap_qbuf_owned, d->immediate_lasts,
                                   r.st.old_seq_pictures, r.st.pic_errors);
                        all &= ok; n++;
                    }
    check(all && n == 64, "VT-V4L2-DEFER-01 x SRC-01 (iris drain model): a 640x360 -> 1280x720 change at unit 5 without "
          "a drain, during a drain that continues past it, one that ends with the change's LAST, one a generic driver "
          "aborts; event before / after the old LAST, picture with the change / at the drain, OUTPUT before / after the "
          "LASTs, pictures on / off the LAST buffers: %d/64 orders give 10/10 exact pictures in order (combined end + "
          "deferred picture: unit 5 fails, 9/10, no reset), one reallocation, every STOP resolved by its START (or the "
          "abort), no START early or EBUSY, no stale CAPTURE QBUF, no buffer handed over while the change's LAST is "
          "pending, no timeout, no reopen", all ? n : 0);
    ts_free(&s);
}

/* VT-V4L2-SRC-01 (B1 r5): CAPTURE generations. A picture carrying this unit's timestamp in the generation a
 * resolution change retires - on the change's LAST (iris keeps a payload on the PSC LAST, iris_hfi_gen2_response.c:
 * 363-396) or before it - would be a device deviation: the admitted unit carries every parameter set before its first
 * slice (V4L2-ADMIT-03), so its picture follows the change point. It is refused (the unit fails, nothing of the old
 * pool is held or requeued, nothing reads a retired buffer); the instance stays. A foreign picture on the change's
 * LAST is not this unit's. Each with the event before / at the LAST, with / without a drain in progress. */
static void t_old_seq(void)
{
    v4d_cfg c; rres r; tstream s;
    drc_stream(&s);
    const v4d_stats *d = v4d_get_stats();
    int all = 1, n = 0;
    for (int lp = 2; lp <= 4; lp++)
        for (int evl = 0; evl < 2; evl++)
            for (int hold = 0; hold < 2; hold++) {
                memset(&c, 0, sizeof c);
                c.last_payload = lp; c.ev_at_last = evl; c.hold_until_stop = hold;
                run_be(&c, &s, 300, hold ? 5 : 100, &r);           /* no drain wanted without hold: a long timer */
                int ok = r.st.src_changes == 1 && !r.st.reopens && !r.st.timeouts && cap_owner_ok(d, 0) && !d->start_early &&
                         !d->start_ebusy && r.st.drains == (hold ? 10u : 0u) && d->stops == d->starts;
                if (lp == 4)
                    ok &= count_exact(&r, 0, 10) == 10 && !r.st.old_seq_pictures && r.st.foreign == 1;
                else
                    ok &= r.rc[5] == VTPV_ERR_BACKEND && count_exact(&r, 0, 5) == 5 && count_exact(&r, 6, 10) == 4 &&
                          r.st.old_seq_pictures == 1;
                if (!ok)
                    printf("    old-sequence case payload %d event-at-LAST %d hold %d: rc[5] %d, exact %d+%d, reallocations "
                           "%u, reopens %u, timeouts %u, drains %u, old-sequence pictures %u, foreign %u, stale QBUF %d, "
                           "immediate LAST %d, START early %d EBUSY %d, STOP %d START %d\n", lp, evl, hold, r.rc[5],
                           count_exact(&r, 0, 5), count_exact(&r, 6, 10), r.st.src_changes, r.st.reopens, r.st.timeouts,
                           r.st.drains, r.st.old_seq_pictures, r.st.foreign, d->cap_qbuf_owned, d->immediate_lasts,
                           d->start_early, d->start_ebusy, d->stops, d->starts);
                all &= ok; n++;
            }
    check(all && n == 12, "VT-V4L2-SRC-01: this unit's picture in the retired CAPTURE generation (on the change's LAST / "
          "as a buffer before it) is refused - unit 5 fails, the 9 others exact, one reallocation, no reset, no read of a "
          "retired buffer, no stale QBUF, no buffer handed over while the change's LAST is pending; a foreign picture on "
          "the LAST is ignored: %d/12 cases",
          all ? n : 0);
    ts_free(&s);
}

/* VT-V4L2-ERR-01 (B1 r5): an ERROR CAPTURE buffer that is not LAST while this unit's picture is outstanding fails the
 * unit at once - no drain, no reset. iris sends every ERROR buffer with payload 0 and timestamp 0 (iris_buffer.c:
 * 899-904), so it cannot be matched by timestamp; with one unit in flight it can only be this unit's. A generic driver
 * keeping the timestamp: the same. */
static void t_pic_error(void)
{
    v4d_cfg c; rres r; tstream s;
    const v4d_stats *d = v4d_get_stats();
    ts_simple(&s, 640, 360, 6, 0);
    for (int keep = 0; keep < 2; keep++) {
        memset(&c, 0, sizeof c); c.err_seq = 3; c.err_keep_ts = keep;
        run_be(&c, &s, 300, 20, &r);
        check(r.rc[2] == VTPV_ERR_BACKEND && count_exact(&r, 0, 2) == 2 && count_exact(&r, 3, 6) == 3 && !r.st.drains &&
              !r.st.reopens && r.st.pic_errors == 1 && r.ms[2] < 20 && cap_owner_ok(d, 0),
              "VT-V4L2-ERR-01: unit 2's picture returned ERROR (%s) -> rc %d in %.1f ms, no drain (%u), no reset (%u), the "
              "other 5 exact", keep ? "timestamp kept" : "iris: payload 0, timestamp 0", r.rc[2], r.ms[2], r.st.drains,
              r.st.reopens);
    }
    ts_free(&s);
}

/* QUALIFICATION HOLD VT-V4L2-SRC-01 x DEFER-01 (B1 r5): if the firmware forgets a pending drain at the CAPTURE
 * STREAMOFF of a resolution change (not decidable from the driver source; iris then keeps DRAIN set, so STOP and START
 * stay EBUSY and no LAST comes), the unit ends at its bound with a clean per-session reset and a guest-visible error,
 * never a hang; decoding resumes at the next IDR. */
static void t_drain_hold(void)
{
    v4d_cfg c; rres r; tstream s;
    const v4d_stats *d = v4d_get_stats();
    drc_stream(&s);
    ts_slice(&s, 1); ts_slice(&s, 0);                                       /* 10: IDR (1280x720), 11: P */
    memset(&c, 0, sizeof c); c.hold_until_stop = 1; c.fw_drops_drain = 1;
    run_be(&c, &s, 300, 5, &r);
    check(count_exact(&r, 0, 5) == 5 && r.rc[5] == VTPV_ERR_BACKEND && r.ms[5] < 300 + 150 && d->drains_dropped == 1 &&
          r.st.timeouts == 1 && r.st.reopens == 1 && r.rc[6] == VTPV_ERR_BACKEND && r.rc[9] == VTPV_ERR_BACKEND &&
          count_exact(&r, 10, 12) == 2 && cap_owner_ok(d, 0),
          "QUALIFICATION HOLD (firmware drops the drain across the change's CAPTURE STREAMOFF): unit 5 fails at its bound "
          "(rc %d, %.0f ms <= 300 ms + slack), one clean reset (%u), the P units until the IDR fail, the IDR and its P "
          "exact (%d/2)", r.rc[5], r.ms[5], r.st.reopens, count_exact(&r, 10, 12));
    ts_free(&s);
}

static void t_carry(void)
{
    v4d_cfg c; rres r; tstream s;
    static uint8_t sei[8192];
    uint8_t ppsb[64], ppsc[64], ppsa[64];
    size_t ls = mk_sei(sei, sizeof sei), lb = mk_pps(ppsb, 0xB2, 0), lc = mk_pps(ppsc, 0xC3, 0), la = mk_pps(ppsa, 0xA1, 0);
    const v4d_stats *d = v4d_get_stats();
    ts_init(&s, 640, 360, 2);
    ts_slice(&s, 1);                                                                      /* 0: IDR (seq 1) */
    { const uint8_t *p[2] = { ppsb, sei }; size_t l[2] = { lb, ls }; ts_add(&s, p, l, 2); }  /* 1: PPS B + SEI, carried */
    for (int i = 0; i < 6; i++) { const uint8_t *p[1] = { sei }; size_t l[1] = { ls }; ts_add(&s, p, l, 1); } /* 2-7 */
    { const uint8_t *p[2] = { ppsc, sei }; size_t l[2] = { lc, ls }; ts_add(&s, p, l, 2); }  /* 8: PPS C: overflow */
    ts_slice(&s, 0); ts_slice(&s, 0);                                                     /* 9-10: P (seq 2, 3) */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    int drops = 0; for (int i = 1; i < 8; i++) drops += r.rc[i] == VTPV_DROPPED;
    check(drops == 7 && r.rc[8] == VTPV_ERR_TOO_LARGE && r.st.carry_overflows == 1 && count_exact(&r, 9, 11) == 2 &&
          count_exact(&r, 0, 1) == 1,
          "VT-V4L2-CARRY-01: 7 carried units (~56 KiB), the 8th would pass 64 KiB -> rc %d, the carry emptied; the "
          "following inter units decode exact (%d/2)", r.rc[8], count_exact(&r, 9, 11));
    check(d->snap_len && contains(d->snap, d->snap_len, ppsb, lb) && !contains(d->snap, d->snap_len, ppsc, lc) &&
          !contains(d->snap, d->snap_len, sei, 64),
          "VT-V4L2-CARRY-01: the next picture unit is preceded by the store (PPS B of the discarded carry), not by the "
          "overflowing unit's PPS C (never stored) nor the discarded SEI");
    ts_free(&s);
    (void)la;

    /* a picture unit larger than the OUTPUT buffer: a non-reference one is just lost, a reference one makes the
     * following inter units wait for an IDR (they would predict from a picture the decoder never had) */
    size_t bn = (size_t)1200 << 10;
    uint8_t *bigsl = malloc(bn);
    ts_simple(&s, 640, 360, 2, 0);                                          /* 0 IDR, 1 P */
    mk_slice(bigsl, 0, 5, bn); bigsl[0] = 0x01;                             /* nal_ref_idc 0 */
    { const uint8_t *p[1] = { bigsl }; size_t l[1] = { bn }; ts_add(&s, p, l, 1); }   /* 2: non-ref, too large */
    ts_slice(&s, 0);                                                        /* 3: P */
    mk_slice(bigsl, 0, 6, bn);                                              /* nal_ref_idc 2 */
    { const uint8_t *p[1] = { bigsl }; size_t l[1] = { bn }; ts_add(&s, p, l, 1); }   /* 4: reference, too large */
    ts_slice(&s, 0); ts_slice(&s, 1); ts_slice(&s, 0);                      /* 5 P fails, 6 IDR, 7 P */
    free(bigsl);
    memset(&c, 0, sizeof c);
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 2) == 2 && r.rc[2] == VTPV_ERR_TOO_LARGE && r.rc[3] == VTPV_OK && r.exact[3] &&
          r.rc[4] == VTPV_ERR_TOO_LARGE && r.rc[5] == VTPV_ERR_BACKEND && count_exact(&r, 6, 8) == 2,
          "VT-V4L2-CARRY-01: a picture unit over the OUTPUT buffer: non-reference (rc %d) -> the next P decodes (%d); "
          "reference (rc %d) -> the next P waits for the IDR (%d), the IDR and its P exact (%d/2)",
          r.rc[2], r.rc[3], r.rc[4], r.rc[5], count_exact(&r, 6, 8));
    ts_free(&s);

    /* (r5) a picture unit over the OUTPUT buffer that CARRIES parameter sets: refused before anything of it is
     * committed - its PPS B never enters the store, the next unit is preceded by the unchanged store (PPS A) */
    bigsl = malloc(bn);
    mk_slice(bigsl, 1, 7, bn);                                              /* an IDR slice over 1 MiB */
    ts_init(&s, 640, 360, 2);
    ts_slice(&s, 1);                                                        /* 0: IDR (seq 1) */
    { const uint8_t *p[2] = { ppsb, bigsl }; size_t l[2] = { lb, bn }; ts_add(&s, p, l, 2); }   /* 1: PPS B + IDR */
    ts_slice(&s, 0); ts_slice(&s, 1); ts_slice(&s, 0);                      /* 2 P fails, 3 IDR (seq 2), 4 P */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 1) == 1 && r.rc[1] == VTPV_ERR_TOO_LARGE && r.rc[2] == VTPV_ERR_BACKEND &&
          count_exact(&r, 3, 5) == 2 && d->snap_len && contains(d->snap, d->snap_len, ppsa, la) &&
          !contains(d->snap, d->snap_len, ppsb, lb),
          "VT-V4L2-CARRY-01: a picture unit over the OUTPUT buffer carrying PPS B -> rc %d, PPS B never stored: the next "
          "IDR's bitstream holds the store's PPS A, not PPS B; the P after the refused reference fails (%d), IDR + P "
          "exact (%d/2)", r.rc[1], r.rc[2], count_exact(&r, 3, 5));
    ts_free(&s);
    /* ... and its admitted SPS does not end a resync (VT-V4L2-RESYNC-01): nothing of a refused unit is committed */
    uint8_t spsr[64], spsk[64];
    size_t lr = mk_sps(spsr, 640, 360, 1), lk = mk_sps(spsk, 640, 360, 2);  /* POC type 1: refused; type 2: admitted */
    ts_init(&s, 640, 360, 2);
    ts_slice(&s, 1);                                                        /* 0: IDR */
    { const uint8_t *p[1] = { spsr }; size_t l[1] = { lr }; ts_add(&s, p, l, 1); }      /* 1: refused SPS: resync */
    { const uint8_t *p[2] = { spsk, bigsl }; size_t l[2] = { lk, bn }; ts_add(&s, p, l, 2); } /* 2: SPS + IDR, too large */
    ts_slice(&s, 1);                                                        /* 3: IDR without SPS: still resync */
    { uint8_t sl2[96]; const uint8_t *p[2] = { spsk, sl2 }; size_t l[2] = { lk, mk_slice(sl2, 1, 4242, sizeof sl2) };
      ts_add(&s, p, l, 2); }                                                /* 4: SPS + IDR: recovery */
    ts_slice(&s, 0);                                                        /* 5: P */
    memset(&c, 0, sizeof c);
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 1) == 1 && r.rc[1] == VTPV_ERR_UNSUPPORTED && r.rc[2] == VTPV_ERR_TOO_LARGE &&
          r.rc[3] == VTPV_ERR_BACKEND && count_exact(&r, 4, 6) == 2,
          "VT-V4L2-CARRY-01 + RESYNC-01: an admitted SPS in a refused oversized unit (rc %d) does not end the resync: the "
          "next IDR without an SPS fails (rc %d), SPS + IDR recovers (%d/2 exact)", r.rc[2], r.rc[3], count_exact(&r, 4, 6));
    ts_free(&s);
    /* ... and the capacity is that of the bitstream as it WOULD be sent: the held-set header after this unit's own
     * sets replace the stored ones. With the header re-supplied (after a refused unit), a unit carrying a 500-byte
     * larger PPS 0: exactly the 1 MiB OUTPUT buffer -> sent; one byte more -> refused, nothing committed */
    static uint8_t ppsw[600];
    uint8_t spsc[64];
    size_t lw = mk_pps(ppsw, 0xD4, 500), lsc = mk_sps(spsc, 640, 360, 2);
    size_t fit = (size_t)V4D_OUTLEN - (4 + lsc + 4 + lw) - (4 + lw) - 4;   /* header after + PPS NAL + slice NAL */
    ts_init(&s, 640, 360, 2);
    ts_slice(&s, 1);                                                        /* 0: IDR */
    { const uint8_t *p[1] = { bigsl }; size_t l[1] = { bn }; ts_add(&s, p, l, 1); }      /* 1: too large: header due */
    mk_slice(bigsl, 1, 8, fit + 1);
    { const uint8_t *p[2] = { ppsw, bigsl }; size_t l[2] = { lw, fit + 1 }; ts_add(&s, p, l, 2); } /* 2: one byte over */
    mk_slice(bigsl, 1, 9, fit);
    { const uint8_t *p[2] = { ppsw, bigsl }; size_t l[2] = { lw, fit }; ts_add(&s, p, l, 2); }     /* 3: exactly fits */
    ts_slice(&s, 0);                                                        /* 4: P */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 1) == 1 && r.rc[1] == VTPV_ERR_TOO_LARGE && r.rc[2] == VTPV_ERR_TOO_LARGE && !r.st.reopens &&
          count_exact(&r, 3, 5) == 2 && d->snap_len && contains(d->snap, d->snap_len, ppsw, 64) &&
          !contains(d->snap, d->snap_len, ppsa, la),
          "VT-V4L2-CARRY-01: capacity with the header as it would be sent: one byte over 1 MiB -> rc %d (no reset: "
          "reopens %u), exactly 1 MiB -> sent with the new PPS in the header (%d/2 exact)",
          r.rc[2], r.st.reopens, count_exact(&r, 3, 5));
    ts_free(&s);
    /* two sets of one id in a unit: the last one is what the store will hold (and the header will carry) */
    size_t fit2 = (size_t)V4D_OUTLEN - (4 + lsc + 4 + la) - (4 + lw) - (4 + la) - 4;
    ts_init(&s, 640, 360, 2);
    ts_slice(&s, 1);                                                        /* 0: IDR */
    mk_slice(bigsl, 0, 5, bn); bigsl[0] = 0x01;
    { const uint8_t *p[1] = { bigsl }; size_t l[1] = { bn }; ts_add(&s, p, l, 1); }      /* 1: too large, non-ref */
    mk_slice(bigsl, 1, 10, fit2);
    { const uint8_t *p[3] = { ppsw, ppsa, bigsl }; size_t l[3] = { lw, la, fit2 }; ts_add(&s, p, l, 3); } /* 2: W then A */
    ts_slice(&s, 0);                                                        /* 3: P */
    memset(&c, 0, sizeof c);
    run_be(&c, &s, 300, 50, &r);
    check(r.rc[1] == VTPV_ERR_TOO_LARGE && count_exact(&r, 2, 4) == 2 && !r.st.reopens,
          "VT-V4L2-CARRY-01: PPS 0 twice in a unit (large, then the stored PPS A): the header is sized by the last one, "
          "the unit filling exactly 1 MiB is sent (rc %d, %d/2 exact)", r.rc[2], count_exact(&r, 2, 4));
    ts_free(&s);
    /* (B1 r5) a refused picture unit takes the carry with it (the header: "handled the same way" as an overflow - the
     * carry is emptied): its SEI belonged to the dropped picture, the carried parameter sets are in the store and
     * precede the next picture unit. Oversized (non-reference: the next P is sent), and waiting for an IDR. */
    static uint8_t sei2[200];
    size_t ls2 = mk_sei(sei2, sizeof sei2);
    ts_init(&s, 640, 360, 2);
    ts_slice(&s, 1);                                                        /* 0: IDR (seq 1) */
    { const uint8_t *p[2] = { ppsb, sei2 }; size_t l[2] = { lb, ls2 }; ts_add(&s, p, l, 2); }  /* 1: PPS B + SEI */
    mk_slice(bigsl, 0, 5, bn); bigsl[0] = 0x01;                             /* nal_ref_idc 0 */
    { const uint8_t *p[1] = { bigsl }; size_t l[1] = { bn }; ts_add(&s, p, l, 1); }      /* 2: too large */
    ts_slice(&s, 0);                                                        /* 3: P (seq 2) */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 1) == 1 && r.rc[1] == VTPV_DROPPED && r.rc[2] == VTPV_ERR_TOO_LARGE && count_exact(&r, 3, 4) == 1 &&
          d->snap_len && !contains(d->snap, d->snap_len, sei2, ls2) && contains(d->snap, d->snap_len, ppsb, lb),
          "VT-V4L2-CARRY-01: a carried SEI does not ride on the next picture after its own picture was refused as "
          "oversized (rc %d); the carried PPS B precedes it from the store (P exact %d)", r.rc[2], count_exact(&r, 3, 4));
    ts_free(&s);
    ts_init(&s, 640, 360, 2);
    ts_slice(&s, 1);                                                        /* 0: IDR (seq 1) */
    mk_slice(bigsl, 0, 6, bn);                                              /* nal_ref_idc 2 */
    { const uint8_t *p[1] = { bigsl }; size_t l[1] = { bn }; ts_add(&s, p, l, 1); }      /* 1: too large reference */
    { const uint8_t *p[1] = { sei2 }; size_t l[1] = { ls2 }; ts_add(&s, p, l, 1); }      /* 2: SEI, carried */
    ts_slice(&s, 0);                                                        /* 3: P: waits for the IDR */
    ts_slice(&s, 1); ts_slice(&s, 0);                                       /* 4: IDR (seq 2), 5: P */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    check(r.rc[1] == VTPV_ERR_TOO_LARGE && r.rc[2] == VTPV_DROPPED && r.rc[3] == VTPV_ERR_BACKEND && count_exact(&r, 4, 6) == 2 &&
          d->snap_len && !contains(d->snap, d->snap_len, sei2, ls2) && d->out_qbufs == 3,
          "VT-V4L2-CARRY-01: a carried SEI goes with the P refused while waiting for an IDR (rc %d), not with the IDR "
          "(IDR + P exact %d/2)", r.rc[3], count_exact(&r, 4, 6));
    ts_free(&s);
    free(bigsl);
}

/* VT-V4L2-RESYNC-01: a refused parameter change, the inter units after it, and the permitted recovery */
static void t_resync(void)
{
    v4d_cfg c; rres r; tstream s;
    uint8_t sps0[64], sps2[64], pps[64], big[1200], idr[96];
    const v4d_stats *d = v4d_get_stats();
    size_t l0 = mk_sps(sps0, 640, 360, 0), l2 = mk_sps(sps2, 640, 360, 2), lp = mk_pps(pps, 0xA1, 0);
    size_t lbig = mk_pps(big, 0xC3, 1100);
    ts_simple(&s, 640, 360, 3, 0);                                          /* 0-2: IDR P P (seq 1-3) */
    { size_t li = mk_slice(idr, 1, 31, sizeof idr); const uint8_t *p[3] = { sps0, pps, idr }; size_t l[3] = { l0, lp, li };
      ts_add(&s, p, l, 3); }                                                /* 3: refused SPS (POC 0) + IDR */
    ts_slice(&s, 0); ts_slice(&s, 1);                                       /* 4: P, 5: IDR without an SPS */
    { const uint8_t *p[1] = { pps }; size_t l[1] = { lp }; ts_add(&s, p, l, 1); }   /* 6: PPS only */
    { size_t li = mk_slice(idr, 1, 47, sizeof idr); const uint8_t *p[3] = { sps2, pps, idr }; size_t l[3] = { l2, lp, li };
      ts_add(&s, p, l, 3); }                                                /* 7: admitted SPS + IDR: recovery (seq 4) */
    ts_slice(&s, 0);                                                        /* 8: P (seq 5) */
    { const uint8_t *p[1] = { big }; size_t l[1] = { lbig }; ts_add(&s, p, l, 1); } /* 9: PPS over 1 KiB */
    ts_slice(&s, 0);                                                        /* 10: P */
    { const uint8_t *p[1] = { sps2 }; size_t l[1] = { l2 }; ts_add(&s, p, l, 1); }  /* 11: admitted SPS only: carried */
    ts_slice(&s, 0); ts_slice(&s, 1); ts_slice(&s, 0);                      /* 12: P fails, 13: IDR (seq 6), 14 (seq 7) */
    memset(&c, 0, sizeof c); c.snap_seq = 4;
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 3) == 3 && r.rc[3] == VTPV_ERR_UNSUPPORTED && r.rc[4] == VTPV_ERR_BACKEND &&
          r.rc[5] == VTPV_ERR_BACKEND && r.rc[6] == VTPV_ERR_BACKEND && count_exact(&r, 7, 9) == 2,
          "VT-V4L2-RESYNC-01: a refused in-band SPS (rc %d); the inter unit, an IDR without an SPS and a PPS-only unit "
          "after it fail without device work (%d %d %d); an admitted SPS + IDR recovers, the next P exact (%d/2)",
          r.rc[3], r.rc[4], r.rc[5], r.rc[6], count_exact(&r, 7, 9));
    check(d->snap_len && contains(d->snap, d->snap_len, sps2, l2) && !contains(d->snap, d->snap_len, sps0, l0),
          "VT-V4L2-RESYNC-01: the refused SPS never reached the decoder (the recovery unit's bitstream has only the admitted one)");
    check(r.rc[9] == VTPV_ERR_TOO_LARGE && r.rc[10] == VTPV_ERR_BACKEND && r.rc[11] == VTPV_DROPPED &&
          r.rc[12] == VTPV_ERR_BACKEND && count_exact(&r, 13, 15) == 2 && d->out_qbufs == 7 && !r.st.reopens,
          "VT-V4L2-RESYNC-01: a parameter set over 1 KiB (rc %d), the P after it fails (%d); an admitted SPS-only unit "
          "is carried (%d), the P before the IDR fails (%d), the IDR and its P exact (%d/2); %d units reached the decoder",
          r.rc[9], r.rc[10], r.rc[11], r.rc[12], count_exact(&r, 13, 15), d->out_qbufs);
    ts_free(&s);

    /* (B1 r5) recovery at "the next IDR (this unit or a later one)": an admitted SPS in an inter unit ends the resync -
     * the unit itself fails (it waits for the IDR, no device work) but its parameter sets are committed, and the next
     * IDR without an SPS decodes with them in its header */
    uint8_t sps1[64], sl[96];
    size_t l1 = mk_sps(sps1, 640, 360, 1);
    ts_simple(&s, 640, 360, 1, 0);                                          /* 0: IDR (seq 1) */
    { const uint8_t *p[1] = { sps1 }; size_t l[1] = { l1 }; ts_add(&s, p, l, 1); }  /* 1: refused SPS: resync */
    { size_t ln = mk_slice(sl, 0, 61, sizeof sl); const uint8_t *p[2] = { sps2, sl }; size_t l[2] = { l2, ln };
      ts_add(&s, p, l, 2); }                                                /* 2: admitted SPS + P */
    ts_slice(&s, 1); ts_slice(&s, 0);                                       /* 3: IDR (seq 2), 4: P */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 1) == 1 && r.rc[1] == VTPV_ERR_UNSUPPORTED && r.rc[2] == VTPV_ERR_BACKEND &&
          count_exact(&r, 3, 5) == 2 && d->out_qbufs == 3 && d->snap_len && contains(d->snap, d->snap_len, sps2, l2),
          "VT-V4L2-RESYNC-01: an admitted SPS in an inter unit ends the resync (rc %d, no device work); the next IDR "
          "without an SPS decodes with it in its header (%d/2 exact)", r.rc[2], count_exact(&r, 3, 5));
    ts_free(&s);

    /* (B1 r5) only a REFUSED parameter set starts a resync: a unit failing for its framing (a valid PPS, an IDR, one
     * trailing byte) is MALFORMED, nothing of it stored or sent, and the next IDR decodes against the held sets */
    uint8_t ppsb[64];
    size_t lb = mk_pps(ppsb, 0xB2, 0);
    ts_simple(&s, 640, 360, 1, 0);                                          /* 0: IDR (seq 1) */
    { size_t li = mk_slice(idr, 1, 73, sizeof idr); const uint8_t *p[2] = { ppsb, idr }; size_t l[2] = { lb, li };
      int k = ts_add(&s, p, l, 2);
      s.u[k].p = realloc(s.u[k].p, s.u[k].n + 1); s.u[k].p[s.u[k].n++] = 0x99; }   /* 1: PPS B + IDR + 1 byte */
    ts_slice(&s, 1); ts_slice(&s, 0);                                       /* 2: IDR (seq 2), 3: P */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 1) == 1 && r.rc[1] == VTPV_ERR_MALFORMED && count_exact(&r, 2, 4) == 2 && d->out_qbufs == 3 &&
          d->snap_len && !contains(d->snap, d->snap_len, ppsb, lb),
          "VT-V4L2-RESYNC-01: a unit malformed by its framing (rc %d) does not start a resync: the next IDR and P decode "
          "(%d/2), the unit's PPS B never stored or sent", r.rc[1], count_exact(&r, 2, 4));
    ts_free(&s);

    /* (B1 r5) V4L2-ADMIT-03: a parameter set after a slice of the unit is refused (it would begin the next access
     * unit, ITU-T H.264 7.4.1.2.3: the unit is not one picture, and a sequence change there would put this unit's
     * picture before the change point) - a refused parameter set: resync until an admitted SPS */
    uint8_t sps72[64];
    size_t l72 = mk_sps(sps72, 1280, 720, 2);
    ts_simple(&s, 640, 360, 1, 0);                                          /* 0: IDR (seq 1) */
    { size_t li = mk_slice(idr, 1, 79, sizeof idr); const uint8_t *p[2] = { idr, sps72 }; size_t l[2] = { li, l72 };
      ts_add(&s, p, l, 2); }                                                /* 1: IDR, then SPS 1280x720 */
    ts_slice(&s, 0);                                                        /* 2: P: resync */
    { size_t li = mk_slice(idr, 1, 83, sizeof idr); const uint8_t *p[2] = { sps2, idr }; size_t l[2] = { l2, li };
      ts_add(&s, p, l, 2); }                                                /* 3: SPS + IDR (seq 2) */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    check(count_exact(&r, 0, 1) == 1 && r.rc[1] == VTPV_ERR_MALFORMED && r.rc[2] == VTPV_ERR_BACKEND &&
          count_exact(&r, 3, 4) == 1 && d->out_qbufs == 2 && !r.st.src_changes && d->snap_len &&
          !contains(d->snap, d->snap_len, sps72, l72),
          "V4L2-ADMIT-03: a unit with an SPS after its slice refused before the device (rc %d), the P after it fails "
          "(resync, rc %d), SPS + IDR recovers (%d/1); the late SPS never sent", r.rc[1], r.rc[2], count_exact(&r, 3, 4));
    ts_free(&s);

    /* (B1 r5) waiting for an IDR after a lost reference picture: the inter unit fails without device work, but its
     * parameter sets are the stream's current ones - committed, and the IDR's header carries them */
    size_t bn = (size_t)1200 << 10;
    uint8_t *bigsl = malloc(bn);
    mk_slice(bigsl, 0, 6, bn);                                              /* nal_ref_idc 2, over 1 MiB */
    ts_simple(&s, 640, 360, 1, 0);                                          /* 0: IDR (seq 1) */
    { const uint8_t *p[1] = { bigsl }; size_t l[1] = { bn }; ts_add(&s, p, l, 1); }      /* 1: reference, too large */
    { size_t ln = mk_slice(sl, 0, 89, sizeof sl); const uint8_t *p[2] = { ppsb, sl }; size_t l[2] = { lb, ln };
      ts_add(&s, p, l, 2); }                                                /* 2: PPS B + P: waits for the IDR */
    ts_slice(&s, 1);                                                        /* 3: IDR (seq 2) */
    memset(&c, 0, sizeof c); c.snap_seq = 2;
    run_be(&c, &s, 300, 50, &r);
    check(r.rc[1] == VTPV_ERR_TOO_LARGE && r.rc[2] == VTPV_ERR_BACKEND && count_exact(&r, 3, 4) == 1 && d->out_qbufs == 2 &&
          d->snap_len && contains(d->snap, d->snap_len, ppsb, lb) && !contains(d->snap, d->snap_len, pps, lp),
          "VT-V4L2-FATAL-01 x RESYNC-01: PPS B in an inter unit refused while waiting for the IDR (rc %d) is committed: "
          "the IDR's bitstream carries PPS B, not the stale PPS A (%d/1 exact)", r.rc[2], count_exact(&r, 3, 4));
    ts_free(&s);
    free(bigsl);
}

/* V4L2-ADMIT-02 on both module behaviours (the shipped iris: no display-delay controls; the decode-order module:
 * accepted before streaming), plus a half-accepted and an adjusted pair, and a reopened instance without them */
static void ts_poc(tstream *s, uint32_t W, uint32_t H, int poc, int n, int idr_at)
{
    ts_init(s, W, H, poc);
    for (int i = 0; i < n; i++) ts_slice(s, i == 0 || i == idr_at);
}
/* a unit carrying an SPS (that POC type), a PPS and an IDR slice: a new sequence in-band */
static void ts_inband_seq(tstream *s, int poc)
{
    uint8_t sps[64], pps[64], sl[96];
    const uint8_t *p[3] = { sps, pps, sl };
    size_t l[3] = { mk_sps(sps, s->cw, s->ch, poc), mk_pps(pps, 0xA1, 0), mk_slice(sl, 1, 4242u + (uint32_t)s->n, sizeof sl) };
    ts_add(s, p, l, 3);
}
/* the same parameter sets with a non-IDR slice: a new sequence's sets inside an inter unit */
static void ts_inband_inter(tstream *s, int poc)
{
    uint8_t sps[64], pps[64], sl[96];
    const uint8_t *p[3] = { sps, pps, sl };
    size_t l[3] = { mk_sps(sps, s->cw, s->ch, poc), mk_pps(pps, 0xA1, 0), mk_slice(sl, 0, 4243u + (uint32_t)s->n, sizeof sl) };
    ts_add(s, p, l, 3);
}

static void t_order(void)
{
    v4d_cfg c; rres r; tstream s0, s2, sx;
    vtpv_v4l2 *v = NULL; char err[200] = "", d[200] = "";
    const v4d_stats *ds = v4d_get_stats();
    ts_poc(&s0, 640, 360, 0, 10, -1);                      /* POC type 0: a stream that may reorder */
    ts_simple(&s2, 640, 360, 8, 0);
    ts_simple(&sx, 640, 360, 4, 0);                         /* POC type 2, then an in-band POC type 0 sequence */
    ts_inband_seq(&sx, 0);
    for (int i = 0; i < 3; i++) ts_slice(&sx, 0);

    /* the shipped module: no controls */
    memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER;
    v4d_install(&c);
    int rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    vtpv_v4l2_describe(v, d, sizeof d);
    check(rc == VTPV_OK && !vtpv_v4l2_decode_order(v) && strstr(d, "decode order no (iris_driver, not confirmed)"),
          "V4L2-ADMIT-02 (iris without display-delay controls): the probe reports %s", d);
    vtpv_v4l2_close(v); v = NULL;
    run_be(&c, &s0, 300, 50, &r);
    check(r.open_rc == VTPV_ERR_UNSUPPORTED && ds->opens == 1 && ds->closes == 1 && !ds->out_streamons,
          "V4L2-ADMIT-02 (no controls): a POC type 0 stream refused at open (rc %d) without a session instance (fds %d/%d, "
          "OUTPUT STREAMONs %d)", r.open_rc, ds->opens, ds->closes, ds->out_streamons);
    run_be(&c, &s2, 300, 50, &r);
    check(count_exact(&r, 0, 8) == 8 && !ds->ctrl_sets && !ds->ctrl_gets && !ds->order_streamons &&
          !r.st.decode_order && !r.st.drains,
          "V4L2-ADMIT-02 (no controls): a POC type 2 stream unchanged: %d/8 exact, the session never touches the controls, "
          "no drain", count_exact(&r, 0, 8));
    run_be(&c, &sx, 300, 50, &r);
    check(count_exact(&r, 0, 4) == 4 && r.rc[4] == VTPV_ERR_UNSUPPORTED && !r.st.reorder &&
          r.rc[5] == VTPV_ERR_BACKEND && r.rc[6] == VTPV_ERR_BACKEND && r.rc[7] == VTPV_ERR_BACKEND && ds->out_qbufs == 4,
          "V4L2-ADMIT-02 + VT-V4L2-RESYNC-01 (no controls): an in-band POC type 0 sequence fails its unit (rc %d) and the "
          "inter units coded against it fail without device work (%d %d %d; %d units reached the decoder)",
          r.rc[4], r.rc[5], r.rc[6], r.rc[7], ds->out_qbufs);

    /* another driver with conforming controls: outside the qualified domain, never touched */
    memset(&c, 0, sizeof c); c.dec_order = 1;
    v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    vtpv_v4l2_describe(v, d, sizeof d);
    check(rc == VTPV_OK && !vtpv_v4l2_decode_order(v) && strstr(d, "decode order no") && !strstr(d, "iris") &&
          !ds->ctrl_sets && !ds->ctrl_gets,
          "V4L2-ADMIT-02: a non-iris driver with the display-delay controls is outside the qualified domain: not probed "
          "(S_CTRL %d, G_CTRL %d), %s", ds->ctrl_sets, ds->ctrl_gets, d);
    vtpv_v4l2_close(v); v = NULL;
    run_be(&c, &s0, 300, 50, &r);
    check(r.open_rc == VTPV_ERR_UNSUPPORTED && !ds->ctrl_sets && !ds->out_streamons,
          "V4L2-ADMIT-02 (non-iris driver): a POC type 0 stream refused at open (rc %d)", r.open_rc);

    /* the decode-order module: accepted before streaming, read back */
    memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER;
    c.dec_order = 1;
    v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    vtpv_v4l2_describe(v, d, sizeof d);
    check(rc == VTPV_OK && vtpv_v4l2_decode_order(v) == 1 && strstr(d, "decode order yes (iris_driver, confirmed by G_CTRL)") &&
          !ds->out_streamons && ds->ctrl_gets >= 2,
          "V4L2-ADMIT-02 (controls accepted): the probe reports %s (the probe fd never streams)", d);
    vtpv_v4l2_close(v); v = NULL;
    run_be(&c, &s0, 300, 50, &r);
    check(r.open_rc == VTPV_OK && count_exact(&r, 0, 10) == 10 && !r.st.drains && !ds->display_order_pics &&
          ds->out_streamons == 1 && ds->order_streamons == 1 && !ds->ctrl_while_streaming && r.st.decode_order &&
          r.st.reorder && !r.st.foreign,
          "V4L2-ADMIT-02 (controls accepted): a POC type 0 stream admitted, decode order set before OUTPUT STREAMON "
          "(%d/%d), %d/10 units return their own picture at once (drains %u, held in display order %d)",
          ds->order_streamons, ds->out_streamons, count_exact(&r, 0, 10), r.st.drains, ds->display_order_pics);
    run_be(&c, &s2, 300, 50, &r);
    check(count_exact(&r, 0, 8) == 8 && ds->order_streamons == 1 && !r.st.reorder,
          "V4L2-ADMIT-02 (controls accepted): a POC type 2 stream %d/8 exact (decode order on every instance)",
          count_exact(&r, 0, 8));
    run_be(&c, &sx, 300, 50, &r);
    check(count_exact(&r, 0, 8) == 8 && r.st.reorder && !r.st.drains,
          "V4L2-ADMIT-02 (controls accepted): an in-band POC type 0 sequence at unit 4 admitted: %d/8 exact",
          count_exact(&r, 0, 8));
    tstream sf;
    ts_poc(&sf, 640, 360, 0, 10, 6);
    c.fatal_seq = 4;
    run_be(&c, &sf, 300, 50, &r);
    check(r.rc[3] == VTPV_ERR_BACKEND && r.st.reopens == 1 && r.rc[4] == VTPV_ERR_BACKEND && count_exact(&r, 0, 3) == 3 &&
          count_exact(&r, 6, 10) == 4 && ds->order_streamons == 2 && !ds->display_order_pics,
          "V4L2-ADMIT-02 + VT-V4L2-FATAL-01: POC type 0, fatal at unit 3: the reopened instance gets decode order before "
          "streaming too (%d/%d STREAMONs), recovery at IDR unit 6 (%d/4 exact)", ds->order_streamons, ds->out_streamons,
          count_exact(&r, 6, 10));
    /* (B1b r4 x B1 r5 VT-V4L2-IDR-01) a POC type 2 session, fatal at unit 2; unit 3 is an inter unit carrying a POC
     * type 0 SPS (admitted: the instance is ON) while recovery waits for an IDR: it fails without device work, its sets
     * are committed - and so the session now holds a reordering SPS (a later reopen must order by decode) */
    tstream sy;
    ts_simple(&sy, 640, 360, 3, 0);
    ts_inband_inter(&sy, 0);
    ts_slice(&sy, 1);
    ts_slice(&sy, 0);
    c.fatal_seq = 3;
    run_be(&c, &sy, 300, 50, &r);
    check(count_exact(&r, 0, 2) == 2 && r.rc[2] == VTPV_ERR_BACKEND && r.st.reopens == 1 && r.rc[3] == VTPV_ERR_BACKEND &&
          count_exact(&r, 4, 6) == 2 && r.st.reorder && !ds->display_order_pics,
          "V4L2-ADMIT-02 x VT-V4L2-IDR-01: a POC type 0 SPS committed from an inter unit waiting for the IDR (rc %d) marks "
          "the session reordering (%u); IDR + P after it exact (%d/2)", r.rc[3], r.st.reorder, count_exact(&r, 4, 6));
    ts_free(&sy);
    c.fatal_seq = 4;
    c.dec_order_fds = 2;                                    /* probe and session have the controls, the reopen not */
    run_be(&c, &sf, 300, 50, &r);
    int nf = 0; for (int i = 3; i < 10; i++) nf += r.rc[i] == VTPV_ERR_BACKEND;
    check(count_exact(&r, 0, 3) == 3 && nf == 7 && !ds->display_order_pics && ds->out_streamons == 1 &&
          r.st.order_unproved >= 1,
          "V4L2-ADMIT-02: a reordering session whose reopened instance has no readable controls: that instance is "
          "refused (unproved %u), its units fail (%d/7), never decoded in display order (OUTPUT STREAMONs %d)",
          r.st.order_unproved, nf, ds->out_streamons);
    /* the same for a non-reordering session: the unproved instance is refused, not streamed, and demotes the device
     * (B1b r3); the next reopen then leaves the controls untouched - a POC type 2 stream's output order does not
     * depend on them - and the session recovers at its IDR */
    tstream s2f;
    ts_poc(&s2f, 640, 360, 2, 10, 6);
    c.dec_order_late = 4;                                   /* reopen: DELAY held at 1 and ENABLE 0 refused */
    run_be(&c, &s2f, 300, 50, &r);
    nf = 0; for (int i = 3; i < 6; i++) nf += r.rc[i] == VTPV_ERR_BACKEND;
    check(count_exact(&r, 0, 3) == 3 && nf == 3 && count_exact(&r, 6, 10) == 4 && ds->out_streamons == 2 &&
          r.st.order_unproved == 1 && !r.st.decode_order && ds->order_streamons == 1 /* the first instance only */,
          "V4L2-ADMIT-02: a POC type 2 session whose reopened instance ends at ENABLE 1 / DELAY 1 with a failed withdrawal: "
          "refused (unproved %u) and the device demoted; units 3-5 fail (%d/3), the next instance is not touched and "
          "IDR unit 6 recovers (%d/4 exact; OUTPUT STREAMONs %d, in decode order %d)",
          r.st.order_unproved, nf, count_exact(&r, 6, 10), ds->out_streamons, ds->order_streamons);
    ts_free(&s2f);
    ts_free(&sf);

    /* the probe's state read back (S_CTRL's value is write-only): per driver behaviour */
    struct { int mode, ddef, order; const char *what; } pm[] = {
        { 2, 0, 1, "DELAY's S_CTRL refused but DELAY already 0: read back ENABLE 1 / DELAY 0 -> decode order" },
        { 2, 1, 0, "DELAY's S_CTRL refused, DELAY held 1: withdrawn, read back ENABLE 0 -> no decode order" },
        { 3, 0, 0, "DELAY = 0 accepted but held as 1 (struct unchanged): withdrawn -> no decode order" },
        { 4, 0, 0, "DELAY held as 1 and the withdrawal refused: state unproved -> no decode order" },
        { 5, 0, 0, "controls not readable: state unproved -> no decode order" },
    };
    for (unsigned k = 0; k < sizeof pm / sizeof pm[0]; k++) {
        memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER; c.dec_order = pm[k].mode; c.delay_default = pm[k].ddef;
        v4d_install(&c);
        rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
        vtpv_v4l2_describe(v, d, sizeof d);
        int dor = vtpv_v4l2_decode_order(v);
        vtpv_v4l2_close(v); v = NULL;
        run_be(&c, &s0, 300, 50, &r);
        if (pm[k].order)
            check(rc == VTPV_OK && dor && r.open_rc == VTPV_OK && count_exact(&r, 0, 10) == 10 && !r.st.drains,
                  "V4L2-ADMIT-02: %s; a POC type 0 stream %d/10 exact", pm[k].what, count_exact(&r, 0, 10));
        else
            check(rc == VTPV_OK && !dor &&
                  strstr(d, pm[k].mode >= 4 ? "decode order no (iris_driver, control state unproved: refused)"
                                            : "decode order no (iris_driver, not confirmed)") &&
                  r.open_rc == VTPV_ERR_UNSUPPORTED && !ds->out_streamons,
                  "V4L2-ADMIT-02: %s; a POC type 0 stream refused at open (rc %d)", pm[k].what, r.open_rc);
    }

    /* probe ON, the session instance not: confirmed OFF serves POC type 2 only; unproved refuses the instance */
    for (int late = 3; late <= 5; late++) {
        memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER; c.dec_order = 1; c.dec_order_fds = 1;
        c.dec_order_late = late;
        run_be(&c, &s2, 300, 50, &r);
        if (late == 3)
            check(r.open_rc == VTPV_OK && count_exact(&r, 0, 8) == 8 && !r.st.decode_order && !ds->order_streamons,
                  "V4L2-ADMIT-02: probe ON, the session instance withdrawn to a confirmed OFF: POC type 2 %d/8 exact",
                  count_exact(&r, 0, 8));
        else
            check(r.open_rc == VTPV_ERR_UNSUPPORTED && !ds->out_streamons,
                  "V4L2-ADMIT-02: probe ON, the session instance's state unproved (%s): refused at open (rc %d), "
                  "never streamed", late == 4 ? "failed withdrawal" : "not readable", r.open_rc);
        run_be(&c, &s0, 300, 50, &r);
        check(r.open_rc == VTPV_ERR_UNSUPPORTED && !ds->out_streamons,
              "V4L2-ADMIT-02: probe ON, session instance mode %d: a POC type 0 stream refused at open (rc %d)", late, r.open_rc);
    }

    /* POC type 1 is held even with decode order */
    tstream s1;
    ts_poc(&s1, 640, 360, 1, 4, -1);
    memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER; c.dec_order = 1;
    run_be(&c, &s1, 300, 50, &r);
    const char *why = NULL;
    check(r.open_rc == VTPV_ERR_UNSUPPORTED && vtpv_v4l2_h264_admit_order(s1.rec + 8, (size_t)(s1.rec[6] << 8 | s1.rec[7]), 1, &why) == 0 &&
          why && strstr(why, "type 1"), "V4L2-ADMIT-02: pic_order_cnt_type 1 held with decode order (rc %d, %s)",
          r.open_rc, why ? why : "-");
    ts_free(&s1);
    ts_free(&s0); ts_free(&s2); ts_free(&sx);
}

/* V4L2-ADMIT-02 (B1b r3): the driver name is necessary, not sufficient - the drain and the controls' QUERYCTRL
 * description are required before they are touched; an instance whose state is unproved demotes the device for the
 * rest of the handle's life */
static void t_order_domain(void)
{
    v4d_cfg c; rres r; tstream s0, s2;
    vtpv_v4l2 *v = NULL; vtpv_v4l2_dec *dec = NULL; char err[200] = "", d[200] = "";
    const v4d_stats *ds = v4d_get_stats();
    ts_poc(&s0, 640, 360, 0, 6, -1);
    ts_simple(&s2, 640, 360, 6, 0);

    memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER; c.dec_order = 1;
    v4d_install(&c);
    int rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    check(rc == VTPV_OK && vtpv_v4l2_decode_order(v) && ds->ctrl_queries == 2,
          "V4L2-ADMIT-02: iris_driver with the drain and both controls described as the patched source creates them "
          "(QUERYCTRL %d): decode order", ds->ctrl_queries);
    vtpv_v4l2_close(v); v = NULL;

    static const char *const what[] = { "", "ENABLE an integer", "DELAY minimum 1", "ENABLE read-only", "DELAY disabled",
                                        "ENABLE maximum 3" };
    int allr = 1;
    for (int k = 1; k <= 5; k++) {
        memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER; c.dec_order = 1; c.ctrl_desc = k;
        v4d_install(&c);
        rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
        vtpv_v4l2_describe(v, d, sizeof d);
        int ok = rc == VTPV_OK && !vtpv_v4l2_decode_order(v) && !ds->ctrl_sets && !ds->ctrl_gets &&
                 strstr(d, "decode order no (iris_driver, not confirmed)");
        vtpv_v4l2_close(v); v = NULL;
        run_be(&c, &s0, 300, 50, &r);
        ok &= r.open_rc == VTPV_ERR_UNSUPPORTED && !ds->out_streamons;
        if (!ok) printf("    controls described with %s: decode order not refused (%s, rc %d)\n", what[k], d, r.open_rc);
        allr &= ok;
    }
    check(allr, "V4L2-ADMIT-02: iris_driver whose controls are described otherwise (ENABLE an integer, DELAY minimum 1, "
          "ENABLE read-only, DELAY disabled, ENABLE maximum 3): 5/5 not set, not read, no decode order, POC type 0 refused");

    memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER; c.dec_order = 1; c.no_drain = 1;
    v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    check(rc == VTPV_OK && !vtpv_v4l2_decode_order(v) && !ds->ctrl_queries && !ds->ctrl_sets,
          "V4L2-ADMIT-02: iris_driver without the drain: the controls are not queried or set, no decode order");
    vtpv_v4l2_close(v); v = NULL;

    /* probe ON; the first session instance fails its withdrawal (DELAY held 1, ENABLE 0 refused); later instances
     * would conform again: the device stays refused for reordering streams for the rest of the handle's life */
    memset(&c, 0, sizeof c); c.driver = VTPV_V4L2_ORDER_DRIVER; c.dec_order = 1;
    c.dec_order_fds = 1; c.dec_order_late = 4; c.dec_order_late_fds = 1;
    v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    int on0 = v && vtpv_v4l2_decode_order(v);
    int r1 = v ? vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 640, 360, s0.rec, s0.rl, &dec) : -1;
    vtpv_v4l2_describe(v, d, sizeof d);
    int opens1 = ds->opens, sets1 = ds->ctrl_sets, gets1 = ds->ctrl_gets;
    vtpv_v4l2_dec *dec2 = NULL, *dec3 = NULL;
    int r2 = v ? vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 640, 360, s0.rec, s0.rl, &dec2) : -1;
    int opens2 = ds->opens;
    int r3 = v ? vtpv_v4l2_open_decoder(v, VTPV_CODEC_H264, 640, 360, s2.rec, s2.rl, &dec3) : -1;
    vtpv_v4l2_stats st3; memset(&st3, 0, sizeof st3); vtpv_v4l2_get_stats(dec3, &st3);
    check(rc == VTPV_OK && on0 && r1 == VTPV_ERR_UNSUPPORTED && !dec && !vtpv_v4l2_decode_order(v) &&
          strstr(d, "decode order no (iris_driver, control state unproved: refused)"),
          "V4L2-ADMIT-02: probe ON, a session instance with a failed withdrawal: refused (rc %d) and the device demoted (%s)",
          r1, d);
    check(r2 == VTPV_ERR_UNSUPPORTED && !dec2 && opens2 == opens1,
          "V4L2-ADMIT-02: after the demotion a POC type 0 session is refused at open without a device instance (rc %d, "
          "fds opened %d), although the next instance would conform", r2, opens2 - opens1);
    check(r3 == VTPV_OK && dec3 && !st3.decode_order && ds->ctrl_sets == sets1 && ds->ctrl_gets == gets1,
          "V4L2-ADMIT-02: after the demotion a POC type 2 session opens with the controls untouched (S_CTRL +%d, "
          "G_CTRL +%d)", ds->ctrl_sets - sets1, ds->ctrl_gets - gets1);
    vtpv_v4l2_close_decoder(dec3);
    vtpv_v4l2_close(v); v = NULL;
    v4d_uninstall();
    ts_free(&s0); ts_free(&s2);
}

/* ---- the engine (+ worker) ---- */
static int g_use_worker;
static pthread_mutex_t g_tm = PTHREAD_MUTEX_INITIALIZER;
static vt_worker g_wk;
static vt_locked_backend g_lbe;
static vtpv_v4l2 *g_v;
#define NMAP 16
static surf g_surf[NMAP + 1];
static uint32_t g_land_w[NMAP + 1], g_land_h[NMAP + 1];

static int32_t deliver(aw_engine *e, const uint8_t *m, size_t n)
{
    if (!g_use_worker) return aw_engine_deliver(e, m, n);
    pthread_mutex_lock(&g_tm);
    int32_t r = aw_engine_deliver(e, m, n);
    pthread_mutex_unlock(&g_tm);
    return r;
}

#define MAXE 64
static uint8_t g_e[MAXE][2048];
static size_t  g_el[MAXE];
static int     g_ne;
static void cap_emit(void *ctx, const uint8_t *m, size_t n)
{
    (void)ctx;
    if (g_ne < MAXE && n <= sizeof g_e[0]) { memcpy(g_e[g_ne], m, n); g_el[g_ne] = n; }
    g_ne++;
}

static int sim_resolve(void *c, const uint8_t uuid[16], uint64_t mapid, uint32_t w, uint32_t h, aw_out_buffer *o)
{
    (void)c;
    if (mapid < 1 || mapid > NMAP) return -1;
    surf_free(&g_surf[mapid]);
    surf_init(&g_surf[mapid], (int)w, (int)h, (unsigned)mapid);
    g_land_w[mapid] = g_land_h[mapid] = 0;
    memset(o, 0, sizeof *o);
    memcpy(o->uuid, uuid, 16);
    o->mapping_id = mapid;
    o->landing = &g_surf[mapid];
    o->width = w; o->height = h;
    return 0;
}
/* the device's direct landing (vt_land_direct) */
static int sim_copy(void *c, const vtpv_decoded_frame *f, const aw_out_buffer *b)
{
    vtpv_v4l2_frame fr;
    (void)c;
    if (land_direct(g_v, f->surface_id, b->landing, &fr) != 0 || fr.width != f->width || fr.height != f->height) return -1;
    g_land_w[b->mapping_id] = fr.width; g_land_h[b->mapping_id] = fr.height;
    return 0;
}
static int sim_copy_locked(void *c, const vtpv_decoded_frame *f, const aw_out_buffer *b)
{ vt_backend_lock(); int r = sim_copy(c, f, b); vt_backend_unlock(); return r; }
static void sim_put(void *c, const aw_out_buffer *b) { (void)c; (void)b; }

static size_t msg0(uint8_t *buf, uint32_t type, const uint8_t *uuid)
{
    aw_builder b; aw_builder_init(&b, buf, 256);
    aw_build_header(&b, type, AW_FLAG_GUEST_REQ, uuid, 7);
    return aw_build_finalize(&b);
}
static size_t build_dsta(uint8_t *m, size_t cap, const uint8_t *uuid, uint16_t w, uint16_t h, const uint8_t *rec, size_t rl)
{
    static uint8_t fds[8192];
    size_t fl = aw_imgdesc_build(fds, sizeof fds, AW_4CC('a','v','c','1'), w, h, AW_4CC('a','v','c','C'), rec, rl);
    aw_builder b; aw_builder_init(&b, m, cap);
    aw_build_header(&b, AW_MSG_DSTA, AW_FLAG_GUEST_REQ, uuid, 7);
    aw_put_bytes(&b, AW_KEY_FDS, AW_VT_FDS, fds, fl);
    return aw_build_finalize(&b);
}
static size_t build_dfrm(uint8_t *m, size_t cap, const uint8_t *uuid, int64_t frm, uint64_t rid, const uint8_t *au, size_t aul)
{
    static uint8_t sbf[4u << 20];
    size_t sl = aw_sbuf_write(sbf, sizeof sbf, NULL, au, aul);
    aw_builder b; aw_builder_init(&b, m, cap);
    aw_build_header(&b, AW_MSG_DFRM, AW_FLAG_GUEST_REQ, uuid, rid);
    aw_put_s64(&b, AW_KEY_FRM, frm);
    aw_put_bytes(&b, AW_KEY_SBF, AW_VT_SBF, sbf, sl);
    aw_put_u32(&b, AW_KEY_DFL, 1);
    return aw_build_finalize(&b);
}
static size_t build_dbuf_reply(uint8_t *m, const uint8_t *uuid, uint64_t mapid)
{
    uint64_t ids[AW_SUBS_IDS] = { mapid, 0, 0, 0, 0 };
    size_t sl = aw_subs_write(m, 256, ids);
    uint8_t bu[16]; memset(bu, 0xB0, 16); bu[0] = (uint8_t)mapid;
    aw_builder b; aw_builder_init(&b, m + sl, 256 - sl);
    aw_build_header(&b, AW_MSG_DBUF, AW_FLAG_GUEST_REPLY, uuid, 100);
    aw_put_s32(&b, AW_KEY_ERR, 0);
    aw_put_uui(&b, AW_KEY_UUI, bu);
    return sl + aw_build_finalize(&b);
}
static size_t build_demt_reply(uint8_t *m, const uint8_t *uuid)
{
    aw_builder b; aw_builder_init(&b, m, 256);
    aw_build_header(&b, AW_MSG_DEMT, AW_FLAG_GUEST_REPLY, uuid, 101);
    aw_put_s32(&b, AW_KEY_ERR, 0);
    return aw_build_finalize(&b);
}

/* a session the simulated guest drives: the next unit goes once the previous dfrm is replied to */
typedef struct sess {
    uint8_t uuid[16];
    const tstream *ts; const payload *pl;
    int n, next, n_demt, n_reply, n_err, n_drop, order_bad, landed_ok;
    int err_at[64], drop_at[64];
    uint32_t sid_seen;
} sess;
static uint64_t g_next_map = 1;

static const uint8_t *unit_p(const sess *s, int i, size_t *n)
{
    if (s->ts) { *n = s->ts->u[i].n; return s->ts->u[i].p; }
    *n = s->pl->ulen[i]; return s->pl->smp + s->pl->uoff[i];
}

static int landed_ok(const sess *s, int i, uint64_t mapid)
{
    const surf *sf = &g_surf[mapid];
    if (s->ts) {
        const tunit *u = &s->ts->u[i];
        if (g_land_w[mapid] != u->w || g_land_h[mapid] != u->h) return 0;
        size_t n = v4d_expected(u->hash, u->w, u->h, NULL);
        uint8_t *a = malloc(n), *b = malloc(n);
        v4d_expected(u->hash, u->w, u->h, a);
        surf_packed(sf, u->w, u->h, b);
        int ok = !memcmp(a, b, n);
        free(a); free(b);
        return ok;
    }
    char hex[33];
    if (g_land_w[mapid] != (uint32_t)s->pl->W || g_land_h[mapid] != (uint32_t)s->pl->H) return 0;
    surf_md5(sf, (uint32_t)s->pl->W, (uint32_t)s->pl->H, hex);
    return !strcmp(hex, s->pl->exp[i]);
}

static void service(aw_engine *e, sess *ss, int ns)
{
    static uint8_t q[MAXE][2048];
    static size_t ql[MAXE];
    static uint8_t dm[5u << 20];
    uint8_t m[512];
    for (;;) {
        if (g_use_worker) {
            pthread_mutex_lock(&g_tm);
            while (aw_engine_jobs(e)) vt_worker_wait(&g_wk);
        }
        int n = g_ne < MAXE ? g_ne : MAXE, i;
        for (i = 0; i < n; i++) { memcpy(q[i], g_e[i], g_el[i]); ql[i] = g_el[i]; }
        g_ne = 0;
        if (g_use_worker) pthread_mutex_unlock(&g_tm);
        if (n == 0) return;
        for (i = 0; i < n; i++) {
            aw_msg_view v;
            sess *s = NULL;
            if (aw_get_be32(q[i] + 4) == AW_ATOM_RELS) continue;
            if (aw_parse(q[i], ql[i], &v) != AW_PARSE_OK) continue;
            for (int k = 0; k < ns; k++) if (!memcmp(v.uuid, ss[k].uuid, 16)) s = &ss[k];
            if (!s) continue;
            if (v.type == AW_MSG_DBUF && v.flags == AW_FLAG_HOST_REQ) {
                uint64_t mapid = g_next_map;
                g_next_map = g_next_map % NMAP + 1;
                deliver(e, m, build_dbuf_reply(m, s->uuid, mapid));
            } else if (v.type == AW_MSG_DFRM && v.flags == AW_FLAG_HOST_REPLY) {
                s->n_reply++;
                if (s->next < s->n) {
                    size_t ul;
                    const uint8_t *u = unit_p(s, s->next, &ul);
                    int k = s->next++;
                    deliver(e, dm, build_dfrm(dm, sizeof dm, s->uuid, 1000 + k, 200 + (uint64_t)k, u, ul));
                }
            } else if (v.type == AW_MSG_DEMT && v.flags == AW_FLAG_HOST_REQ) {
                int64_t frm = -1; int32_t err = 0; uint32_t inf = 0; uint8_t uu[16];
                aw_get_s64(&v, AW_KEY_FRM, &frm);
                aw_get_s32(&v, AW_KEY_ERR, &err);
                aw_get_u32(&v, AW_KEY_INF, &inf);
                int idx = (int)(frm - 1000);
                if (idx != s->n_demt) s->order_bad++;
                if (idx >= 0 && idx < 64) {
                    if (err) { s->n_err++; s->err_at[idx] = 1; }
                    else if (inf & 0x2u) { s->n_drop++; s->drop_at[idx] = 1; }
                    else if (aw_get_uui(&v, AW_KEY_UUI, uu) == AW_PARSE_OK && uu[0] >= 1 && uu[0] <= NMAP)
                        s->landed_ok += landed_ok(s, idx, uu[0]);
                }
                s->n_demt++;
                deliver(e, m, build_demt_reply(m, s->uuid));
            }
        }
    }
}

static aw_engine *mk_engine(void)
{
    aw_session_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.be = vtpv_v4l2_backend(); cfg.be_ctx = g_v;
    cfg.emit = cap_emit;
    cfg.resolve_buffer = sim_resolve; cfg.copy_frame = sim_copy; cfg.put_buffer = sim_put;
    if (g_use_worker) {
        vt_worker_init(&g_wk, &g_tm, NULL, NULL, NULL);
        vt_locked_backend_init(&g_lbe, vtpv_v4l2_backend());
        cfg.be = &g_lbe.be; cfg.copy_frame = sim_copy_locked;
        cfg.submit_job = vt_worker_submit; cfg.wait_jobs = vt_worker_wait; cfg.job_ctx = &g_wk;
    }
    aw_engine *e = aw_engine_create(&cfg);
    if (e && g_use_worker) vt_worker_start(&g_wk, e);
    return e;
}
static void rm_engine(aw_engine *e)
{
    if (g_use_worker) vt_worker_stop(&g_wk);
    aw_engine_destroy(e);
    if (g_use_worker) vt_worker_destroy(&g_wk);
}

/* sessions interleaved: dsta each, the first dfrm of each, then the guest's reply-driven pacing */
static int run_engine(sess *ss, int ns)
{
    static uint8_t m[5u << 20];
    aw_engine *e = mk_engine();
    int ok = 1;
    if (!e) return 0;
    for (int k = 0; k < ns; k++) {
        const uint8_t *rec = ss[k].ts ? ss[k].ts->rec : ss[k].pl->rec;
        size_t rl = ss[k].ts ? ss[k].ts->rl : ss[k].pl->rl;
        uint16_t w = (uint16_t)(ss[k].ts ? ss[k].ts->W : (uint32_t)ss[k].pl->W), h = (uint16_t)(ss[k].ts ? ss[k].ts->H : (uint32_t)ss[k].pl->H);
        g_ne = 0;
        deliver(e, m, msg0(m, AW_MSG_PDEC, ss[k].uuid));
        g_ne = 0;
        if (deliver(e, m, build_dsta(m, sizeof m, ss[k].uuid, w, h, rec, rl)) != AW_NOERR) ok = 0;
        aw_msg_view v; int32_t err = 1;
        if (!(g_ne == 2 && aw_parse(g_e[1], g_el[1], &v) == AW_PARSE_OK && v.type == AW_MSG_DSTA &&
              aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == 0)) ok = 0;
    }
    g_ne = 0;
    for (int k = 0; k < ns; k++) {
        size_t ul;
        const uint8_t *u = unit_p(&ss[k], 0, &ul);
        ss[k].next = 1;
        if (deliver(e, m, build_dfrm(m, sizeof m, ss[k].uuid, 1000, 200, u, ul)) != AW_NOERR) ok = 0;
    }
    service(e, ss, ns);
    rm_engine(e);
    return ok;
}

static void sess_init(sess *s, uint8_t tag, const tstream *ts, const payload *pl)
{
    memset(s, 0, sizeof *s);
    memset(s->uuid, tag, 16);
    s->ts = ts; s->pl = pl;
    s->n = ts ? ts->n : pl->N;
}

static void t_engine_double(void)
{
    tstream a, b, t;
    v4d_cfg c;
    char err[200];
    sess ss[2];
    ts_simple(&a, 640, 360, 12, 6);
    ts_simple(&b, 1280, 720, 12, 0);
    /* ENGINE-02: deferred pictures, a fatal at seq 4, an in-band PPS unit, recovery at the IDR of unit 8 */
    ts_init(&t, 640, 360, 2);
    ts_slice(&t, 1); ts_slice(&t, 0);
    { uint8_t pps[64]; const uint8_t *p[1] = { pps }; size_t l[1] = { mk_pps(pps, 0xB2, 0) }; ts_add(&t, p, l, 1); }
    ts_slice(&t, 0); ts_slice(&t, 0); ts_slice(&t, 0); ts_slice(&t, 0); ts_slice(&t, 0); ts_slice(&t, 1); ts_slice(&t, 0);
    for (int mode = 0; mode < 2; mode++) {
        g_use_worker = mode;
        const char *mn = mode ? "worker" : "sync";
        memset(&c, 0, sizeof c);
        v4d_install(&c);
        if (vtpv_v4l2_open("/dev/v4l2-double", &g_v, err, sizeof err) != VTPV_OK) { check(0, "engine: double open %s", err); return; }
        sess_init(&ss[0], 0xA0, &a, NULL); sess_init(&ss[1], 0xB0, &b, NULL);
        int ok = run_engine(ss, 2);
        check(ok && ss[0].n_demt == 12 && ss[1].n_demt == 12 && ss[0].n_reply == 12 && ss[1].n_reply == 12 && !ss[0].order_bad &&
              !ss[1].order_bad && !ss[0].n_err && !ss[1].n_err && ss[0].landed_ok == 12 && ss[1].landed_ok == 12,
              "VT-V4L2-ENGINE-01 (%s): two sessions (640x360, 1280x720) interleaved through the engine: Demt %d/%d, decode "
              "order, landed exact %d/12 and %d/12", mn, ss[0].n_demt, ss[1].n_demt, ss[0].landed_ok, ss[1].landed_ok);
        vtpv_v4l2_close(g_v); g_v = NULL;
        c.defer = 1; c.fatal_seq = 4;
        v4d_install(&c);
        if (vtpv_v4l2_open("/dev/v4l2-double", &g_v, err, sizeof err) != VTPV_OK) { check(0, "engine: double open %s", err); return; }
        vtpv_v4l2_set_drain_ms(g_v, 5);
        vtpv_v4l2_set_wait_ms(g_v, 300);
        sess_init(&ss[0], 0xC0, &t, NULL);
        ok = run_engine(ss, 1);
        /* units: 0 I(seq1) 1 P(2) 2 PPS(dropped) 3 P(3) 4 P(4: fatal) 5-7 P (wait for IDR) 8 IDR 9 P */
        int errs_ok = ss[0].err_at[4] && ss[0].err_at[5] && ss[0].err_at[6] && ss[0].err_at[7] && ss[0].n_err == 4;
        check(ok && ss[0].n_demt == 10 && !ss[0].order_bad && errs_ok && ss[0].drop_at[2] && ss[0].n_drop == 1 && ss[0].landed_ok == 5 &&
              v4d_get_stats()->stops >= 5,
              "VT-V4L2-ENGINE-02 (%s): deferred pictures drained (STOP %d), fatal at unit 4: Demt for every dfrm (%d/10), error Demt at "
              "4-7 (%d), dropped Demt for the PPS unit, the other 5 landed exact (%d)", mn, v4d_get_stats()->stops, ss[0].n_demt,
              ss[0].n_err, ss[0].landed_ok);
        vtpv_v4l2_close(g_v); g_v = NULL;
        check(v4d_get_stats()->opens == v4d_get_stats()->closes, "  (double: every fd closed: %d/%d)", v4d_get_stats()->opens,
              v4d_get_stats()->closes);
        v4d_uninstall();
    }
    ts_free(&a); ts_free(&b); ts_free(&t);
}

static void t_engine_live(const char *dev, payload *pa, payload *pb)
{
    char err[256], d[160];
    sess ss[2];
    for (int mode = 0; mode < 2; mode++) {
        g_use_worker = mode;
        if (vtpv_v4l2_open(dev, &g_v, err, sizeof err) != VTPV_OK) { check(0, "live: %s: %s", dev, err); return; }
        vtpv_v4l2_describe(g_v, d, sizeof d);
        if (!mode) printf("live device %s: %s\n", dev, d);
        sess_init(&ss[0], 0xD0, NULL, pa); sess_init(&ss[1], 0xE0, NULL, pb);
        double t0 = now_ms();
        int ok = run_engine(ss, 2);
        check(ok && ss[0].n_demt == pa->N && ss[1].n_demt == pb->N && !ss[0].order_bad && !ss[1].order_bad && !ss[0].n_err &&
              !ss[1].n_err && ss[0].landed_ok == pa->N && ss[1].landed_ok == pb->N,
              "VT-V4L2-ENGINE-01 live (%s, %s): %s %dx%d and %s %dx%d interleaved through the engine: Demt %d/%d, decode order, "
              "md5==oracle %d/%d and %d/%d (%.0f ms)", mode ? "worker" : "sync", dev, pa->dir, pa->W, pa->H, pb->dir, pb->W, pb->H, ss[0].n_demt,
              ss[1].n_demt, ss[0].landed_ok, pa->N, ss[1].landed_ok, pb->N, now_ms() - t0);
        vtpv_v4l2_close(g_v); g_v = NULL;
    }
}

int main(int argc, char **argv)
{
    double t0 = now_ms();
    check(md5_selftest(), "MD5 self-test (RFC 1321 A.5 \"abc\")");
    {
        uint8_t sps[64];
        size_t l = mk_sps(sps, 1920, 1080, 2);
        const char *why = NULL;
        check(vtpv_v4l2_h264_admit(sps, l, &why) == 1, "fixture SPS (1920x1080, POC type 2) admitted by V4L2-ADMIT-01");
        l = mk_sps(sps, 640, 360, 0);
        int a = vtpv_v4l2_h264_admit(sps, l, &why);
        check(a == 0, "fixture SPS with POC type 0 refused (%s)", why ? why : "");
        check(vtpv_v4l2_h264_admit_order(sps, l, 1, &why) == 1 && vtpv_v4l2_h264_admit_order(sps, l, 0, &why) == 0,
              "fixture SPS with POC type 0 admitted with decode order only (V4L2-ADMIT-02)");
    }
    t_domain();
    t_geom();
    t_src();
    t_fatal();
    t_defer();
    t_drc_drain();
    t_old_seq();
    t_pic_error();
    t_drain_hold();
    t_carry();
    t_resync();
    t_order();
    t_order_domain();
    t_engine_double();
    for (int i = 1; i <= NMAP; i++) surf_free(&g_surf[i]);
    if (argc >= 3) {
        static payload pa, pb;
        if (load(&pa, argv[2]) != 0 || (argc >= 4 ? load(&pb, argv[3]) : load(&pb, argv[2])) != 0) {
            check(0, "live: payloads load");
        } else {
            t_engine_live(argv[1], &pa, &pb);
            for (int i = 1; i <= NMAP; i++) surf_free(&g_surf[i]);
        }
    }
    printf("%s: %d/%d checks, %.0f ms wall\n", failures ? "FAIL" : "PASS", checks - failures, checks, now_ms() - t0);
    return failures ? 1 : 0;
}
