#define _GNU_SOURCE
/*
 * test_aw_session.c - unit tests for the Apple-wire session engine (aw_session),
 * with a MOCK backend: no libva, no GPU, no guest. Proves H5 routing + statuses
 * and the H6 decode-exchange WIRE sequence/ordering against contract-B.
 *
 * CLEAN-ROOM. Lane L-VIDEO-IMPL, 2026-11-16.
 */
#include "aw_session.h"
#include "aw_sbuf.h"
#include "aw_wire.h"
#include "aw_bplist.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

/* ---- captured queue-1 emissions ------------------------------------- */
#define MAXE 32
static uint8_t g_e[MAXE][2048];
static size_t  g_el[MAXE];
static int     g_ne;
static void cap_emit(void *ctx, const uint8_t *m, size_t n) {
    (void)ctx;
    if (g_ne < MAXE && n <= sizeof g_e[0]) { memcpy(g_e[g_ne], m, n); g_el[g_ne] = n; }
    g_ne++;
}
static void ereset(void) { g_ne = 0; }
static uint32_t e_fourcc_at4(int i) { return aw_get_be32(g_e[i] + 4); } /* 'vtpv' or 'rels' */
static int e_is_rels(int i) { return e_fourcc_at4(i) == AW_ATOM_RELS; }
static int e_type(int i, aw_msg_view *v) { return aw_parse(g_e[i], g_el[i], v); }

/* ---- mock backend --------------------------------------------------- */
static int g_open_calls, g_decode_calls, g_close_calls, g_open_fail;
static const aw_engine *g_asked;   /* VT-SYNC-WAIT-REPORT: the engine open_decoder asks, and the answer */
static int g_answer;
static int mock_query(void *c, vtpv_caps *o, size_t cap){
    (void)c;
    vtpv_codec_cap *cc = (vtpv_codec_cap *)((uint8_t *)o + sizeof(*o));
    if (cap < sizeof(*o) + 2 * sizeof(*cc)) return -1;
    o->magic = VTPV_CAPS_MAGIC; o->abi = VTPV_ABI; o->n_codecs = 2;
    cc[0].codec = VTPV_CODEC_H264; cc[0].can_decode = 1; cc[0].can_encode = 0;
    cc[0].reserved = 0; cc[0].max_width = 4096; cc[0].max_height = 4096; cc[0].out_pixfmt = VTPV_PIXFMT_NV12;
    cc[1].codec = VTPV_CODEC_HEVC; cc[1].can_decode = 1; cc[1].can_encode = 0;
    cc[1].reserved = 0; cc[1].max_width = 8192; cc[1].max_height = 8192; cc[1].out_pixfmt = VTPV_PIXFMT_NV12;
    return 2;
}
static int mock_open(void *c, uint32_t codec, uint32_t w, uint32_t h,
                     const uint8_t *ex, size_t exl, void **dec) {
    (void)c;(void)codec;(void)w;(void)h;(void)ex;(void)exl;
    g_open_calls++;
    if (g_asked) g_answer = aw_engine_dsta_sync_wait(g_asked);
    if (g_open_fail) return VTPV_ERR_BACKEND;
    *dec = (void *)0xD0D0; return 0;
}
static int g_held;  /* the mock backend's current picture (P1: held across the lend) */
static int g_decode_drop_at = -1, g_decode_fail_at = -1; /* 0-based decode call index */
static int mock_decode(void *dec, const uint8_t *s, size_t sl, vtpv_decoded_frame *o){
    (void)dec;(void)s;(void)sl;
    int idx = g_decode_calls++;
    if (idx == g_decode_drop_at) return VTPV_DROPPED;
    if (idx == g_decode_fail_at) return VTPV_ERR_BACKEND;
    o->surface_id = 42; o->width = 352; o->height = 288; o->pixfmt = VTPV_PIXFMT_NV12;
    g_held = 1;
    return 0;
}
static void mock_close(void *dec){ (void)dec; g_close_calls++; g_held = 0; }
static uint32_t g_out_fmt; /* what the mock decoder says its pictures need (0 = default) */
static uint32_t mock_outfmt(void *dec){ (void)dec; return g_out_fmt; }
static const vtpv_decoder_backend MOCK = {
    mock_query, mock_open, mock_decode, mock_close, mock_outfmt, NULL };
static const vtpv_decoder_backend MOCK_NOFMT = {
    mock_query, mock_open, mock_decode, mock_close, NULL, NULL };
static uint32_t g_coded_w, g_coded_h; static int g_coded_rc = -1; /* mock coded size (CT-P010-08) */
static int mock_coded(void *dec, uint32_t *cw, uint32_t *ch){
    (void)dec; if (g_coded_rc) return g_coded_rc; *cw = g_coded_w; *ch = g_coded_h; return 0; }
static const vtpv_decoder_backend MOCK_CODED = {
    mock_query, mock_open, mock_decode, mock_close, mock_outfmt, mock_coded };

/* ---- mock guest buffer provider (resolve a lent surface) ------------ */
static int g_resolve_calls, g_copy_calls, g_putbuf_calls, g_resolve_fail;
static uint64_t g_last_mapid;
static int mock_resolve(void *c, const uint8_t uuid[16], uint64_t mapid,
                        uint32_t w, uint32_t h, aw_out_buffer *o){
    (void)c;(void)uuid; g_resolve_calls++; g_last_mapid = mapid;
    if (g_resolve_fail) return -1;
    memset(o, 0, sizeof *o);
    memset(o->uuid, 0xB0, 16);
    o->mapping_id = mapid; o->width = w; o->height = h;
    return 0;
}
static int mock_copy(void *c, const vtpv_decoded_frame *f, const aw_out_buffer *b){
    (void)c;(void)f;(void)b; g_copy_calls++; return 0;
}
static void mock_putbuf(void *c, const aw_out_buffer *b){ (void)c;(void)b; g_putbuf_calls++; }

static aw_engine *mk(void) {
    aw_session_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.be = &MOCK; cfg.be_ctx = NULL;
    cfg.emit = cap_emit;
    cfg.resolve_buffer = mock_resolve; cfg.copy_frame = mock_copy; cfg.put_buffer = mock_putbuf;
    return aw_engine_create(&cfg);
}

/* a guest Dbuf reply (flag 0x8): a subs prefix carrying the lent mapping id,
 * then a Dbuf vtpv with ,uui (the buffer id) + ,err 0 */
static size_t build_dbuf_reply(uint8_t *m, const uint8_t *uuid, uint64_t mapid) {
    uint64_t ids[AW_SUBS_IDS] = { mapid, 0, 0, 0, 0 };
    size_t sl = aw_subs_write(m, 256, ids);
    uint8_t bu[16]; memset(bu, 0xB0, 16);
    aw_builder b; aw_builder_init(&b, m + sl, 256 - sl);
    aw_build_header(&b, AW_MSG_DBUF, AW_FLAG_GUEST_REPLY, uuid, 100);
    aw_put_s32(&b, AW_KEY_ERR, 0);
    aw_put_uui(&b, AW_KEY_UUI, bu);
    return sl + aw_build_finalize(&b);
}
/* a guest Demt reply (flag 0x8): the frame was consumed */
static size_t build_demt_reply(uint8_t *m, const uint8_t *uuid) {
    aw_builder b; aw_builder_init(&b, m, 256);
    aw_build_header(&b, AW_MSG_DEMT, AW_FLAG_GUEST_REPLY, uuid, 101);
    aw_put_s32(&b, AW_KEY_ERR, 0);
    return aw_build_finalize(&b);
}

/* build a minimal vtpv message with no params */
static size_t msg0(uint8_t *buf, uint32_t type, uint32_t flags, const uint8_t *uuid) {
    aw_builder b; aw_builder_init(&b, buf, 256);
    aw_build_header(&b, type, flags, uuid, 7);
    return aw_build_finalize(&b);
}

static void test_listlike_routing(void) {
    printf("-- decs/dcap/encs routing --\n");
    aw_engine *e = mk(); uint8_t m[256]; aw_msg_view v;

    ereset();
    CHECK(aw_engine_deliver(e, m, msg0(m, AW_MSG_DECS, AW_FLAG_GUEST_REQ, NULL)) == AW_NOERR, "decs status 0");
    CHECK(g_ne == 1, "decs: one reply");
    CHECK(e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DECS && v.flags == AW_FLAG_HOST_REPLY, "decs reply type/flag");
    uint32_t ver = 0;
    CHECK(aw_get_u32(&v, AW_KEY_VER, &ver) == AW_PARSE_OK && ver == 6, "decs ,ver 6");
    /* ,dec is a real bplist decoder list built from the (mock) caps: valid, and
     * carries the AVC/HEVC codec types, our IDs and VTRating. */
    {
        const uint8_t *pls; size_t pl;
        CHECK(aw_get_bytes(&v, AW_KEY_DEC, AW_VT_PLS, &pls, &pl) == AW_PARSE_OK, "decs carries ,dec =pls");
        CHECK(pl > 8 && aw_bplist_check(pls, pl) == 0, "decs ,dec is a valid bplist");
        int has_avc1 = 0, has_rating = 0, has_id = 0;
        for (size_t i = 0; i + 4 <= pl; i++) {
            if (memcmp(pls + i, "avc1", 4) == 0) has_avc1 = 1;
            if (i + 8 <= pl && memcmp(pls + i, "VTRating", 8) == 0) has_rating = 1;
        }
        for (size_t i = 0; i + 30 <= pl; i++)
            if (memcmp(pls + i, "applegva-video.videodecoder.avc", 31 > pl - i ? pl - i : 31) == 0) { has_id = 1; break; }
        CHECK(has_avc1 && has_rating && has_id, "decs ,dec names avc1 + VTRating + our decoder ID");
    }

    /* dcap with ,cod present but WRONG value-type -> -19093, no reply */
    aw_builder b; aw_builder_init(&b, m, sizeof m);
    aw_build_header(&b, AW_MSG_DCAP, AW_FLAG_GUEST_REQ, NULL, 7);
    aw_put_u32(&b, AW_KEY_COD, 1); /* contract: ,cod must be =s32; =u32 is malformed */
    size_t n = aw_build_finalize(&b);
    ereset();
    CHECK(aw_engine_deliver(e, m, n) == AW_ERR_MALFORMED, "dcap wrong ,cod type -> -19093");
    CHECK(g_ne == 0, "dcap malformed: no reply");

    aw_engine_destroy(e);
}

static void test_session_open_close(void) {
    printf("-- +dec / -dec / UUID routing --\n");
    aw_engine *e = mk(); uint8_t m[256]; aw_msg_view v;
    uint8_t uuid[16]; memset(uuid, 0x11, 16);

    ereset();
    CHECK(aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid)) == AW_NOERR, "+dec status 0");
    CHECK(aw_engine_open_sessions(e) == 1, "+dec opened a session");
    CHECK(g_ne == 1 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_PDEC, "+dec reply");
    int32_t err = 99; uint32_t ver = 0;
    CHECK(aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == 0, "+dec ,err 0");
    CHECK(aw_get_u32(&v, AW_KEY_VER, &ver) == AW_PARSE_OK && ver == 6, "+dec ,ver 6");

    /* second +dec for the same UUID -> -19093, no reply */
    ereset();
    CHECK(aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid)) == AW_ERR_MALFORMED, "second +dec -> -19093");
    CHECK(g_ne == 0, "second +dec: no reply");
    CHECK(aw_engine_open_sessions(e) == 1, "still one session");

    /* a session message for an UNKNOWN UUID -> -19094 */
    uint8_t other[16]; memset(other, 0x22, 16);
    CHECK(aw_engine_deliver(e, m, msg0(m, AW_MSG_DCAN, AW_FLAG_GUEST_REQ, other)) == AW_ERR_UNKNOWN_UUID, "unknown UUID -> -19094");

    /* -dec closes it */
    CHECK(aw_engine_deliver(e, m, msg0(m, AW_MSG_MDEC, AW_FLAG_GUEST_REQ, uuid)) == AW_NOERR, "-dec status 0");
    CHECK(aw_engine_open_sessions(e) == 0, "-dec closed the session");
    CHECK(g_close_calls >= 0, "close bookkeeping");

    aw_engine_destroy(e);
}

