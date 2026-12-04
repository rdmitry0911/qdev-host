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
    wue(&w, 0); wue(&w, (uint32_t)poc);
    if (poc == 0) wue(&w, 2);
    else if (poc == 1) { wb(&w, 0, 1); wue(&w, 0); wue(&w, 0); wue(&w, 0); }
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
          strstr(d, "96x96..4096x4096 (device max 8192x8192), drain yes"),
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
    c.no_drain = 1;
    run_be(&c, &s, 60, 5, &r);
    check(r.rc[0] == VTPV_ERR_BACKEND && r.ms[0] < 2 * 60 + 40 && r.st.timeouts >= 1 && r.st.reopens >= 1 && r.rc[1] == VTPV_ERR_BACKEND &&
          r.ms[1] < 5, "VT-V4L2-DEFER-01: without drain support the held unit fails at the bound (%.0f ms <= 2x60 ms + slack), the "
          "instance is reset, the next non-IDR unit fails at once (%.1f ms)", r.ms[0], r.ms[1]);
    ts_free(&s);
}

static void t_carry(void)
{
    v4d_cfg c; rres r; tstream s;
    static uint8_t sei[8192];
    uint8_t pps[1200];
    size_t ls = mk_sei(sei, sizeof sei);
    ts_init(&s, 640, 360, 2);
    for (int i = 0; i < 8; i++) { const uint8_t *p[1] = { sei }; size_t l[1] = { ls }; ts_add(&s, p, l, 1); }
    ts_slice(&s, 1);
    { size_t lp = mk_pps(pps, 0xC3, 1100); const uint8_t *p[1] = { pps }; size_t l[1] = { lp }; ts_add(&s, p, l, 1); }
    ts_slice(&s, 0);
    memset(&c, 0, sizeof c);
    run_be(&c, &s, 300, 50, &r);
    int drops = 0; for (int i = 0; i < 7; i++) drops += r.rc[i] == VTPV_DROPPED;
    check(drops == 7 && r.rc[7] == VTPV_ERR_TOO_LARGE && r.st.carry_overflows == 1 && r.rc[8] == VTPV_OK && r.exact[8],
          "VT-V4L2-CARRY-01: 7 SEI units of 8 KiB carried, the 8th would pass 64 KiB -> rc %d, the carry emptied, the next "
          "picture unit decodes exact", r.rc[7]);
    check(r.rc[9] == VTPV_ERR_TOO_LARGE && r.rc[10] == VTPV_OK && r.exact[10],
          "VT-V4L2-CARRY-01: a parameter set over 1 KiB fails its unit (rc %d); decoding continues", r.rc[9]);
    ts_free(&s);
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

static void t_order(void)
{
    v4d_cfg c; rres r; tstream s0, s1, s2, sx, rejected, rejected1;
    vtpv_v4l2 *v = NULL; char err[200] = "", d[200] = "";
    const v4d_stats *ds = v4d_get_stats();
    ts_poc(&s0, 640, 360, 0, 10, -1);                      /* POC type 0: a stream that may reorder */
    ts_poc(&s1, 640, 360, 1, 4, -1);                       /* valid type 1, explicitly held */
    ts_simple(&s2, 640, 360, 8, 0);
    ts_simple(&sx, 640, 360, 4, 0);                         /* POC type 2, then an in-band POC type 0 sequence */
    ts_inband_seq(&sx, 0);
    for (int i = 0; i < 3; i++) ts_slice(&sx, 0);
    ts_simple(&rejected, 640, 360, 4, 0);
    ts_inband_seq(&rejected, 0);                            /* stop at the rejected parameter transition */
    ts_simple(&rejected1, 640, 360, 4, 0);
    ts_inband_seq(&rejected1, 1);

    /* the shipped module: no controls */
    memset(&c, 0, sizeof c);
    v4d_install(&c);
    int rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    vtpv_v4l2_describe(v, d, sizeof d);
    check(rc == VTPV_OK && !vtpv_v4l2_decode_order(v) && strstr(d, "delay controls no"),
          "V4L2-ADMIT-02 (no display-delay controls): the probe reports %s", d);
    vtpv_v4l2_close(v); v = NULL;
    run_be(&c, &s0, 300, 50, &r);
    check(r.open_rc == VTPV_ERR_UNSUPPORTED && ds->opens == 1 && ds->closes == 1 && !ds->out_streamons,
          "V4L2-ADMIT-02 (no controls): a POC type 0 stream refused at open (rc %d) without a session instance (fds %d/%d, "
          "OUTPUT STREAMONs %d)", r.open_rc, ds->opens, ds->closes, ds->out_streamons);
    run_be(&c, &s2, 300, 50, &r);
    check(count_exact(&r, 0, 8) == 8 && !ds->ctrl_sets && !ds->order_streamons && !r.st.decode_order && !r.st.drains,
          "V4L2-ADMIT-02 (no controls): a POC type 2 stream unchanged: %d/8 exact, no control set, no drain",
          count_exact(&r, 0, 8));
    run_be(&c, &rejected, 300, 50, &r);
    check(count_exact(&r, 0, 4) == 4 && r.rc[4] == VTPV_ERR_UNSUPPORTED && !r.st.reorder,
          "V4L2-ADMIT-02 (no controls): an in-band POC type 0 SPS fails its unit (rc %d); later pictures are unqualified",
          r.rc[4]);

    /* the decode-order module: accepted before streaming */
    c.dec_order = 1;
    v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    vtpv_v4l2_describe(v, d, sizeof d);
    check(rc == VTPV_OK && vtpv_v4l2_decode_order(v) == 1 && strstr(d, "delay controls yes") &&
          !ds->out_streamons && ds->ctrl_withdraws && ds->ctrl_reads,
          "V4L2-ADMIT-02 (controls accepted): the probe reports %s and confirms withdrawal before close", d);
    vtpv_v4l2_close(v); v = NULL;
    run_be(&c, &s0, 300, 50, &r);
    check(r.open_rc == VTPV_OK && count_exact(&r, 0, 10) == 10 && !r.st.drains && !ds->display_order_pics &&
          ds->out_streamons == 1 && ds->order_streamons == 1 && !ds->ctrl_while_streaming && r.st.decode_order &&
          r.st.reorder && !r.st.foreign,
          "V4L2-ADMIT-02 (controls accepted): a POC type 0 stream admitted, decode order set before OUTPUT STREAMON "
          "(%d/%d), %d/10 units return their own picture at once (drains %u, held in display order %d)",
          ds->order_streamons, ds->out_streamons, count_exact(&r, 0, 10), r.st.drains, ds->display_order_pics);
    run_be(&c, &s1, 300, 50, &r);
    check(r.open_rc == VTPV_ERR_UNSUPPORTED && ds->opens == ds->closes && !ds->out_streamons,
          "V4L2-ADMIT-02: type 1 avcC remains held even when controls read back (rc %d)", r.open_rc);
    run_be(&c, &rejected1, 300, 50, &r);
    check(count_exact(&r, 0, 4) == 4 && r.rc[4] == VTPV_ERR_UNSUPPORTED && !r.st.reorder,
          "V4L2-ADMIT-02: an in-band type 1 SPS is held before it reaches the device (rc %d)", r.rc[4]);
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
    c.dec_order_fds = 2;                                    /* probe and session have the controls, the reopen not */
    run_be(&c, &sf, 300, 50, &r);
    int nf = 0; for (int i = 3; i < 10; i++) nf += r.rc[i] == VTPV_ERR_BACKEND;
    check(count_exact(&r, 0, 3) == 3 && nf == 7 && !ds->display_order_pics && ds->out_streamons == 1,
          "V4L2-ADMIT-02: a reordering session whose reopened instance refuses the controls fails its units (%d/7) and "
          "never decodes in display order (OUTPUT STREAMONs %d)", nf, ds->out_streamons);
    ts_free(&sf);

    /* half-accepted / adjusted: not decode order */
    for (int m = 2; m <= 5; m++) {
        memset(&c, 0, sizeof c); c.dec_order = m;
        v4d_install(&c);
        rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
        vtpv_v4l2_describe(v, d, sizeof d);
        int dor = vtpv_v4l2_decode_order(v);
        vtpv_v4l2_close(v); v = NULL;
        run_be(&c, &s0, 300, 50, &r);
        check(rc == VTPV_OK && !dor && strstr(d, "delay controls no") && r.open_rc == VTPV_ERR_UNSUPPORTED,
              "V4L2-ADMIT-02: %s -> decode order no, a POC type 0 stream refused at open (rc %d)",
              m == 2 ? "ENABLE accepted, DELAY refused" : m == 3 ? "DELAY=0 adjusted to 1" :
              m == 4 ? "ENABLE=1 adjusted to 0" : "DELAY write clears ENABLE", r.open_rc);
    }
    /* Probe succeeds, but a POC2 session instance partly applies controls. An unverified withdrawal must never stream. */
    memset(&c, 0, sizeof c); c.dec_order = 1; c.dec_order_instance = 2; c.disable_fails_instance = 1;
    run_be(&c, &s2, 300, 50, &r);
    check(r.open_rc == VTPV_ERR_BACKEND && ds->ctrl_withdraw_fails && ds->opens == ds->closes && !ds->out_streamons,
          "V4L2-ADMIT-02: failed withdrawal after partial instance setup refuses POC2 before STREAMON (rc %d)", r.open_rc);
    c.disable_fails_instance = 2;
    run_be(&c, &s2, 300, 50, &r);
    check(r.open_rc == VTPV_ERR_BACKEND && ds->ctrl_withdraw_fails && ds->opens == ds->closes && !ds->out_streamons,
          "V4L2-ADMIT-02: successful withdrawal with ENABLE still set refuses before STREAMON (rc %d)", r.open_rc);
    c.disable_fails_instance = 0;
    run_be(&c, &s2, 300, 50, &r);
    check(r.open_rc == VTPV_OK && count_exact(&r, 0, 8) == 8 && ds->instance_withdraws && ds->ctrl_reads && !r.st.decode_order,
          "V4L2-ADMIT-02: confirmed disabled control permits the non-reordering session");
    memset(&c, 0, sizeof c); c.dec_order = 1; c.ctrl_reads_fail_instance = 1;
    run_be(&c, &s2, 300, 50, &r);
    check(r.open_rc == VTPV_ERR_BACKEND && ds->opens == ds->closes && !ds->out_streamons,
          "V4L2-ADMIT-02: unavailable instance readback refuses before STREAMON (rc %d)", r.open_rc);
    memset(&c, 0, sizeof c); c.dec_order = 2; c.disable_fails_probe = 1;
    v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    check(rc == VTPV_ERR_UNSUPPORTED && !v && ds->opens == ds->closes && !ds->out_streamons,
          "V4L2-ADMIT-02: unverified probe withdrawal refuses device before any session (rc %d)", rc);
    if (v) vtpv_v4l2_close(v);
    v = NULL; v4d_uninstall();
    memset(&c, 0, sizeof c); c.dec_order = 1; c.ctrl_reads_fail_probe = 1;
    v4d_install(&c);
    rc = vtpv_v4l2_open("/dev/v4l2-double", &v, err, sizeof err);
    check(rc == VTPV_OK && !vtpv_v4l2_decode_order(v) && !ds->ctrl_sets,
          "V4L2-ADMIT-02: unreadable probe controls are not written (rc %d, sets %d)", rc, ds->ctrl_sets);
    if (v) vtpv_v4l2_close(v);
    v4d_uninstall();
    ts_free(&s0); ts_free(&s1); ts_free(&s2); ts_free(&sx); ts_free(&rejected); ts_free(&rejected1);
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
    t_carry();
    t_order();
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
