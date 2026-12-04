/*
 * test_v4l2_payload.c - backend=v4l2 (vtpv_v4l2) on recorded payloads against a live V4L2 stateful decoder
 * (the arm64 laptop's iris VPU). No libavcodec: it runs on the target host with the plugin's own sources.
 *
 *   test-v4l2-payload DEVICE PAYLOAD_DIR[:refuse|:reorder]...
 *     PAYLOAD_DIR: the gva-payload layout (codec.txt "avc1 W H N", record.bin avcC, samples.bin, md5.txt = the x86
 *     software libavcodec oracle per DECODE index), see test_lavc_payload.c.
 *     :refuse - the stream reorders pictures (its SPS has pic_order_cnt_type != 2): open_decoder must refuse it
 *     with VTPV_ERR_UNSUPPORTED before the device sees a byte (V4L2-ADMIT-01).
 *     :reorder - such a stream under V4L2-ADMIT-02 (B1b): refused as :refuse when the device has no decode-order
 *     output; with it, every unit must decode as VT-V4L2-DECODE-01 with decode order on the instance and no drain
 *     (each picture came out before the next unit was queued).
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
 * The deterministic event/terminal/reset paths are covered with a V4L2 boundary double in test_v4l2_engine.c.
 * Exit 0 all PASS, 1 a failure, 77 the device is not available (nothing decoded; the admission part still runs).
 */
#define _GNU_SOURCE
#include "test_v4l2_util.h"

/* the first SPS of an avcC record (pointer + length), or NULL */
static const uint8_t *rec_sps(const payload *p, size_t *len)
{
    if (p->rl < 8 || (p->rec[5] & 0x1f) < 1) return NULL;
    *len = (size_t)p->rec[6] << 8 | p->rec[7];
    return 8 + *len <= p->rl ? p->rec + 8 : NULL;
}

/* land the session's current picture the device's way and MD5 the packed cropped NV12; 0 ok */
static int land_md5(vtpv_v4l2 *v, uint32_t sid, surf *s, char *hex, uint32_t *w_out, uint32_t *h_out)
{
    vtpv_v4l2_frame fr;
    int rc = land_direct(v, sid, s, &fr);
    if (rc) return rc;
    surf_md5(s, fr.width, fr.height, hex);
    *w_out = fr.width; *h_out = fr.height;
    return 0;
}

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

/* VT-V4L2-DECODE-01 / ADMIT-01 on one payload */
static void run_payload(vtpv_v4l2 *v, const vtpv_decoder_backend *be, payload *p)
{
    void *dec = NULL;
    int rc = be->open_decoder(v, VTPV_CODEC_H264, (uint32_t)p->W, (uint32_t)p->H, p->rec, p->rl, &dec);
    if (p->refuse || (p->reorder && !vtpv_v4l2_decode_order(v))) {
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
    check(ok == p->N && pics == p->N && !st.foreign && !st.timeouts && !st.reopens && !st.bad_payload,
          "%s: VT-V4L2-DECODE-01 %dx%d pictures %d/%d, md5==oracle %d/%d in decode order, one per unit before the next "
          "(foreign %u, timeouts %u, reopens %u, drains %u, bad payload %u); latency unit0 %.2f ms, steady median %.2f "
          "max %.2f ms",
          p->dir, p->W, p->H, pics, p->N, ok, p->N, st.foreign, st.timeouts, st.reopens, st.drains, st.bad_payload,
          first, p->N > 1 ? lat[1 + (p->N - 1) / 2] : 0.0, p->N > 1 ? lat[p->N - 1] : 0.0);
    if (p->reorder)
        check(st.decode_order && st.reorder && !st.drains && pics == p->N,
              "%s: V4L2-ADMIT-02 a reordering stream on decode-order output: decode order on the instance %u, every "
              "picture before the next unit without a drain (drains %u)", p->dir, st.decode_order, st.drains);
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
    char err[256] = "", desc[160];
    const vtpv_decoder_backend *be = vtpv_v4l2_backend();
    double t0 = now_ms();

    if (argc < 3) { fprintf(stderr, "usage: %s DEVICE PAYLOAD_DIR[:refuse]...\n", argv[0]); return 2; }
    check(md5_selftest(), "MD5 self-test (RFC 1321 A.5 \"abc\")");
    for (i = 2; i < argc && np < 8; i++) {
        if (load(&pl[np], argv[i]) != 0 || strcmp(pl[np].codec, "avc1")) { check(0, "%s: payload loads (avc1)", argv[i]); continue; }
        size_t sl = 0;
        const uint8_t *sps = rec_sps(&pl[np], &sl);
        const char *why = NULL;
        int a = sps ? vtpv_v4l2_h264_admit(sps, sl, &why) : -1;
        check(a == (pl[np].refuse || pl[np].reorder ? 0 : 1), "%s: V4L2-ADMIT-01 on the record's SPS: %s%s%s", pl[np].dir,
              a == 1 ? "admitted" : a == 0 ? "refused" : "malformed", why ? " - " : "", why ? why : "");
        if (pl[np].reorder)
            check(sps && vtpv_v4l2_h264_admit_order(sps, sl, 1, &why) == 1,
                  "%s: V4L2-ADMIT-02 on the record's SPS: admitted with decode order", pl[np].dir);
        if (pl[np].refuse && first_ref < 0) first_ref = np;
        if (!pl[np].refuse && !pl[np].reorder && first_ok < 0) first_ok = np;
        np++;
    }
    if (vtpv_v4l2_open(argv[1], &v, err, sizeof err) != VTPV_OK) {
        printf("SKIP: %s: %s (admission checks above: %d/%d)\n", argv[1], err, checks - failures, checks);
        return failures ? 1 : 77;
    }
    vtpv_v4l2_describe(v, desc, sizeof desc);
    printf("device %s: %s\n", argv[1], desc);
    {
        uint8_t buf[sizeof(vtpv_caps) + 4 * sizeof(vtpv_codec_cap)];
        vtpv_caps *c = (vtpv_caps *)buf;
        vtpv_codec_cap *cc = (vtpv_codec_cap *)(c + 1);
        int n = be->query_caps(v, c, sizeof buf);
        check(n == 1 && c->n_codecs == 1 && cc->codec == VTPV_CODEC_H264 && cc->can_decode && cc->max_width >= 1920 &&
              cc->max_height >= 1080 && cc->max_width <= VTPV_V4L2_MAXDIM && cc->max_height <= VTPV_V4L2_MAXDIM &&
              cc->out_pixfmt == VTPV_PIXFMT_NV12,
              "%s: caps: H.264 decode only, max %ux%u (the device's enumerated range, at most 4096), NV12",
              vtpv_v4l2_dev(v), cc->max_width, cc->max_height);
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