/* build a dsta message carrying a =fds ImageDescription (avc1, with a tiny avcC) */
static size_t build_dsta(uint8_t *m, const uint8_t *uuid) {
    uint8_t fds[160];
    static const uint8_t avcc[7] = { 0x01,0x42,0x00,0x1e,0xff,0xe1,0x00 };
    size_t fl = aw_imgdesc_build(fds, sizeof fds, AW_4CC('a','v','c','1'),
                                 352, 288, AW_4CC('a','v','c','C'), avcc, sizeof avcc);
    aw_builder b; aw_builder_init(&b, m, 512);
    aw_build_header(&b, AW_MSG_DSTA, AW_FLAG_GUEST_REQ, uuid, 7);
    aw_put_bytes(&b, AW_KEY_FDS, AW_VT_FDS, fds, fl);
    return aw_build_finalize(&b);
}

/* build an async dfrm carrying a ,sbf (sbuf{sdat}) + ,dfl 1 */
static size_t build_dfrm(uint8_t *m, const uint8_t *uuid, const uint8_t *au, size_t aul) {
    uint8_t sbf[256];
    size_t sl = aw_sbuf_write(sbf, sizeof sbf, NULL, au, aul);
    aw_builder b; aw_builder_init(&b, m, 512);
    aw_build_header(&b, AW_MSG_DFRM, AW_FLAG_GUEST_REQ, uuid, 7);
    aw_put_s64(&b, AW_KEY_FRM, 0);
    aw_put_bytes(&b, AW_KEY_SBF, AW_VT_SBF, sbf, sl);
    aw_put_u32(&b, AW_KEY_DFL, 1); /* async */
    return aw_build_finalize(&b);
}

static void test_decode_exchange(void) {
    printf("-- dsta->Dpba, async dfrm->Dbuf/Demt/rels ordering --\n");
    aw_engine *e = mk(); uint8_t m[512]; aw_msg_view v;
    uint8_t uuid[16]; memset(uuid, 0x33, 16);

    aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));

    /* dsta: Dpba (flag 0x2) BEFORE the dsta reply (flag 0x4) */
    ereset();
    CHECK(aw_engine_deliver(e, m, build_dsta(m, uuid)) == AW_NOERR, "dsta status 0");
    CHECK(g_open_calls == 1, "dsta opened backend decoder");
    CHECK(g_ne == 2, "dsta emits Dpba + reply (got %d)", g_ne);
    CHECK(e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DPBA && v.flags == AW_FLAG_HOST_REQ, "1st emission = Dpba (0x2)");
    /* Reference contract (guest VideoToolbox Dpba handler, KDK 25C56 x86_64h: CopyCFDictionary(msg,",pba")
     * -> SetPixelBufferAttributes; reims names.rs PIXEL_BUFFER_ATTRIBUTES ",pba" =pls): the attributes
     * dict travels under ,pba as a bplist00; the guest reads NOTHING under ,val for Dpba. */
    {
        const uint8_t *pls = NULL; size_t pl = 0;
        CHECK(aw_get_bytes(&v, AW_KEY_PBA, AW_VT_PLS, &pls, &pl) == AW_PARSE_OK, "Dpba carries ,pba =pls");
        CHECK(pl > 8 && aw_bplist_check(pls, pl) == 0, "Dpba ,pba is a valid bplist00");
        CHECK(aw_get_bytes(&v, AW_KEY_VAL, AW_VT_PLS, &pls, &pl) != AW_PARSE_OK, "Dpba does not use ,val");
    }
    CHECK(e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DSTA && v.flags == AW_FLAG_HOST_REPLY, "2nd emission = dsta reply (0x4)");

    /* async dfrm (event-driven): deliver(dfrm) emits only Dbuf and returns */
    static const uint8_t au[12] = { 0,0,0,1, 0x67, 1,2,3, 0,0,0,1 };
    ereset();
    CHECK(aw_engine_deliver(e, m, build_dfrm(m, uuid, au, sizeof au)) == AW_NOERR, "dfrm status 0");
    CHECK(g_ne == 1 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DBUF
          && v.flags == AW_FLAG_HOST_REQ, "dfrm emits Dbuf (0x2) and parks");
    CHECK(g_decode_calls == 0, "no decode until the Dbuf reply");

    /* the guest replies Dbuf (lends a buffer, mapping id 0x9000) -> reply early, decode, copy, Demt */
    ereset();
    CHECK(aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0x9000)) == AW_NOERR, "Dbuf reply status 0");
    CHECK(g_resolve_calls == 1 && g_last_mapid == 0x9000, "resolved the lent mapping id");
    CHECK(g_decode_calls == 1 && g_copy_calls == 1, "backend decode + copy ran on the Dbuf reply");
    CHECK(g_ne == 2, "Dbuf reply emits dfrm-reply + Demt (got %d)", g_ne);
    CHECK(e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DFRM && v.flags == AW_FLAG_HOST_REPLY, "1: dfrm reply early (0x4)");
    uint32_t inf = 0;
    CHECK(aw_get_u32(&v, AW_KEY_INF, &inf) == AW_PARSE_OK && (inf & 1u), "dfrm reply ,inf async 0x1");
    CHECK(e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT && v.flags == AW_FLAG_HOST_REQ, "2: Demt (0x2)");
    uint8_t got[16];
    CHECK(aw_get_uui(&v, AW_KEY_UUI, got) == AW_PARSE_OK, "Demt carries ,uui");

    /* the guest replies Demt -> rels */
    ereset();
    CHECK(aw_engine_deliver(e, m, build_demt_reply(m, uuid)) == AW_NOERR, "Demt reply status 0");
    CHECK(g_putbuf_calls == 1, "buffer released after Demt reply");
    CHECK(g_ne == 1 && e_is_rels(0), "Demt reply emits the rels box");
    uint64_t rid[4]; unsigned nr = 0;
    CHECK(aw_rels_read(g_e[0], g_el[0], rid, 4, &nr) == AW_PARSE_OK && nr == 1 && rid[0] == 0x9000, "rels names the lent mapping id");

    /* a dfrm with no decode session (fresh UUID, never dsta) -> 311 */
    uint8_t u2[16]; memset(u2, 0x44, 16);
    aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, u2));
    ereset();
    aw_engine_deliver(e, m, build_dfrm(m, u2, au, sizeof au));
    CHECK(g_ne == 1 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DFRM, "no-session dfrm: one reply");
    int32_t err = 0;
    CHECK(aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == 311, "no-session dfrm ,err 311");

    aw_engine_destroy(e);
}

/* async dfrm with an explicit ,frm and reply id */
static size_t build_dfrm_n(uint8_t *m, const uint8_t *uuid, int64_t frm, uint64_t rid,
                           const uint8_t *au, size_t aul) {
    uint8_t sbf[256];
    size_t sl = aw_sbuf_write(sbf, sizeof sbf, NULL, au, aul);
    aw_builder b; aw_builder_init(&b, m, 512);
    aw_build_header(&b, AW_MSG_DFRM, AW_FLAG_GUEST_REQ, uuid, rid);
    aw_put_s64(&b, AW_KEY_FRM, frm);
    aw_put_bytes(&b, AW_KEY_SBF, AW_VT_SBF, sbf, sl);
    aw_put_u32(&b, AW_KEY_DFL, 1);
    return aw_build_finalize(&b);
}

/* AW-PARK-01..03: a dfrm that arrives while a frame is in flight is parked and
 * started (Dbuf) when the previous frame completes; frames are emitted one Demt
 * per dfrm in decode order. A unit with no picture is emitted as FrameDropped
 * without ,uui, a failed unit with the error and without ,uui; both return the
 * lent buffer (Dfub + rels) and start the next parked unit (reference: Apple's
 * host decoder, wire contract; guest Demt handler accepts a missing ,uui as no
 * pixel buffer). */
static void test_parked_frames(void) {
    printf("-- parked dfrm FIFO, decode-order Demt, dropped/failed frames --\n");
    aw_engine *e = mk(); uint8_t m[512]; aw_msg_view v;
    uint8_t uuid[16]; memset(uuid, 0x55, 16);
    static const uint8_t au[8] = { 0,0,0,4, 0x65, 1,2,3 };
    int64_t frm = -1; int32_t err = 1; uint32_t inf = 0; uint8_t got[16];
    int base = g_decode_calls;

    aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
    aw_engine_deliver(e, m, build_dsta(m, uuid));
    g_decode_drop_at = base + 1;   /* 2nd unit: no picture                       */
    g_decode_fail_at = base + 2;   /* 3rd unit: does not decode                  */

    /* The guest sends each dfrm once the previous one is replied to (an async
     * reply goes right after the Dbuf reply), so the next unit arrives while the
     * previous frame waits for its Demt reply, and is parked until then.
     * (D-GVA-SYNC-DFRM: a dfrm that arrives while a reply is still owed is a frame
     * the guest gave up on - AW-SYNC-04..06.) */
    ereset();
    CHECK(aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 10, 501, au, sizeof au)) == AW_NOERR, "park: dfrm 10");
    CHECK(g_ne == 1 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DBUF &&
          aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK && frm == 10, "park: only Dbuf(10) so far");

    /* frame 10: Dbuf reply -> dfrm reply(501) + Demt(10, buffer); dfrm 11 parked; Demt reply -> rels + Dbuf(11) */
    ereset();
    aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0x9100));
    CHECK(g_ne == 2 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DFRM && v.reply_id == 501, "park: dfrm reply 501");
    CHECK(e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT && aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK &&
          frm == 10 && aw_get_uui(&v, AW_KEY_UUI, got) == AW_PARSE_OK, "park: Demt(10) with buffer");
    ereset();
    CHECK(aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 11, 502, au, sizeof au)) == AW_NOERR && g_ne == 0,
          "park: dfrm 11 parked while 10 awaits its Demt reply");
    ereset();
    aw_engine_deliver(e, m, build_demt_reply(m, uuid));
    CHECK(g_ne == 2 && e_is_rels(0), "park: rels after Demt(10) reply");
    CHECK(e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DBUF && aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK &&
          frm == 11, "park: Dbuf(11) started from the FIFO");

    /* frame 11: no picture -> dfrm reply(502), Demt(11, err 0, FrameDropped, no ,uui), Dfub, rels; dfrm 12 -> Dbuf(12) */
    ereset();
    aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0x9200));
    aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 12, 503, au, sizeof au));
    CHECK(g_ne == 5, "drop: 5 emissions (got %d)", g_ne);
    CHECK(e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DFRM && v.reply_id == 502, "drop: dfrm reply 502");
    CHECK(e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT && aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK && frm == 11 &&
          aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == 0 &&
          aw_get_u32(&v, AW_KEY_INF, &inf) == AW_PARSE_OK && (inf & 0x2u) &&
          aw_get_uui(&v, AW_KEY_UUI, got) != AW_PARSE_OK, "drop: Demt(11) FrameDropped, err 0, no ,uui");
    CHECK(e_type(2, &v) == AW_PARSE_OK && v.type == AW_MSG_DFUB, "drop: Dfub returns the lent buffer");
    CHECK(e_is_rels(3), "drop: rels");
    CHECK(e_type(4, &v) == AW_PARSE_OK && v.type == AW_MSG_DBUF && aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK &&
          frm == 12, "drop: Dbuf(12) started");

    /* frame 12: does not decode -> Demt(12, -12909, no ,uui), Dfub, rels; dfrm 13 -> Dbuf(13) */
    ereset();
    aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0x9300));
    aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 13, 504, au, sizeof au));
    CHECK(g_ne == 5 && e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT &&
          aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == AW_ERR_MALFUNCTION &&
          aw_get_uui(&v, AW_KEY_UUI, got) != AW_PARSE_OK, "fail: Demt(12) -12909 without ,uui");
    CHECK(e_type(4, &v) == AW_PARSE_OK && v.type == AW_MSG_DBUF && aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK &&
          frm == 13, "fail: Dbuf(13) started");

    /* frame 13 decodes; after its Demt reply nothing is left */
    ereset();
    aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0x9400));
    CHECK(g_ne == 2 && e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT, "park: Demt(13)");
    ereset();
    aw_engine_deliver(e, m, build_demt_reply(m, uuid));
    CHECK(g_ne == 1 && e_is_rels(0), "park: FIFO empty after the last frame");

    /* AW-PARK-04: units parked at session close are freed (ASan) */
    aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 20, 601, au, sizeof au));
    aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0x9500));
    aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 21, 602, au, sizeof au));
    g_decode_drop_at = g_decode_fail_at = -1;
    aw_engine_destroy(e);
}

/* AW-PROP-01..05: dsup lists UsingHardwareAcceleratedVideoDecoder; dcop of it
 * answers true (bplist), other properties -12900 without ,val, a non-string
 * ,key is refused without a reply (reference: guest dcop/dsup handlers,
 * vt_callers2.c L4188-4200/L4509-4519; Apple host decoder measurements). */
static size_t build_dcop(uint8_t *m, const uint8_t *uuid, const char *key) {
    uint8_t pls[128]; size_t pl = 0;
    aw_bplist *b = aw_bplist_new();
    int r = aw_bpl_string(b, key);
    pl = aw_bplist_finalize(b, r, pls, sizeof pls);
    aw_bplist_free(b);
    aw_builder bb; aw_builder_init(&bb, m, 512);
    aw_build_header(&bb, AW_MSG_DCOP, AW_FLAG_GUEST_REQ, uuid, 77);
    aw_put_bytes(&bb, AW_KEY_KEY, AW_VT_PLS, pls, pl);
    return aw_build_finalize(&bb);
}
static void test_properties(void) {
    printf("-- dsup / dcop: UsingHardwareAcceleratedVideoDecoder --\n");
    aw_engine *e = mk(); uint8_t m[512]; aw_msg_view v;
    uint8_t uuid[16]; memset(uuid, 0x5a, 16);
    const uint8_t *p; size_t pl; int32_t err = 1; char str[64];
    aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
    /* read_string round trip: short and >15-char strings */
    {
        uint8_t pls[128]; aw_bplist *b = aw_bplist_new();
        size_t n = aw_bplist_finalize(b, aw_bpl_string(b, "RealTime"), pls, sizeof pls); aw_bplist_free(b);
        CHECK(aw_bplist_read_string(pls, n, str, sizeof str) == 8 && !strcmp(str, "RealTime"), "read_string short");
        b = aw_bplist_new();
        n = aw_bplist_finalize(b, aw_bpl_string(b, "UsingHardwareAcceleratedVideoDecoder"), pls, sizeof pls); aw_bplist_free(b);
        CHECK(aw_bplist_read_string(pls, n, str, sizeof str) == 36 && !strcmp(str, "UsingHardwareAcceleratedVideoDecoder"), "read_string long");
        CHECK(aw_bplist_read_string(pls, n, str, 10) < 0, "read_string refuses a short buffer");
    }
    ereset();
    CHECK(aw_engine_deliver(e, m, msg0(m, AW_MSG_DSUP, AW_FLAG_GUEST_REQ, uuid)) == AW_NOERR, "dsup status 0");
    CHECK(g_ne == 1 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DSUP && v.flags == AW_FLAG_HOST_REPLY, "dsup reply");
    CHECK(aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == 0, "dsup ,err 0");
    CHECK(aw_get_bytes(&v, AW_KEY_SUP, AW_VT_PLS, &p, &pl) == AW_PARSE_OK && aw_bplist_check(p, pl) == 0 &&
          memmem(p, pl, "UsingHardwareAcceleratedVideoDecoder", 36) != NULL, "dsup ,sup dict lists the property");
    ereset();
    CHECK(aw_engine_deliver(e, m, build_dcop(m, uuid, "UsingHardwareAcceleratedVideoDecoder")) == AW_NOERR, "dcop hw status 0");
    CHECK(g_ne == 1 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DCOP && v.reply_id == 77, "dcop reply");
    CHECK(aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == 0, "dcop hw ,err 0");
    CHECK(aw_get_bytes(&v, AW_KEY_VAL, AW_VT_PLS, &p, &pl) == AW_PARSE_OK && pl == 8 + 1 + 1 + 32 &&
          !memcmp(p, "bplist00", 8) && p[8] == 0x09, "dcop hw ,val = bplist true");
    ereset();
    aw_engine_deliver(e, m, build_dcop(m, uuid, "RealTime"));
    CHECK(g_ne == 1 && e_type(0, &v) == AW_PARSE_OK && aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == -12900 &&
          aw_get_bytes(&v, AW_KEY_VAL, AW_VT_PLS, &p, &pl) != AW_PARSE_OK, "dcop other: -12900 without ,val");
    ereset();
    {
        aw_builder bb; aw_builder_init(&bb, m, 512);
        aw_build_header(&bb, AW_MSG_DCOP, AW_FLAG_GUEST_REQ, uuid, 78);
        aw_put_s32(&bb, AW_KEY_KEY, 5);
        size_t n = aw_build_finalize(&bb);
        CHECK(aw_engine_deliver(e, m, n) == AW_ERR_MALFORMED && g_ne == 0, "dcop non-string key refused, no reply");
    }
    aw_engine_destroy(e);
}

static void test_sbuf(void) {
    printf("-- sbuf (H3): sdat + native-scalar stia --\n");
    uint8_t buf[256];
    static const uint8_t au[9] = { 9,8,7,6,5,4,3,2,1 };
    aw_sample_timing t;
    memset(&t, 0, sizeof t);
    t.pts.value = 0x0102030405060708LL; t.pts.timescale = 30000; t.pts.flags = 1;
    t.duration.value = 1001;

    size_t n = aw_sbuf_write(buf, sizeof buf, &t, au, sizeof au);
    CHECK(n == 8 + (8 + 72) + (8 + 9), "sbuf len = header + stia + sdat (got %zu)", n);
    /* root atom header is big-endian */
    CHECK(aw_get_be32(buf + 4) == AW_ATOM_SBUF, "root is 'sbuf' (BE)");
    /* the stia scalars inside are NATIVE little-endian: pts.timescale 30000
     * sits at sbuf[8] + stia_hdr(8) + duration(24) + pts.value(8) = offset 48,
     * low byte first. */
    CHECK(buf[8 + 8 + 24 + 8] == (30000 & 0xff), "stia timescale is native-LE");

    const uint8_t *rau; size_t ral; aw_sample_timing rt; int ht = 0;
    CHECK(aw_sbuf_read(buf, n, &rau, &ral, &rt, &ht) == 0, "sbuf read ok");
    CHECK(ral == sizeof au && memcmp(rau, au, ral) == 0, "sdat round-trip");
    CHECK(ht == 1 && rt.pts.value == 0x0102030405060708LL && rt.pts.timescale == 30000,
          "stia native round-trip");

    /* malformed: a sbuf with no sdat is refused */
    uint8_t bad[16];
    aw_put_be32(bad + 0, 16); aw_put_be32(bad + 4, AW_ATOM_SBUF);
    aw_put_be32(bad + 8, 8);  aw_put_be32(bad + 12, AW_4CC('o','p','t','s'));
    CHECK(aw_sbuf_read(bad, 16, &rau, &ral, NULL, NULL) < 0, "sbuf with no sdat refused");
}

/* The Dpba ,pba plist's PixelFormatType: the one 4-byte bplist integer (marker
 * 0x12, big-endian) among the known CoreVideo formats. 0 if absent. */
static uint32_t dpba_pixfmt(const aw_msg_view *v) {
    static const uint32_t fmts[4] = { VTPV_CV_420V, VTPV_CV_420F, VTPV_CV_X420, VTPV_CV_XF20 };
    const uint8_t *pls; size_t pl; uint32_t found = 0; int nfound = 0;
    if (aw_get_bytes(v, AW_KEY_PBA, AW_VT_PLS, &pls, &pl) != AW_PARSE_OK) return 0;
    for (size_t i = 0; i + 5 <= pl; i++)
        for (int k = 0; k < 4; k++)
            if (pls[i] == 0x12 && aw_get_be32(pls + i + 1) == fmts[k]) { found = fmts[k]; nfound++; }
    return nfound == 1 ? found : 0;
}

/* AW-FMT-01..03 (GVA cycle 3): Dpba asks for the pool format the decoder's
 * pictures need - '420v' by default, 'x420'/'xf20'/'420f' when the backend says
 * so (Apple's host: the format the hvcC's first SPS gives, by bit depth and
 * range; reims docs/video/devices.md @3b3a5a7f^ "HEVC"). */
static void test_dpba_format(void) {
    printf("-- Dpba PixelFormatType from the decoder's output format --\n");
    static const struct { const vtpv_decoder_backend *be; uint32_t fmt, want; const char *name; } cases[] = {
        { &MOCK_NOFMT, 0,            VTPV_CV_420V, "no output_format -> 420v" },
        { &MOCK,       0,            VTPV_CV_420V, "output_format 0 -> 420v" },
        { &MOCK,       VTPV_CV_X420, VTPV_CV_X420, "10-bit -> x420" },
        { &MOCK,       VTPV_CV_XF20, VTPV_CV_XF20, "10-bit full range -> xf20" },
        { &MOCK,       VTPV_CV_420F, VTPV_CV_420F, "8-bit full range -> 420f" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        aw_session_cfg cfg; memset(&cfg, 0, sizeof cfg);
        cfg.be = cases[i].be; cfg.emit = cap_emit;
        cfg.resolve_buffer = mock_resolve; cfg.copy_frame = mock_copy; cfg.put_buffer = mock_putbuf;
        aw_engine *e = aw_engine_create(&cfg);
        uint8_t m[512]; aw_msg_view v; uint8_t uuid[16]; memset(uuid, 0x60 + (int)i, 16);
        g_out_fmt = cases[i].fmt;
        aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
        ereset();
        aw_engine_deliver(e, m, build_dsta(m, uuid));
        CHECK(g_ne == 2 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DPBA, "%s: Dpba emitted", cases[i].name);
        uint32_t got = dpba_pixfmt(&v);
        CHECK(got == cases[i].want, "%s: Dpba PixelFormatType 0x%08x (want 0x%08x)", cases[i].name, got, cases[i].want);
        aw_engine_destroy(e);
    }
    g_out_fmt = 0;
}

/* A test-side bplist00 reader (Apple's binary property list format: trailer =
 * last 32 bytes {.., offset int size @6, object ref size @7, num objects @8..15,
 * top object @16..23, offset table offset @24..31}; dict 0xDn = n key refs then
 * n value refs; ASCII string 0x5n, or 0x5F + an int object for 15 or more
 * characters; int 0x1n = 2^n big-endian bytes). Independent
 * of aw_bplist.c, which writes. Looks up an integer by key in the root dict:
 * 1 found (*val), 0 key absent, -1 malformed. */
static uint64_t bp_be(const uint8_t *p, int n){ uint64_t v = 0; for (int i = 0; i < n; i++) v = v << 8 | p[i]; return v; }
static int bplist_root_int(const uint8_t *b, size_t len, const char *key, int64_t *val)
{
    if (len < 40 || memcmp(b, "bplist00", 8)) return -1;
    const uint8_t *t = b + len - 32;
    int osz = t[6], rsz = t[7];
    uint64_t nobj = bp_be(t + 8, 8), top = bp_be(t + 16, 8), oto = bp_be(t + 24, 8);
    if (!osz || !rsz || top >= nobj || oto + nobj * (uint64_t)osz > len - 32) return -1;
    #define OBJ(i) (b + bp_be(b + oto + (uint64_t)(i) * osz, osz))
    const uint8_t *d = OBJ(top);
    if ((d[0] & 0xF0) != 0xD0 || (d[0] & 0x0F) == 0x0F) return -1;
    int n = d[0] & 0x0F;
    for (int i = 0; i < n; i++) {
        const uint8_t *k = OBJ(bp_be(d + 1 + i * rsz, rsz));
        size_t kl = strlen(key), sl; const uint8_t *sp;
        if ((k[0] & 0xF0) != 0x50) continue;
        if ((k[0] & 0x0F) != 0x0F) { sl = k[0] & 0x0F; sp = k + 1; }       /* length in the marker */
        else {                                                             /* 0x5F, then an int object */
            if ((k[1] & 0xF0) != 0x10) return -1;
            int ib = 1 << (k[1] & 0x0F); sl = (size_t)bp_be(k + 2, ib); sp = k + 2 + ib;
        }
        if (sl != kl || memcmp(sp, key, kl)) continue;
        const uint8_t *v = OBJ(bp_be(d + 1 + (n + i) * rsz, rsz));
        if ((v[0] & 0xF0) != 0x10) return -1;
        *val = (int64_t)bp_be(v + 1, 1 << (v[0] & 0x0F));
        return 1;
    }
    #undef OBJ
    return 0;
}

/* AW-EXT-01..06 (CT-P010-08): Dpba ExtendedPixelsRight/Bottom = coded size minus
 * the description's, each key present only when nonzero. Reference: Apple's
 * host (AVD) on the M3 Max, 2026-10-24 (reims docs/video/devices.md "The decoder
 * session": ExtendedPixelsBottom 8 for 1920x1080 Main 10, 1088 coded; "HEVC": no
 * ExtendedPixels keys at 1280x720 / 640x360 / 128x96, coded = displayed). The
 * description here is 352x288 (build_dsta). */
static void test_dpba_extended(void) {
    printf("-- Dpba ExtendedPixels from the coded size --\n");
    static const struct { const vtpv_decoder_backend *be; int rc; uint32_t cw, ch; int64_t r, b; const char *name; } cases[] = {
        { &MOCK_CODED, 0, 352, 296, 0, 8, "AW-EXT-01 coded 8 rows taller -> Bottom 8 only" },
        { &MOCK_CODED, 0, 352, 288, 0, 0, "AW-EXT-02 coded = description -> no keys" },
        { &MOCK_CODED, 0, 368, 296, 16, 8, "AW-EXT-03 coded wider and taller -> Right 16, Bottom 8" },
        { &MOCK_CODED, 0, 320, 240, 0, 0, "AW-EXT-04 coded smaller than the description -> no keys" },
        { &MOCK_CODED, -1, 0, 0, 0, 0, "AW-EXT-05 coded size unknown -> no keys" },
        { &MOCK,       0, 0, 0, 0, 0, "AW-EXT-06 backend without coded_size -> no keys" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        aw_session_cfg cfg; memset(&cfg, 0, sizeof cfg);
        cfg.be = cases[i].be; cfg.emit = cap_emit;
        cfg.resolve_buffer = mock_resolve; cfg.copy_frame = mock_copy; cfg.put_buffer = mock_putbuf;
        aw_engine *e = aw_engine_create(&cfg);
        uint8_t m[512]; aw_msg_view v; uint8_t uuid[16]; memset(uuid, 0x70 + (int)i, 16);
        g_coded_rc = cases[i].rc; g_coded_w = cases[i].cw; g_coded_h = cases[i].ch; g_out_fmt = VTPV_CV_X420;
        aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
        ereset();
        aw_engine_deliver(e, m, build_dsta(m, uuid));
        CHECK(g_ne == 2 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DPBA, "%s: Dpba emitted", cases[i].name);
        const uint8_t *pls; size_t pl; int64_t x = -1;
        CHECK(aw_get_bytes(&v, AW_KEY_PBA, AW_VT_PLS, &pls, &pl) == AW_PARSE_OK, "%s: ,pba present", cases[i].name);
        CHECK(bplist_root_int(pls, pl, "Width", &x) == 1 && x == 352, "%s: Width 352 (got %lld)", cases[i].name, (long long)x);
        CHECK(bplist_root_int(pls, pl, "Height", &x) == 1 && x == 288, "%s: Height 288 (got %lld)", cases[i].name, (long long)x);
        int fr = bplist_root_int(pls, pl, "ExtendedPixelsRight", &x);
        CHECK(cases[i].r ? (fr == 1 && x == cases[i].r) : fr == 0, "%s: ExtendedPixelsRight (found %d, %lld)", cases[i].name, fr, (long long)x);
        int fb = bplist_root_int(pls, pl, "ExtendedPixelsBottom", &x);
        CHECK(cases[i].b ? (fb == 1 && x == cases[i].b) : fb == 0, "%s: ExtendedPixelsBottom (found %d, %lld)", cases[i].name, fb, (long long)x);
        CHECK(bplist_root_int(pls, pl, "BytesPerRowAlignment", &x) == 1 && x == 64, "%s: other keys kept", cases[i].name);
        CHECK(dpba_pixfmt(&v) == VTPV_CV_X420, "%s: PixelFormatType kept", cases[i].name);
        aw_engine_destroy(e);
    }
    g_coded_rc = -1; g_out_fmt = 0;
}

/* AW-LEND-01..02 (D-GVA-LEND-FAIL-FAST, host half): a lent buffer the host
 * cannot resolve fails THAT frame at once - the unit is still decoded (its
 * picture may be a reference of later units), then Demt -12909 without a
 * buffer, Dfub of the lent ,uui and rels of a nonzero id, as Apple's host
 * answers a frame it cannot output (reims docs/video/devices.md @3b3a5a7f^
 * "A frame that does not decode") - instead of no Demt at all (the guest then
 * waited out its 10 s reply timeout) - and the next parked unit starts. */
static void test_lend_failure(void) {
    printf("-- unresolvable lent buffer: decode, Demt -12909 no buffer, Dfub, rels, next --\n");
    aw_engine *e = mk(); uint8_t m[512]; aw_msg_view v;
    uint8_t uuid[16]; memset(uuid, 0x77, 16);
    static const uint8_t au[8] = { 0,0,0,4, 0x65, 1,2,3 };
    int64_t frm = -1; int32_t err = 0; uint8_t got[16];
    aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
    aw_engine_deliver(e, m, build_dsta(m, uuid));
    aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 30, 701, au, sizeof au));
    int dec0 = g_decode_calls, copy0 = g_copy_calls;

    g_resolve_fail = 1;
    ereset();
    CHECK(aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0x9500)) == AW_NOERR, "lend-fail: Dbuf reply status 0");
    aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 31, 702, au, sizeof au)); /* after the reply */
    CHECK(g_decode_calls == dec0 + 1, "lend-fail: the unit is still decoded (DPB kept)");
    CHECK(g_copy_calls == copy0, "lend-fail: nothing copied");
    CHECK(g_ne == 5, "lend-fail: dfrm reply, Demt, Dfub, rels, Dbuf(31) (got %d)", g_ne);
    CHECK(e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_DFRM && v.reply_id == 701, "lend-fail: dfrm reply 701");
    CHECK(e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT &&
          aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK && frm == 30 &&
          aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == AW_ERR_MALFUNCTION &&
          aw_get_uui(&v, AW_KEY_UUI, got) != AW_PARSE_OK, "lend-fail: Demt(30) -12909 without ,uui");
    CHECK(e_type(2, &v) == AW_PARSE_OK && v.type == AW_MSG_DFUB, "lend-fail: Dfub returns the lent buffer");
    uint64_t rid[4]; unsigned nr = 0;
    CHECK(e_is_rels(3) && aw_rels_read(g_e[3], g_el[3], rid, 4, &nr) == AW_PARSE_OK && nr == 1 && rid[0] == 0x9500,
          "lend-fail: rels names the lent id");
    CHECK(e_type(4, &v) == AW_PARSE_OK && v.type == AW_MSG_DBUF && aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK &&
          frm == 31, "lend-fail: Dbuf(31) started at once");

    /* AW-LEND-02: a Dbuf reply that lent no surface (id 0): no rels for id 0 */
    ereset();
    aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0));
    CHECK(g_ne == 3, "lend-none: dfrm reply, Demt, Dfub - no rels of id 0 (got %d)", g_ne);
    CHECK(e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT &&
          aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == AW_ERR_MALFUNCTION, "lend-none: Demt -12909");
    CHECK(e_type(2, &v) == AW_PARSE_OK && v.type == AW_MSG_DFUB, "lend-none: Dfub");
    g_resolve_fail = 0;

    /* the session goes on: the next frame decodes into its lent buffer */
    aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 32, 703, au, sizeof au));
    ereset();
    aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0x9600));
    CHECK(g_ne == 2 && e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT &&
          aw_get_uui(&v, AW_KEY_UUI, got) == AW_PARSE_OK, "after lend-fail: Demt(32) with buffer");
    aw_engine_destroy(e);
}

/* AW-P1-01..06 (D-GVA-PIPELINE P1 decode-ahead). Oracle = the engine without decode-ahead (the accepted
 * v44 behaviour): the emitted host->guest byte stream must be IDENTICAL with aw_engine_run_deferred called
 * after every emitting step (decode during the lend) and without it (decode on the Dbuf reply), over a
 * scenario with parked units, a dropped unit, a failed unit, an unusable lent buffer and a lend of no
 * surface. Plus the held picture across session close and engine destroy (live reload). */
static uint8_t g_wire[64][2048]; static size_t g_wirel[64]; static int g_nwire;
static void wire_take(void) { for (int i = 0; i < g_ne && g_nwire < 64; i++) { memcpy(g_wire[g_nwire], g_e[i], g_el[i]); g_wirel[g_nwire++] = g_el[i]; } ereset(); }
static int p1_scenario(int ahead, int *decodes_before_reply) {
    aw_engine *e = mk(); uint8_t m[512];
    uint8_t uuid[16]; memset(uuid, 0x5a, 16);
    static const uint8_t au[8] = { 0,0,0,4, 0x65, 1,2,3 };
    int base = g_decode_calls, ahead_hits = 0;
    g_nwire = 0; ereset();
#define STEP(expr) do { (void)(expr); if (ahead) { int b = g_decode_calls; aw_engine_run_deferred(e); ahead_hits += g_decode_calls - b; } wire_take(); } while (0)
    STEP(aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid)));
    STEP(aw_engine_deliver(e, m, build_dsta(m, uuid)));
    g_decode_drop_at = base + 1; g_decode_fail_at = base + 2;
    /* each dfrm after the previous reply, as the guest sends them; 41 parked behind 40's Demt */
#define DFRM(i) STEP(aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 40 + (i), 801 + (i), au, sizeof au)))
    DFRM(0);
    STEP(aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xA100)));   /* 40 ok            */
    DFRM(1);
    STEP(aw_engine_deliver(e, m, build_demt_reply(m, uuid)));
    STEP(aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xA200)));   /* 41 dropped       */
    DFRM(2);
    STEP(aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xA300)));   /* 42 fails         */
    DFRM(3);
    g_resolve_fail = 1;
    STEP(aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xA400)));   /* 43 lend unusable */
    g_resolve_fail = 0;
    DFRM(4);
    STEP(aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0)));        /* 44 lent nothing  */
#undef DFRM
    g_decode_drop_at = g_decode_fail_at = -1;
    int decodes = g_decode_calls - base;
    aw_engine_destroy(e);
#undef STEP
    if (decodes_before_reply) *decodes_before_reply = ahead_hits;
    return decodes;
}
static void test_p1_decode_ahead(void) {
    printf("-- P1 decode-ahead: wire-identical, held picture across close / destroy --\n");
    static uint8_t ref[64][2048]; static size_t refl[64]; int nref;
    int hits0 = -1, hits1 = -1;
    int d0 = p1_scenario(0, &hits0);
    nref = g_nwire; for (int i = 0; i < nref; i++) { memcpy(ref[i], g_wire[i], g_wirel[i]); refl[i] = g_wirel[i]; }
    int d1 = p1_scenario(1, &hits1);
    int same = nref == g_nwire;
    for (int i = 0; same && i < nref; i++) same = refl[i] == g_wirel[i] && !memcmp(ref[i], g_wire[i], refl[i]);
    CHECK(nref > 20, "P1-01: the scenario emits a real stream (%d messages)", nref);
    CHECK(same, "P1-01: emitted byte stream identical with and without decode-ahead (%d vs %d messages)", nref, g_nwire);
    CHECK(d0 == 5 && d1 == 5, "P1-02: every unit decoded exactly once either way (%d / %d)", d0, d1);
    CHECK(hits0 == 0 && hits1 == 5, "P1-03: with decode-ahead all 5 units decode before their Dbuf reply (%d)", hits1);

    /* P1-04: the lend comes back before the deferred decode ran: decoded on the reply, and a later
     * run_deferred decodes nothing more */
    {
        aw_engine *e = mk(); uint8_t m[512]; aw_msg_view v;
        uint8_t uuid[16]; memset(uuid, 0x5b, 16);
        static const uint8_t au[8] = { 0,0,0,4, 0x65, 1,2,3 };
        aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
        aw_engine_deliver(e, m, build_dsta(m, uuid));
        aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 50, 901, au, sizeof au));
        int b = g_decode_calls; ereset();
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xB100));
        CHECK(g_decode_calls == b + 1 && g_ne == 2 && e_type(1, &v) == AW_PARSE_OK && v.type == AW_MSG_DEMT,
              "P1-04: reply before the deferred decode: decoded on the reply, Demt");
        CHECK(aw_engine_run_deferred(e) == 0 && g_decode_calls == b + 1, "P1-04: nothing left to decode ahead");
        aw_engine_destroy(e);
    }
    /* P1-05: session closed (mdec) while a decoded picture is held: the decoder (and its picture) goes,
     * a late Dbuf reply for it is refused without decode or copy */
    {
        aw_engine *e = mk(); uint8_t m[512];
        uint8_t uuid[16]; memset(uuid, 0x5c, 16);
        static const uint8_t au[8] = { 0,0,0,4, 0x65, 1,2,3 };
        aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
        aw_engine_deliver(e, m, build_dsta(m, uuid));
        aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 60, 1001, au, sizeof au));
        CHECK(aw_engine_run_deferred(e) == 1 && g_held == 1, "P1-05: picture decoded ahead and held");
        int c0 = g_close_calls, cp0 = g_copy_calls, dc0 = g_decode_calls; ereset();
        aw_engine_deliver(e, m, msg0(m, AW_MSG_MDEC, AW_FLAG_GUEST_REQ, uuid));
        CHECK(g_close_calls == c0 + 1 && g_held == 0, "P1-05: close released the decoder and its held picture");
        CHECK(aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xC100)) == AW_ERR_UNKNOWN_UUID &&
              g_copy_calls == cp0 && g_decode_calls == dc0, "P1-05: late Dbuf reply refused, no decode, no copy");
        CHECK(aw_engine_run_deferred(e) == 0, "P1-05: nothing pending after close");
        aw_engine_destroy(e);
    }
    /* P1-06: engine destroyed with a held picture (device teardown / live plugin reload) */
    {
        aw_engine *e = mk(); uint8_t m[512];
        uint8_t uuid[16]; memset(uuid, 0x5d, 16);
        static const uint8_t au[8] = { 0,0,0,4, 0x65, 1,2,3 };
        aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
        aw_engine_deliver(e, m, build_dsta(m, uuid));
        aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 70, 1101, au, sizeof au));
        CHECK(aw_engine_run_deferred(e) == 1 && g_held == 1, "P1-06: in-flight unit decoded ahead");
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xD100));             /* -> AWAIT_DEMT */
        aw_engine_deliver(e, m, build_dfrm_n(m, uuid, 71, 1102, au, sizeof au));   /* parked */
        CHECK(aw_engine_run_deferred(e) == 0 && g_held == 1, "P1-06: parked unit waits, picture held");
        int c0 = g_close_calls;
        aw_engine_destroy(e);
        CHECK(g_close_calls == c0 + 1 && g_held == 0, "P1-06: destroy closes the decoder holding the picture (ASan: parked unit freed)");
    }
}


/* ---- AW-SYNC-01..08 (D-GVA-SYNC-DFRM) -------------------------------------
 * Reference (contract-B, reims docs/video/devices.md "The decoder session",
 * measured on Apple's host session, M3 Max, macOS 27.0.1, 2026-10-24):
 *   dfrm without the async flag: Dbuf, its reply, Demt (,inf 0), its reply, rels,
 *   then the dfrm reply (,err 0, ,inf 0). With it (,dfl 1): Dbuf, its reply, the
 *   dfrm reply (,inf 1), Demt (,inf 1), its reply, rels.
 *   A frame that fails / has no picture: Demt without a buffer, Dfub, rels, and
 *   (sync) the reply last.
 * The guest waits for each dfrm reply before it sends the next (reims core.md
 * "Decoding ahead"); a dfrm that arrives while a reply is owed is a frame the
 * guest gave up on: decoded, replied to, not emitted; no Dbuf asked for it, a
 * late Dbuf reply answered with Dfub + rels (reims devices.md "Where we differ
 * from Apple", decoder.rs guest_gave_up). An x86_64 guest's sync waits expire at
 * once (devices.md "What an x86_64 guest has"; our 25C56 bytes, apple-virgl
 * analysis/20261123-D-GVA-AERIAL-HEVC10.md §4.2), which AW-SYNC-08 models. */
static size_t build_dfrm_f(uint8_t *m, const uint8_t *uuid, int64_t frm, uint64_t rid,
                           const uint8_t *au, size_t aul, uint32_t dfl) {
    uint8_t sbf[256];
    size_t sl = aw_sbuf_write(sbf, sizeof sbf, NULL, au, aul);
    aw_builder b; aw_builder_init(&b, m, 512);
    aw_build_header(&b, AW_MSG_DFRM, AW_FLAG_GUEST_REQ, uuid, rid);
    aw_put_s64(&b, AW_KEY_FRM, frm);
    aw_put_bytes(&b, AW_KEY_SBF, AW_VT_SBF, sbf, sl);
    aw_put_u32(&b, AW_KEY_DFL, dfl);
    return aw_build_finalize(&b);
}
static size_t build_dbuf_reply_id(uint8_t *m, const uint8_t *uuid, uint64_t mapid, uint64_t rid) {
    uint64_t ids[AW_SUBS_IDS] = { mapid, 0, 0, 0, 0 };
    size_t sl = aw_subs_write(m, 256, ids);
    uint8_t bu[16]; memset(bu, 0xB0, 16);
    aw_builder b; aw_builder_init(&b, m + sl, 256 - sl);
    aw_build_header(&b, AW_MSG_DBUF, AW_FLAG_GUEST_REPLY, uuid, rid);
    aw_put_s32(&b, AW_KEY_ERR, 0);
    aw_put_uui(&b, AW_KEY_UUI, bu);
    return sl + aw_build_finalize(&b);
}
static size_t build_demt_reply_id(uint8_t *m, const uint8_t *uuid, uint64_t rid) {
    aw_builder b; aw_builder_init(&b, m, 256);
    aw_build_header(&b, AW_MSG_DEMT, AW_FLAG_GUEST_REPLY, uuid, rid);
    aw_put_s32(&b, AW_KEY_ERR, 0);
    return aw_build_finalize(&b);
}
static int is_msg(int i, uint32_t type, aw_msg_view *v) {
    return i < g_ne && !e_is_rels(i) && e_type(i, v) == AW_PARSE_OK && v->type == type;
}
static int is_dfrm_reply(int i, uint64_t rid, uint32_t want_inf) {
    aw_msg_view v; int32_t err = 1; uint32_t inf = 0xff;
    return is_msg(i, AW_MSG_DFRM, &v) && v.flags == AW_FLAG_HOST_REPLY && v.reply_id == rid &&
           aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK && err == 0 &&
           aw_get_u32(&v, AW_KEY_INF, &inf) == AW_PARSE_OK && inf == want_inf;
}
static aw_engine *open_started(uint8_t *uuid, uint8_t fill) {
    aw_engine *e = mk(); uint8_t m[512];
    memset(uuid, fill, 16);
    aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
    aw_engine_deliver(e, m, build_dsta(m, uuid));
    return e;
}

static void test_sync_dfrm(void) {
    printf("-- D-GVA-SYNC-DFRM: sync order, Demt ,inf, given-up frames --\n");
    static const uint8_t au[8] = { 0,0,0,4, 0x65, 1,2,3 };
    uint8_t m[512], uuid[16], got[16]; aw_msg_view v; uint32_t inf = 0xff; int32_t err = 1;

    /* AW-SYNC-01: a sync frame: Dbuf; reply -> Demt(,inf 0) alone; reply -> rels, then the dfrm reply (inf 0) */
    {
        aw_engine *e = open_started(uuid, 0x61);
        ereset();
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 1, 1201, au, sizeof au, 0));
        CHECK(g_ne == 1 && is_msg(0, AW_MSG_DBUF, &v), "SYNC-01: Dbuf first");
        uint64_t dbuf_id = v.reply_id;
        ereset();
        aw_engine_deliver(e, m, build_dbuf_reply_id(m, uuid, 0xE100, dbuf_id));
        CHECK(g_ne == 1 && is_msg(0, AW_MSG_DEMT, &v) && aw_get_u32(&v, AW_KEY_INF, &inf) == AW_PARSE_OK && inf == 0 &&
              aw_get_uui(&v, AW_KEY_UUI, got) == AW_PARSE_OK, "SYNC-01: Dbuf reply -> Demt (,inf 0, buffer), no dfrm reply yet (got %d)", g_ne);
        uint64_t demt_id = v.reply_id;
        ereset();
        aw_engine_deliver(e, m, build_demt_reply_id(m, uuid, demt_id));
        CHECK(g_ne == 2 && e_is_rels(0) && is_dfrm_reply(1, 1201, 0), "SYNC-01: Demt reply -> rels, then dfrm reply (err 0, inf 0)");
        aw_engine_destroy(e);
    }
    /* AW-SYNC-02: an async frame: dfrm reply (inf 1) before Demt (inf 1) */
    {
        aw_engine *e = open_started(uuid, 0x62);
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 1, 1301, au, sizeof au, 1));
        ereset();
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xE200));
        CHECK(g_ne == 2 && is_dfrm_reply(0, 1301, 1) && is_msg(1, AW_MSG_DEMT, &v) &&
              aw_get_u32(&v, AW_KEY_INF, &inf) == AW_PARSE_OK && inf == 1, "SYNC-02: async: dfrm reply (inf 1), Demt (inf 1)");
        ereset();
        aw_engine_deliver(e, m, build_demt_reply(m, uuid));
        CHECK(g_ne == 1 && e_is_rels(0), "SYNC-02: async: Demt reply -> rels only");
        aw_engine_destroy(e);
    }
    /* AW-SYNC-03: sync frames that fail, have no picture, or cannot be lent: Demt (no buffer), Dfub, rels, reply last */
    {
        aw_engine *e = open_started(uuid, 0x63);
        int base = g_decode_calls;
        g_decode_fail_at = base; g_decode_drop_at = base + 1;
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 1, 1401, au, sizeof au, 0));
        ereset();
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xE300));
        CHECK(g_ne == 4 && is_msg(0, AW_MSG_DEMT, &v) && aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK &&
              err == AW_ERR_MALFUNCTION && aw_get_u32(&v, AW_KEY_INF, &inf) == AW_PARSE_OK && inf == 0 &&
              aw_get_uui(&v, AW_KEY_UUI, got) != AW_PARSE_OK && is_msg(1, AW_MSG_DFUB, &v) && e_is_rels(2) &&
              is_dfrm_reply(3, 1401, 0), "SYNC-03: failed: Demt -12909 (inf 0), Dfub, rels, reply last");
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 2, 1402, au, sizeof au, 0));
        ereset();
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xE301));
        CHECK(g_ne == 4 && is_msg(0, AW_MSG_DEMT, &v) && aw_get_u32(&v, AW_KEY_INF, &inf) == AW_PARSE_OK && inf == 0x2 &&
              is_msg(1, AW_MSG_DFUB, &v) && e_is_rels(2) && is_dfrm_reply(3, 1402, 0),
              "SYNC-03: no picture: Demt FrameDropped (inf 0x2), Dfub, rels, reply last");
        g_decode_fail_at = g_decode_drop_at = -1;
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 3, 1403, au, sizeof au, 0));
        g_resolve_fail = 1; ereset();
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xE302));
        g_resolve_fail = 0;
        CHECK(g_ne == 4 && is_msg(0, AW_MSG_DEMT, &v) && is_msg(1, AW_MSG_DFUB, &v) && e_is_rels(2) &&
              is_dfrm_reply(3, 1403, 0), "SYNC-03: unlendable: Demt, Dfub, rels, reply last");
        aw_engine_destroy(e);
    }
    /* AW-SYNC-04: given up while its Dbuf waits: the next dfrm replies to it (decoded, not emitted) and
     * starts; the late Dbuf reply is answered Dfub + rels, nothing decoded or copied; the next frame goes on */
    {
        aw_engine *e = open_started(uuid, 0x64);
        ereset();
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 1, 1501, au, sizeof au, 0));
        is_msg(0, AW_MSG_DBUF, &v); uint64_t dbuf1 = v.reply_id;
        int d0 = g_decode_calls, c0 = g_copy_calls;
        ereset();
        CHECK(aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 2, 1502, au, sizeof au, 0)) == AW_NOERR, "SYNC-04: dfrm 2 accepted");
        CHECK(g_ne == 2 && is_dfrm_reply(0, 1501, 0) && is_msg(1, AW_MSG_DBUF, &v), "SYNC-04: reply(1) then Dbuf(2) (got %d)", g_ne);
        uint64_t dbuf2 = v.reply_id; int64_t frm = -1;
        CHECK(aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK && frm == 2 && dbuf2 != dbuf1, "SYNC-04: Dbuf names frame 2");
        CHECK(g_decode_calls == d0 + 1 && g_copy_calls == c0, "SYNC-04: the given-up unit is decoded, not copied");
        ereset();
        CHECK(aw_engine_deliver(e, m, build_dbuf_reply_id(m, uuid, 0xE400, dbuf1)) == AW_NOERR, "SYNC-04: late Dbuf reply status 0");
        uint64_t rid[4]; unsigned nr = 0;
        CHECK(g_ne == 2 && is_msg(0, AW_MSG_DFUB, &v) && e_is_rels(1) && aw_rels_read(g_e[1], g_el[1], rid, 4, &nr) == AW_PARSE_OK &&
              nr == 1 && rid[0] == 0xE400, "SYNC-04: late Dbuf reply -> Dfub + rels of its lent id");
        CHECK(g_decode_calls == d0 + 1 && g_copy_calls == c0, "SYNC-04: nothing decoded or copied for it");
        ereset();
        aw_engine_deliver(e, m, build_dbuf_reply_id(m, uuid, 0xE401, dbuf2));
        CHECK(g_ne == 1 && is_msg(0, AW_MSG_DEMT, &v) && aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK && frm == 2,
              "SYNC-04: frame 2 still emitted into its own buffer");
        aw_engine_destroy(e);
    }
    /* AW-SYNC-05: given up while its Demt waits (sync): the next dfrm releases it (rels), replies, starts;
     * the late Demt reply is taken without effect */
    {
        aw_engine *e = open_started(uuid, 0x65);
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 1, 1601, au, sizeof au, 0));
        ereset();
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xE500));
        is_msg(0, AW_MSG_DEMT, &v); uint64_t demt1 = v.reply_id;
        int p0 = g_putbuf_calls;
        ereset();
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 2, 1602, au, sizeof au, 0));
        uint64_t rid[4]; unsigned nr = 0;
        CHECK(g_ne == 3 && e_is_rels(0) && aw_rels_read(g_e[0], g_el[0], rid, 4, &nr) == AW_PARSE_OK && rid[0] == 0xE500 &&
              is_dfrm_reply(1, 1601, 0) && is_msg(2, AW_MSG_DBUF, &v), "SYNC-05: rels(1), reply(1), Dbuf(2) (got %d)", g_ne);
        CHECK(g_putbuf_calls == p0 + 1, "SYNC-05: the host lets the buffer go");
        ereset();
        CHECK(aw_engine_deliver(e, m, build_demt_reply_id(m, uuid, demt1)) == AW_NOERR && g_ne == 0,
              "SYNC-05: late Demt reply taken, nothing emitted");
        aw_engine_destroy(e);
    }
    /* AW-SYNC-06: async units parked behind a Demt: a parked unit with a later one behind it was given up
     * on: decoded and replied, not emitted; only the last starts */
    {
        aw_engine *e = open_started(uuid, 0x66);
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 1, 1701, au, sizeof au, 1));
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xE600));     /* reply(1) + Demt(1) */
        ereset();
        for (int i = 2; i <= 4; i++)
            aw_engine_deliver(e, m, build_dfrm_f(m, uuid, i, 1700 + i, au, sizeof au, 1));
        CHECK(g_ne == 0, "SYNC-06: 2..4 parked");
        int d0 = g_decode_calls; ereset();
        aw_engine_deliver(e, m, build_demt_reply(m, uuid));
        int64_t frm = -1;
        CHECK(g_ne == 4 && e_is_rels(0) && is_dfrm_reply(1, 1702, 1) && is_dfrm_reply(2, 1703, 1) &&
              is_msg(3, AW_MSG_DBUF, &v) && aw_get_s64(&v, AW_KEY_FRM, &frm) == AW_PARSE_OK && frm == 4,
              "SYNC-06: rels, reply(2), reply(3), Dbuf(4) (got %d)", g_ne);
        CHECK(g_decode_calls == d0 + 2, "SYNC-06: 2 and 3 decoded (references kept)");
        aw_engine_destroy(e);
    }
    /* AW-SYNC-07: the park bound refuses nothing: past AW_PARK_MAX the oldest parked unit is given up */
    {
        aw_engine *e = open_started(uuid, 0x67);
        aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 1, 1801, au, sizeof au, 1));
        aw_engine_deliver(e, m, build_dbuf_reply(m, uuid, 0xE700));
        int ok = 1; ereset();
        for (int i = 0; i < 20; i++)
            ok &= aw_engine_deliver(e, m, build_dfrm_f(m, uuid, 2 + i, 1802 + i, au, sizeof au, 1)) == AW_NOERR;
        CHECK(ok, "SYNC-07: 20 dfrms behind a Demt all accepted");
        CHECK(g_ne == 4 && is_dfrm_reply(0, 1802, 1) && is_dfrm_reply(3, 1805, 1),
              "SYNC-07: the 4 oldest past the bound given up (got %d)", g_ne);
        aw_engine_destroy(e);
    }
    /* AW-SYNC-08: an unpatched x86_64 guest's sync stream: dfrm after dfrm, no Dbuf ever answered. Every dfrm
     * is accepted and replied (one frame behind), each unit decoded once in order, no refusal, no deadlock */
    {
        aw_engine *e = open_started(uuid, 0x68);
        int d0 = g_decode_calls, ok = 1, replies = 0, dbufs = 0;
        for (int i = 0; i < 50; i++) {
            ereset();
            ok &= aw_engine_deliver(e, m, build_dfrm_f(m, uuid, i, 1900 + i, au, sizeof au, 0)) == AW_NOERR;
            for (int k = 0; k < g_ne; k++) {
                if (is_dfrm_reply(k, 1900 + i - 1, 0)) replies++;
                else if (is_msg(k, AW_MSG_DBUF, &v)) dbufs++;
            }
            if (aw_engine_run_deferred(e) > 1) ok = 0;   /* P1 may decode the newest ahead */
        }
        CHECK(ok, "SYNC-08: 50 sync dfrms accepted");
        CHECK(replies == 49 && dbufs == 50, "SYNC-08: 49 replies, 50 Dbufs (got %d, %d)", replies, dbufs);
        CHECK(g_decode_calls == d0 + 50, "SYNC-08: each unit decoded once (%d)", g_decode_calls - d0);
        aw_engine_destroy(e);
    }
}

/* VT-SYNC-WAIT-REPORT: the reserved header word of a dsta reaches the backend's open, for that dsta only. The bytes are
 * typed in; apple-virgl core/test/vt_guest_facts_tests.c checks that the guest's driver writes them. */
static void test_sync_wait_report(void) {
    static const uint8_t yes[8] = { 'u', 'q', 'g', 'f', 0, 1, 0, 1 };
    static const struct { uint8_t w[8]; int says; const char *what; } c[] = {
        { { 0 }, 0, "0 (Apple's framework, any older driver)" }, { { 'u', 'q', 'g', 'f', 0, 1, 0, 1 }, 1, "repaired" },
        { { 0 }, 0, "0 right after a repaired one" }, { { 'u', 'q', 'g', 'f', 0, 2, 0, 1 }, 0, "a later version" },
        { { 'u', 'q', 'g', 'f', 0, 1, 0, 0 }, 0, "version 1 without the fact" }, { { 0, 0, 0, 0, 0, 0, 0, 1 }, 0, "a bare 1" },
        { { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }, 0, "all ones" }, { { 0x5a, 0x17, 0x99, 0x03, 0xe1, 0x42, 0x10, 0x7c }, 0, "noise" },
    };
    uint8_t m[640];
    printf("-- the guest's report on its synchronous wait --\n");
    aw_session_cfg cfg = { .be = &MOCK, .emit = cap_emit };
    aw_engine *e = aw_engine_create(&cfg);
    g_asked = e;
    CHECK(aw_engine_dsta_sync_wait(NULL) == 0 && aw_engine_dsta_sync_wait(e) == 0, "no dsta: no report");
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        uint8_t uuid[16] = { 0x90, (uint8_t)i };
        aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
        size_t n = build_dsta(m, uuid);
        memcpy(m + 0x28, c[i].w, 8);
        g_answer = -1;
        CHECK(aw_engine_deliver(e, m, n) == AW_NOERR && g_answer == c[i].says, "%s: %d (got %d)", c[i].what, c[i].says, g_answer);
        CHECK(aw_engine_dsta_sync_wait(e) == 0, "%s: gone after the dsta", c[i].what);
    }
    {   /* the header the word belongs to is the first vtpv atom; a word in the +dec says nothing about the dsta */
        uint8_t uuid[16] = { 0x91 }, s[704];
        static const uint64_t ids[AW_SUBS_IDS] = { 1 };
        size_t n = msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid);
        memcpy(m + 0x28, yes, 8);
        aw_engine_deliver(e, m, n);
        n = build_dsta(m, uuid);
        size_t sl = aw_subs_write(s, sizeof s, ids);
        memcpy(s + sl, m, n);
        g_answer = -1;
        CHECK(aw_engine_deliver(e, s, sl + n) == AW_NOERR && g_answer == 0, "a word in +dec only: 0 (got %d)", g_answer);
        uuid[1] = 1;
        aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid));
        n = build_dsta(m, uuid);
        memcpy(s + sl, m, n);
        memcpy(s + sl + 0x28, yes, 8);
        g_answer = -1;
        CHECK(aw_engine_deliver(e, s, sl + n) == AW_NOERR && g_answer == 1, "after a subs box: 1 (got %d)", g_answer);
    }
    g_asked = NULL;
    aw_engine_destroy(e);
}

/* ---- VIDEO-SESSION-LEAK-16: places, refusals, dead clients, resets ---- *
 * Oracle: VideoToolbox 25C56 (macOS 26.2, x86_64). VTParavirtualizationHostSessionDeliverMessageFromGuest 0x7ff8151562da,
 * +dec -> 0x7ff81519283c: a decoder that cannot be created is answered with the ordinary reply (,err = the error, ,ver, ,hin)
 * and status 0. The guest's decoder selection (0x7ff81515bb30) goes on to its next decoder after any ,err but 0;
 * VTIsHardwareDecodeSupported (0x7ff814b5dcf3) reads -12913 alone as "there is one, not now".
 * Guest kext 15.0.0 (arm64e): sendForgetUUIDMessageToHost 0x884b2a0 sends the bare 48-byte header; a lent surface stays the
 * host's until a rels names it. */
static char g_note[8][160]; static int g_notes;
static void cap_note(void *c, const char *l) { (void)c; if (g_notes < 8) snprintf(g_note[g_notes], sizeof g_note[0], "%s", l); g_notes++; }
static aw_engine *mk_note(void) {
    aw_session_cfg cfg; memset(&cfg, 0, sizeof cfg);
    cfg.be = &MOCK; cfg.emit = cap_emit;
    cfg.resolve_buffer = mock_resolve; cfg.copy_frame = mock_copy; cfg.put_buffer = mock_putbuf;
    cfg.note = cap_note;
    g_notes = 0; ereset();
    return aw_engine_create(&cfg);
}
/* the next calloc fails (Makefile: --wrap=calloc): the host has no memory for one more place */
static int g_no_memory;
void *__real_calloc(size_t n, size_t z);
void *__wrap_calloc(size_t n, size_t z);
void *__wrap_calloc(size_t n, size_t z) { if (g_no_memory) { g_no_memory = 0; return NULL; } return __real_calloc(n, z); }
/* the 48 bytes of Apple's driver: size, 'vtpv', '-uui', flags 0, UUID, 16 bytes 0 */
static size_t forget(uint8_t *m, const uint8_t *u) {
    static const uint8_t h[16] = { 0,0,0,48, 'v','t','p','v', '-','u','u','i', 0,0,0,0 };
    memset(m, 0, 48); memcpy(m, h, 16); memcpy(m + 16, u, 16);
    return 48;
}
static const uint8_t *uid(unsigned i) { static uint8_t u[16]; memset(u, 0, 16); u[0] = 0xd0; u[1] = (uint8_t)i; u[2] = (uint8_t)(i >> 8); u[15] = 1; return u; }
static int32_t opendec(aw_engine *e, unsigned i) { uint8_t m[512]; ereset(); return aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uid(i))); }
static int32_t open_err(void) { aw_msg_view v; int32_t x = 1; if (g_ne == 1 && e_type(0, &v) == AW_PARSE_OK && v.type == AW_MSG_PDEC) aw_get_s32(&v, AW_KEY_ERR, &x); return x; }
/* rels boxes in the capture; *id = the last one's only id */
static int rels_seen(uint64_t *id) {
    int n = 0; uint64_t ids[8]; unsigned k = 0;
    for (int i = 0; i < g_ne && i < MAXE; i++)
        if (e_is_rels(i)) { n++; if (aw_rels_read(g_e[i], g_el[i], ids, 8, &k) == AW_PARSE_OK && k == 1 && id) *id = ids[0]; }
    return n;
}
/* a started session; frames: 0 none, 1 its Dbuf is out, 2 its Demt is out (surface `map`) */
static void upto(aw_engine *e, unsigned i, int state, uint64_t map) {
    uint8_t m[512]; const uint8_t au[8] = { 0,0,0,4, 0x65, 1, 2, 3 };
    opendec(e, i);
    aw_engine_deliver(e, m, build_dsta(m, uid(i)));
    if (state >= 1) aw_engine_deliver(e, m, build_dfrm_n(m, uid(i), 40, 801, au, sizeof au));
    if (state >= 2) aw_engine_deliver(e, m, build_dbuf_reply(m, uid(i), map));
    ereset();
}
static void test_places(void) {
    uint8_t m[512], ok[2048]; size_t okn; aw_msg_view v; uint64_t id = 0;
    printf("-- VIDEO-SESSION-LEAK-16 --\n");

    /* VSL-01: no memory for one more: answered, and the reply differs from a good one in ,err alone */
    aw_engine *e = mk_note();
    for (unsigned i = 0; i < 16; i++) CHECK(opendec(e, i) == AW_NOERR && open_err() == 0, "VSL-01: open %u", i);
    okn = g_el[0]; memcpy(ok, g_e[0], okn);
    g_no_memory = 1;
    CHECK(opendec(e, 16) == AW_NOERR && g_ne == 1 && open_err() == -12913 && !g_no_memory, "VSL-01: refused: status 0, a reply, ,err -12913 (got %d)", open_err());
    {
        int at = -1, diff = 0;
        CHECK(e_type(0, &v) == AW_PARSE_OK && !memcmp(v.uuid, uid(16), 16) && v.reply_id == 7 && (v.flags & AW_FLAG_HOST_REPLY), "VSL-01: it answers that request");
        for (size_t k = 48; k < okn && okn == g_el[0]; k++) if (ok[k] != g_e[0][k]) { diff++; if (at < 0) at = (int)k; }
        CHECK(okn == g_el[0] && diff && diff <= 4 && at >= 48, "VSL-01: ,ver and ,hin as in a good reply (%d bytes differ from %d)", diff, at);
    }
    CHECK(aw_engine_deliver(e, m, build_dsta(m, uid(16))) == AW_ERR_UNKNOWN_UUID, "VSL-01: a refused UUID has no session");
    CHECK(g_notes == 1 && strstr(g_note[0], "16 sessions are open and there is no memory"), "VSL-02: one line names the reason (%d: %s)", g_notes, g_notes ? g_note[0] : "");
    CHECK(opendec(e, 16) == AW_NOERR && open_err() == 0 && aw_engine_deliver(e, m, build_dsta(m, uid(16))) == AW_NOERR, "VSL-01: with memory again it opens and starts");
    aw_engine_destroy(e);

    /* VSL-09: the table grows (Apple's host has no limit); every session keeps its own state while it does */
    e = mk_note();
    upto(e, 0, 2, 0x9900);
    for (unsigned i = 1; i < 1024; i++) if (opendec(e, i) != AW_NOERR || open_err() != 0) { CHECK(0, "VSL-09: open %u: %d", i, open_err()); break; }
    CHECK(aw_engine_open_sessions(e) == 1024 && g_notes == 0, "VSL-09: 1024 open, no line (%u, %d)", aw_engine_open_sessions(e), g_notes);
    ereset();
    CHECK(aw_engine_deliver(e, m, build_demt_reply(m, uid(0))) == AW_NOERR && rels_seen(&id) == 1 && id == 0x9900, "VSL-09: the first one's picture goes on");
    CHECK(aw_engine_deliver(e, m, build_dsta(m, uid(1023))) == AW_NOERR, "VSL-09: the last one starts");
    CHECK(opendec(e, 1024) == AW_NOERR && open_err() == -12913, "VSL-10: the bound against a broken guest: ,err -12913 (got %d)", open_err());
    CHECK(g_notes == 1 && strstr(g_note[0], "1024 sessions are open (refused 1"), "VSL-10: %s", g_notes ? g_note[0] : "");
    for (unsigned i = 1; i < 100; i++) opendec(e, 1024 + i);
    CHECK(g_notes == 7, "VSL-02: 100 refusals: lines at 1 2 4 8 16 32 64 (got %d)", g_notes);
    aw_engine_deliver(e, m, forget(m, uid(500)));
    CHECK(opendec(e, 1024) == AW_NOERR && open_err() == 0 && aw_engine_open_sessions(e) == 1024, "VSL-09: a closed place is used again");
    aw_engine_destroy(e);
    e = mk_note();
    for (unsigned i = 0; i < 16; i++) opendec(e, i);

    /* VSL-03: the guest's bare -uui frees the place; again, and for an unknown UUID: 0 */
    ereset();
    CHECK(aw_engine_deliver(e, m, forget(m, uid(3))) == AW_NOERR && aw_engine_open_sessions(e) == 15 && g_ne == 0, "VSL-03: -uui closes, silently");
    CHECK(aw_engine_deliver(e, m, forget(m, uid(3))) == AW_NOERR && aw_engine_deliver(e, m, forget(m, uid(200))) == AW_NOERR &&
          aw_engine_open_sessions(e) == 15, "VSL-03: an unknown UUID is 0");
    CHECK(opendec(e, 200) == AW_NOERR && open_err() == 0, "VSL-03: the place is free again");
    ereset();
    CHECK(aw_engine_reset(e) == 16 && aw_engine_open_sessions(e) == 0 && g_ne == 0, "VSL-04: a reset closes all 16, silently");
    CHECK(aw_engine_reset(e) == 0 && opendec(e, 0) == AW_NOERR && open_err() == 0, "VSL-04: and they open again");
    aw_engine_destroy(e);

    /* VSL-05: a dead client in each state of a picture: every surface is named exactly once */
    e = mk_note();
    upto(e, 1, 1, 0); aw_engine_deliver(e, m, forget(m, uid(1)));
    CHECK(rels_seen(NULL) == 0, "VSL-05: Dbuf unanswered: no surface yet");
    CHECK(aw_engine_deliver(e, m, build_dbuf_reply(m, uid(1), 0x7100)) == AW_ERR_UNKNOWN_UUID && rels_seen(&id) == 1 && id == 0x7100,
          "VSL-05: the late lend goes back at once (%d, %#llx)", rels_seen(NULL), (unsigned long long)id);
    g_putbuf_calls = g_close_calls = 0;
    upto(e, 2, 2, 0x7200); aw_engine_deliver(e, m, forget(m, uid(2)));
    CHECK(rels_seen(&id) == 1 && id == 0x7200 && g_putbuf_calls == 1 && g_close_calls == 1, "VSL-05: Demt unanswered: its surface goes back with the close");
    CHECK(aw_engine_deliver(e, m, build_demt_reply(m, uid(2))) == AW_ERR_UNKNOWN_UUID && rels_seen(NULL) == 1, "VSL-05: a late Demt reply adds none");
    upto(e, 3, 2, 0x7300);
    aw_engine_deliver(e, m, build_demt_reply(m, uid(3))); aw_engine_deliver(e, m, forget(m, uid(3)));
    CHECK(rels_seen(&id) == 1 && id == 0x7300, "VSL-05: picture done, then closed: one rels");

    /* VSL-06: refused lends */
    upto(e, 4, 2, 0x7400);
    CHECK(aw_engine_deliver(e, m, build_dbuf_reply(m, uid(4), 0x7400)) == AW_ERR_MALFORMED && rels_seen(NULL) == 0,
          "VSL-06: the same surface twice: its picture still holds it");
    CHECK(aw_engine_deliver(e, m, build_dbuf_reply(m, uid(4), 0x7401)) == AW_ERR_MALFORMED && rels_seen(&id) == 1 && id == 0x7401,
          "VSL-06: another surface nobody asked for goes back");
    aw_engine_deliver(e, m, build_dbuf_reply(m, uid(4), 0));
    CHECK(rels_seen(NULL) == 1, "VSL-06: no surface, no rels");
    aw_engine_deliver(e, m, build_demt_reply(m, uid(4)));
    CHECK(rels_seen(&id) == 2 && id == 0x7400, "VSL-06: the picture's own rels follows its Demt");

    /* VSL-07: a reset in each state: nothing is sent, buffers and decoders are given back */
    upto(e, 5, 1, 0); upto(e, 6, 2, 0x7600);
    g_putbuf_calls = g_close_calls = 0;
    CHECK(aw_engine_reset(e) == 3 && g_ne == 0 && g_putbuf_calls == 1 && g_close_calls == 3, "VSL-07: silent; buffers %d, decoders %d", g_putbuf_calls, g_close_calls);
    aw_engine_destroy(e);
    e = mk_note(); upto(e, 7, 2, 0x7700); aw_engine_destroy(e);
    CHECK(g_ne == 0, "VSL-08: the end of the engine sends nothing");

    /* VSL-11: a reply nobody waits for is no request either: refused before anything changes */
    e = mk_note(); opendec(e, 1); ereset();
    static const uint32_t none[] = { AW_MSG_DECS, AW_MSG_ENCS, AW_MSG_DCAP, AW_MSG_PDEC, AW_MSG_MDEC, AW_MSG_MUUI, AW_MSG_MALL };
    for (unsigned i = 0; i < sizeof none / sizeof *none; i++)
        CHECK(aw_engine_deliver(e, m, msg0(m, none[i], AW_FLAG_GUEST_REPLY, uid(none[i] == AW_MSG_PDEC ? 9 : 1))) == AW_ERR_MALFORMED && g_ne == 0 && aw_engine_open_sessions(e) == 1,
              "VSL-11: type %u as a reply: %d sent, %u open", i, g_ne, aw_engine_open_sessions(e));
    aw_engine_destroy(e);
}

/* VSL-12: what aw_engine_owes promises, on which the device's ring relies: a message from queue 0 emits at once at most what it
 * does not add to the debt, AW_MSG_OWES together; the end of a job never emits more than the debt it takes away. A guest that
 * sends anything at any time, a worker whose jobs end at any time (single-threaded: the queue is this array). */
static aw_job *g_job[4096]; static unsigned g_jobs, g_refuse;
static uint64_t g_req[2]; static unsigned g_sent;
static int take_job(void *c, aw_job *j) { (void)c; if (g_refuse || g_jobs == 4096) return -1; g_job[g_jobs++] = j; return 0; }
static void count_emit(void *c, const uint8_t *m, size_t n)
{
    aw_msg_view v; (void)c; g_sent++;
    if (aw_get_be32(m + 4) == AW_ATOM_VTPV && aw_parse(m, n, &v) == AW_PARSE_OK && (v.type == AW_MSG_DBUF || v.type == AW_MSG_DEMT)) g_req[v.type == AW_MSG_DEMT] = v.reply_id;
}
static unsigned rnd(unsigned n) { static uint32_t x = 2463534242u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x % n; }
static void end_job(aw_engine *e)
{
    aw_job *j = g_job[0];
    memmove(g_job, g_job + 1, --g_jobs * sizeof *g_job);
    do aw_job_work(e, j); while (aw_job_complete(e, j));
}
static aw_engine *mk_jobs(void)
{
    aw_session_cfg cfg; memset(&cfg, 0, sizeof cfg);
    cfg.be = &MOCK; cfg.emit = count_emit; cfg.submit_job = take_job;
    cfg.resolve_buffer = mock_resolve; cfg.copy_frame = mock_copy; cfg.put_buffer = mock_putbuf;
    g_jobs = g_refuse = g_sent = 0;
    return aw_engine_create(&cfg);
}
static void test_owes(void)
{
    static const uint8_t au[8] = { 0,0,0,4, 0x65, 1, 2, 3 };
    uint8_t m[512]; unsigned most_at_once = 0, most_job = 0, most_debt = 0, bad = 0;
    printf("-- VSL-12 --\n");
    aw_engine *e = mk_jobs();
    for (unsigned step = 0; step < 600000 && bad < 5; step++) {
        const unsigned owed = aw_engine_owes(e), a = rnd(100);
        const uint8_t *u = uid(rnd(3));
        g_sent = 0; g_resolve_fail = rnd(4) == 0; g_refuse = rnd(50) == 0;
        g_decode_fail_at = rnd(6) ? -1 : g_decode_calls; g_decode_drop_at = rnd(6) ? -1 : g_decode_calls;
        const uint64_t map = rnd(5) ? 0x9000 + step : 0;
        size_t n;
        if (a < 26 && g_jobs) {
            end_job(e);
            if (g_sent > most_job) most_job = g_sent;
            if (g_sent + aw_engine_owes(e) > owed) { bad++; CHECK(0, "VSL-12: step %u: a job's end: %u sent, debt %u -> %u", step, g_sent, owed, aw_engine_owes(e)); }
            continue;
        }
        if (a < 30)      n = msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, u);
        else if (a < 36) n = build_dsta(m, u);
        else if (a < 60) n = build_dfrm_f(m, u, step, step, au, sizeof au, rnd(8) != 0);
        else if (a < 76) n = build_dbuf_reply_id(m, u, map, rnd(8) ? g_req[0] : g_req[0] - 1);
        else if (a < 88) n = build_demt_reply_id(m, u, rnd(8) ? g_req[1] : g_req[1] - 1);
        else if (a < 89) n = msg0(m, rnd(2) ? AW_MSG_MDEC : AW_MSG_DINV, 0, u);
        else if (a < 90) n = rnd(4) ? forget(m, u) : msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REPLY, u);
        else { static const uint32_t t[] = { AW_MSG_DCAN, AW_MSG_DFIN, AW_MSG_DSUP, AW_MSG_DSET, AW_MSG_DECS, AW_MSG_ENCS, AW_MSG_DCAP, AW_MSG_MALL, AW_MSG_DCOP };
               n = msg0(m, t[rnd(9)], AW_FLAG_GUEST_REQ, u); }
        aw_engine_deliver(e, m, n);
        const unsigned now = aw_engine_owes(e);
        if (g_sent > most_at_once) most_at_once = g_sent;
        if (now > most_debt) most_debt = now;
        if (g_sent + now > owed + AW_MSG_OWES) { bad++; CHECK(0, "VSL-12: step %u, type %.4s: %u sent, debt %u -> %u", step, (const char *)m, g_sent, owed, now); }
    }
    g_refuse = 0; g_resolve_fail = 0; g_decode_fail_at = g_decode_drop_at = -1;
    while (g_jobs) end_job(e);
    CHECK(aw_engine_owes(e) == 0, "VSL-12: no job, no debt (%u)", aw_engine_owes(e));
    printf("   at once at most %u, at a job's end %u, debt up to %u\n", most_at_once, most_job, most_debt);
    CHECK(most_at_once > 4 && most_job > 4 && most_debt > 3 * AW_MSG_OWES, "VSL-12: the run reached parked units and several held messages");
    aw_engine_destroy(e);

    /* the most one message sends: a Demt reply with 16 units parked behind its picture */
    e = mk_jobs();
    aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uid(1))); aw_engine_deliver(e, m, build_dsta(m, uid(1)));
    aw_engine_deliver(e, m, build_dfrm_f(m, uid(1), 1, 1, au, sizeof au, 1));
    aw_engine_deliver(e, m, build_dbuf_reply_id(m, uid(1), 0x9100, g_req[0]));
    CHECK(aw_engine_owes(e) == 4, "VSL-12: a landing owes 4 (%u)", aw_engine_owes(e));
    while (g_jobs) end_job(e);
    for (unsigned i = 0; i < 16; i++) aw_engine_deliver(e, m, build_dfrm_f(m, uid(1), 2 + i, 2 + i, au, sizeof au, 1));
    g_sent = 0; aw_engine_deliver(e, m, build_demt_reply_id(m, uid(1), g_req[1]));
    CHECK(g_sent == 17, "VSL-12: rels, 15 replies, Dbuf (%u)", g_sent);
    while (g_jobs) aw_job_discard(e, g_job[--g_jobs]);       /* as the worker does before the engine goes */
    aw_engine_destroy(e);

    /* a client that dies while a unit given up on still decodes: the close waits for it, and sends the rels then */
    e = mk_jobs();
    aw_engine_deliver(e, m, msg0(m, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uid(1))); aw_engine_deliver(e, m, build_dsta(m, uid(1)));
    aw_engine_deliver(e, m, build_dfrm_f(m, uid(1), 1, 1, au, sizeof au, 1));
    aw_engine_deliver(e, m, build_dbuf_reply_id(m, uid(1), 0x9200, g_req[0]));
    while (g_jobs) end_job(e);
    for (unsigned i = 0; i < 17; i++) aw_engine_deliver(e, m, build_dfrm_f(m, uid(1), 2 + i, 2 + i, au, sizeof au, 1));
    g_sent = 0; aw_engine_deliver(e, m, forget(m, uid(1)));
    CHECK(g_jobs == 1 && g_sent == 0 && aw_engine_owes(e) == 1, "VSL-12: closing: %u jobs, %u sent, owes %u", g_jobs, g_sent, aw_engine_owes(e));
    end_job(e);
    CHECK(g_sent == 1 && aw_engine_owes(e) == 0 && aw_engine_open_sessions(e) == 0, "VSL-12: closed: its rels (%u)", g_sent);
    aw_engine_destroy(e);
}

int main(void) {
    test_sbuf();
    test_listlike_routing();
    test_session_open_close();
    test_decode_exchange();
    test_parked_frames();
    test_sync_dfrm();
    test_properties();
    test_dpba_format();
    test_dpba_extended();
    test_lend_failure();
    test_p1_decode_ahead();
    test_sync_wait_report();
    test_places();
    test_owes();
    if (g_fail) { printf("FAILED: %d check(s)\n", g_fail); return 1; }
    printf("OK: all aw_session checks passed\n");
    return 0;
}
