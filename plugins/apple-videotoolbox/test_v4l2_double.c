/*
 * test_v4l2_double.c - the V4L2 stateful decoder boundary double (scope and limits: test_v4l2_double.h).
 * Written from Documentation/userspace-api/media/v4l/dev-decoder.rst (initialization, decoding, drain, dynamic
 * resolution change) and the videodev2.h UAPI; CLEAN-ROOM. Test-only.
 */
#define _GNU_SOURCE
#include "test_v4l2_double.h"
#include "vtpv_v4l2.h"

#include <errno.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DMAXFD 16
#define DOUT   4
#define DCAP   32
#define OUTLEN V4D_OUTLEN
#define FDBASE 900
#define CAPOFF 0x1000000u

typedef struct fifo { int v[64]; int h, n; } fifo;
static void fpush(fifo *f, int x) { f->v[(f->h + f->n) % 64] = x; f->n++; }
static int  fpop(fifo *f) { int x = f->v[f->h]; f->h = (f->h + 1) % 64; f->n--; return x; }
static int  fpeek(const fifo *f) { return f->v[f->h]; }
static void fclear(fifo *f) { f->h = f->n = 0; }

typedef struct dbuf {
    uint8_t *mem; size_t len; uint32_t used, off, flags; uint64_t ts; int geom_done, outerr;
    int lastkind;                                     /* CAPTURE LAST: 1 the drain's, 2 the resolution change's, 3 both */
    int no_pic;                                       /* OUTPUT: this unit's picture was already produced             */
    int drc_begun;                                    /* OUTPUT: this unit's resolution change was already reached    */
} dbuf;
typedef struct pic { int have; uint32_t hash; uint64_t ts; } pic;
typedef struct geom { uint32_t cw, ch, vw, vh; } geom;

typedef struct dfd {
    int      used;
    uint32_t out_w, out_h;
    int      out_on, cap_on, geom_known, reconf, src_last_out, last_dequeued, epipe, stopped, stop_req, fatal;
    int      first_out_done;
    int      out_set;                                 /* H.264 selected on OUTPUT (S_FMT)                        */
    int      drain_on, drain_last;                    /* the CLIENT's view: a drain not yet complete (LAST and
                                                         every pre-STOP OUTPUT buffer dequeued); its LAST dequeued */
    int      sd, sdl, sdrc, sdrcl;                    /* iris sub-states DRAIN, DRAIN_LAST, DRC, DRC_LAST          */
    int      drv_lbd;                                 /* iris inst->last_buffer_dequeued                          */
    int      cown[DCAP];                              /* CAPTURE buffer owned by the driver (queued or done)      */
    int      ev_held;                                 /* cfg.ev_at_last: a SOURCE_CHANGE waiting for its LAST    */
    int      queued[DOUT], prestop[DOUT], lag[DOUT];  /* OUTPUT: not yet dequeued; queued before the STOP; delay */
    fifo     ol;                                      /* consumed OUTPUT buffers still lagging                    */
    int      ctl_en, ctl_delay, order_on, seq_poc;   /* display-delay controls; decode order latched at STREAMON */
    int      ctl_mode;                               /* cfg.dec_order / dec_order_late of this fd                */
    geom     g;
    uint32_t fmt_w, scan, bpl, sizeimage;
    pic      pend;
    dbuf     ob[DOUT], cb[DCAP];
    int      nout, ncap;
    fifo     oq, odone, cq, cdone, ev;
    fifo     cpre;                                    /* CAPTURE queued before STREAMON (vb2 queued_list)        */
} dfd;

static v4d_cfg   C;
static v4d_stats ST;
static dfd       F[DMAXFD];
static int       g_fatal_fired, g_outerr_fired;

static dfd *find(int fd)
{
    if (fd < FDBASE || fd >= FDBASE + DMAXFD || !F[fd - FDBASE].used) return NULL;
    return &F[fd - FDBASE];
}

/* ---- the picture ---- */
uint8_t v4d_luma(uint32_t h, uint32_t x, uint32_t y) { return (uint8_t)((h ^ (h >> 11)) + x * 7u + y * 13u + ((x ^ y) >> 3)); }
uint8_t v4d_chroma(uint32_t h, uint32_t cx, uint32_t cy, int cr) { return (uint8_t)((h >> (cr ? 16 : 24)) + cx * 3u + cy * 5u + (cr ? 77u : 0u)); }

size_t v4d_expected(uint32_t h, uint32_t w, uint32_t hp, uint8_t *out)
{
    size_t n = 0, cw = (w + 1) / 2, ch = (hp + 1) / 2;
    for (uint32_t y = 0; y < hp; y++) for (uint32_t x = 0; x < w; x++, n++) if (out) out[n] = v4d_luma(h, x, y);
    for (uint32_t y = 0; y < ch; y++) for (uint32_t x = 0; x < cw; x++, n += 2)
        if (out) { out[n] = v4d_chroma(h, x, y, 0); out[n + 1] = v4d_chroma(h, x, y, 1); }
    return n;
}

static uint32_t fnv(uint32_t h, const uint8_t *p, size_t n) { while (n--) { h ^= *p++; h *= 16777619u; } return h; }

uint32_t v4d_hash_lp(const uint8_t *s, size_t n, int nls)
{
    uint32_t h = 2166136261u;
    for (size_t o = 0; o + (size_t)nls <= n; ) {
        size_t l = 0;
        for (int k = 0; k < nls; k++) l = l << 8 | s[o + k];
        o += (size_t)nls;
        if (l > n - o) break;
        int t = s[o] & 0x1f;
        if (t >= 1 && t <= 5) h = fnv(h, s + o, l);
        o += l;
    }
    return h;
}

/* ---- a minimal SPS reader: coded and cropped size (profiles without the high-profile fields) ---- */
typedef struct br { uint8_t b[256]; size_t n, pos; int err; } br;
static uint32_t bu(br *r, int k) { uint32_t v = 0; while (k--) { if (r->pos >= r->n * 8) { r->err = 1; return 0; } v = v << 1 | ((r->b[r->pos >> 3] >> (7 - (r->pos & 7))) & 1u); r->pos++; } return v; }
static uint32_t bue(br *r) { int z = 0; while (!r->err && !bu(r, 1)) if (++z > 31) { r->err = 1; return 0; } return r->err ? 0 : (uint32_t)((1ull << z) - 1 + bu(r, z)); }
static int sps_geom(const uint8_t *nal, size_t len, geom *g, int *poc_type)
{
    br r; int z = 0;
    memset(&r, 0, sizeof r);
    for (size_t i = 1; i < len && r.n < sizeof r.b; i++) {
        if (z >= 2 && nal[i] == 3) { z = 0; continue; }
        r.b[r.n++] = nal[i]; z = nal[i] ? 0 : z + 1;
    }
    uint32_t prof = bu(&r, 8);
    (void)bu(&r, 16); (void)bue(&r);
    if (prof == 100 || prof == 110 || prof == 122 || prof == 244) return -1;
    (void)bue(&r);
    uint32_t poc = bue(&r);
    if (poc == 0) (void)bue(&r);
    else if (poc == 1) return -1;
    *poc_type = (int)poc;
    (void)bue(&r); (void)bu(&r, 1);
    uint32_t wm = bue(&r) + 1, hm = bue(&r) + 1;
    if (!bu(&r, 1)) return -1;
    (void)bu(&r, 1);
    uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
    if (bu(&r, 1)) { cl = bue(&r); cr = bue(&r); ct = bue(&r); cb = bue(&r); }
    if (r.err) return -1;
    g->cw = wm * 16; g->ch = hm * 16;
    g->vw = g->cw - 2 * (cl + cr); g->vh = g->ch - 2 * (ct + cb);
    return 0;
}

typedef struct unitinfo { int has_sps, has_vcl, poc; geom g; uint32_t hash; } unitinfo;
static void parse_unit(const dbuf *o, unitinfo *u)
{
    const uint8_t *p = o->mem;
    size_t n = o->used, i = 0;
    memset(u, 0, sizeof *u);
    u->hash = 2166136261u;
    while (i + 3 <= n) {
        if (!(p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1)) { i++; continue; }
        size_t s = i + 3, e = s;
        while (e + 3 <= n && !(p[e] == 0 && p[e + 1] == 0 && (p[e + 2] == 1 || (p[e + 2] == 0 && e + 3 < n && p[e + 3] == 1)))) e++;
        if (e + 3 > n) e = n;
        if (s < e) {
            int t = p[s] & 0x1f;
            if (t == 7 && sps_geom(p + s, e - s, &u->g, &u->poc) == 0) u->has_sps = 1;
            if (t >= 1 && t <= 5) { u->has_vcl = 1; u->hash = fnv(u->hash, p + s, e - s); }
        }
        i = e;
    }
}

/* ---- the decoder ---- */
static void set_geom(dfd *f, geom g)
{
    f->g = g;
    f->fmt_w = C.org_x + g.cw;
    f->scan = (C.org_y + g.ch + 31) & ~31u;
    f->bpl = (f->fmt_w + 127) & ~127u;
    f->sizeimage = C.data_offset + f->bpl * f->scan * 3 / 2;
}

static int emit(dfd *f, const pic *p)
{
    if (!f->cq.n) return 0;
    dbuf *b = &f->cb[fpop(&f->cq)];
    int i = (int)(b - f->cb);
    uint8_t *o = b->mem + C.data_offset;
    memset(b->mem, 0xEE, b->len);
    for (uint32_t y = 0; y < f->g.vh; y++)
        for (uint32_t x = 0; x < f->g.vw; x++) o[(size_t)(C.org_y + y) * f->bpl + C.org_x + x] = v4d_luma(p->hash, x, y);
    for (uint32_t y = 0; y < (f->g.vh + 1) / 2; y++)
        for (uint32_t x = 0; x < (f->g.vw + 1) / 2; x++) {
            size_t q = (size_t)f->bpl * f->scan + (size_t)(C.org_y / 2 + y) * f->bpl + C.org_x + 2 * x;
            o[q] = v4d_chroma(p->hash, x, y, 0); o[q + 1] = v4d_chroma(p->hash, x, y, 1);
        }
    b->off = C.data_offset;
    b->used = C.data_offset + f->bpl * f->scan * 3 / 2;
    if (p->ts == C.short_seq)
        b->used = C.data_offset + f->bpl * f->scan + f->bpl * ((C.org_y + f->g.vh + 1) / 2) - 1;
    b->ts = p->ts; b->flags = 0; b->lastkind = 0;
    if (C.err_seq && p->ts == C.err_seq) {               /* a picture that failed: ERROR, payload 0 (iris_buffer.c:899-904) */
        b->flags = V4L2_BUF_FLAG_ERROR; b->used = 0; b->off = 0;
        if (!C.err_keep_ts) b->ts = 0;
    }
    fpush(&f->cdone, i);
    ST.pictures++;
    return 1;
}

/* the LAST buffer of a drain (kind 1), of a resolution change (kind 2) or both (3), empty or carrying picture p */
static int emit_last(dfd *f, int kind, const pic *p)
{
    dbuf *b;
    if (!f->cq.n) return 0;
    if (p) {
        emit(f, p);
        b = &f->cb[f->cdone.v[(f->cdone.h + f->cdone.n - 1) % 64]];
    } else {
        int i = fpop(&f->cq);
        b = &f->cb[i];
        b->used = 0; b->off = 0; b->ts = 0; b->flags = 0;
        fpush(&f->cdone, i);
    }
    b->flags |= V4L2_BUF_FLAG_LAST;
    b->lastkind = kind;
    if (kind & 1) f->sdl = 1;                            /* firmware LAST: DRAIN_LAST (iris_hfi_gen2_response.c:357-361) */
    if (kind & 2) f->sdrcl = 1;                          /* PSC_LAST: DRC_LAST (iris_hfi_gen2_response.c:363-367)       */
    /* empty without the firmware's drain LAST while both queues stream: ERROR (iris_hfi_gen2_response.c:392-395); an
     * ERROR buffer goes out with timestamp 0 and does not mark the LAST returned (iris_buffer.c:899-904, 915-922) */
    if (!b->used && !(kind & 1) && f->out_on && f->cap_on) { b->flags |= V4L2_BUF_FLAG_ERROR; b->ts = 0; }
    else if (!(b->flags & V4L2_BUF_FLAG_ERROR)) f->drv_lbd = 1;
    ST.lasts_emitted++;
    return 1;
}

static void process(dfd *f)
{
    for (;;) {
        if (f->fatal || f->stopped) return;
        if (!f->oq.n) {
            if (f->stop_req && f->cap_on) {
                if (f->cq.n < 1 + (f->pend.have && C.last_payload != 1)) return;
                if (f->pend.have && C.last_payload != 1) { emit(f, &f->pend); f->pend.have = 0; }
                emit_last(f, 1, f->pend.have ? &f->pend : NULL);
                f->pend.have = 0;
                f->stop_req = 0; f->stopped = 1;
                fpush(&f->ev, V4L2_EVENT_EOS);
            }
            return;
        }
        if (!f->out_on || f->reconf || (f->geom_known && !f->cap_on)) return;
        int h = fpeek(&f->oq);
        dbuf *o = &f->ob[h];
        /* a unit whose resolution change was already reached continues; any other waits for a STOP */
        if (C.hold_until_stop && f->geom_known && !f->stop_req && !o->drc_begun) return;
        unitinfo u;
        parse_unit(o, &u);
        if (u.has_sps) f->seq_poc = u.poc;
        if (!o->geom_done && u.has_sps) {
            if (!f->geom_known) {
                set_geom(f, u.g); f->geom_known = 1; o->geom_done = 1;
                fpush(&f->ev, V4L2_EVENT_SOURCE_CHANGE); ST.src_events++;
                return;
            }
            if (memcmp(&u.g, &f->g, sizeof u.g)) {           /* resolution change: the old sequence ends */
                pic own = { 1, u.hash, o->ts }, alien = { 1, u.hash ^ 0x5a5a5a5au, o->ts + 1000 };
                const pic *lp = NULL;
                int kind = 2;
                if (f->cq.n < 1 + (f->pend.have && C.last_payload != 1) + (C.last_payload == 3 && u.has_vcl)) return;
                if (f->drain_on || f->sd) ST.drc_in_drain++;
                /* the SOURCE_CHANGE is queued with DRC before the PSC LAST (iris_hfi_gen2_response.c:666-681) */
                f->sdrc = 1;
                if (C.ev_at_last) f->ev_held = 1;
                else fpush(&f->ev, V4L2_EVENT_SOURCE_CHANGE);
                ST.src_events++;
                if (f->pend.have && C.last_payload == 1) lp = &f->pend;
                else if (f->pend.have) { emit(f, &f->pend); f->pend.have = 0; }
                if (C.last_payload == 2 && u.has_vcl) lp = &own;
                if (C.last_payload == 3 && u.has_vcl) emit(f, &own);
                if (C.last_payload == 4) lp = &alien;
                if (C.combined_last && f->stop_req) kind = 3;
                emit_last(f, kind, lp);
                if (lp == &f->pend) f->pend.have = 0;
                if ((C.last_payload == 2 || C.last_payload == 3) && u.has_vcl) o->no_pic = 1;
                o->drc_begun = 1;
                if (kind == 3) { f->stop_req = 0; ST.drains_combined++; }
                set_geom(f, u.g); o->geom_done = 1;
                f->reconf = 1; f->src_last_out = 1; f->last_dequeued = 0;
                return;
            }
        }
        o->geom_done = 1;
        if (f->geom_known && u.has_vcl && !o->no_pic) {
            if (C.fatal_seq && o->ts == C.fatal_seq && !g_fatal_fired) { g_fatal_fired = 1; f->fatal = 1; return; }
            pic p = { 1, u.hash, o->ts };
            int display_order = f->seq_poc != 2 && !f->order_on;   /* a reordering sequence in display order */
            if (C.defer || display_order) {
                if (f->pend.have && !emit(f, &f->pend)) return;
                f->pend = p;
                if (display_order) ST.display_order_pics++;
            } else if (!emit(f, &p)) {
                return;
            }
        }
        fpop(&f->oq);
        if (C.out_lag) { f->lag[h] = C.out_lag; fpush(&f->ol, h); }
        else fpush(&f->odone, h);
    }
}

/* dev-decoder.rst "Drain": complete once LAST and every OUTPUT buffer queued before the STOP are dequeued */
static void drain_check(dfd *f)
{
    if (!f->drain_on || !f->drain_last) return;
    for (int i = 0; i < DOUT; i++) if (f->prestop[i]) return;
    f->drain_on = 0;
    ST.drains_completed++;
}

/* iris_vb2_buf_queue for CAPTURE (iris_vb2.c:321-336): with a DRC or drain LAST pending and no LAST returned the
 * buffer comes back at once as an empty LAST; else it goes to the firmware */
static void drv_cap_queue(dfd *f, int i)
{
    dbuf *x = &f->cb[i];
    if (!f->drv_lbd && ((f->sdrc && f->sdrcl) || (f->sd && f->sdl))) {
        x->used = 0; x->off = 0; x->ts = 0; x->flags = V4L2_BUF_FLAG_LAST;
        x->lastkind = (f->sdrc && f->sdrcl) ? 0 : 1;      /* only a pending drain makes it that drain's LAST */
        fpush(&f->cdone, i);
        f->drv_lbd = 1;
        ST.immediate_lasts++;
        return;
    }
    fpush(&f->cq, i);
}

static void lag_tick(dfd *f)
{
    for (int k = f->ol.n; k > 0; k--) {
        int h = fpop(&f->ol);
        if (--f->lag[h] <= 0) fpush(&f->odone, h);
        else fpush(&f->ol, h);
    }
}

/* ---- the system-call boundary ---- */
static int d_open(const char *path, int flags)
{
    (void)path; (void)flags;
    for (int i = 0; i < DMAXFD; i++)
        if (!F[i].used) {
            memset(&F[i], 0, sizeof F[i]);
            F[i].used = 1;
            ST.opens++;
            F[i].ctl_mode = !C.dec_order_fds || ST.opens <= C.dec_order_fds ||
                            (C.dec_order_late_fds && ST.opens > C.dec_order_fds + C.dec_order_late_fds)
                            ? C.dec_order : C.dec_order_late;
            F[i].ctl_delay = C.delay_default;
            return FDBASE + i;
        }
    errno = EMFILE;
    return -1;
}

static void free_bufs(dbuf *b, int *n) { for (int i = 0; i < *n; i++) { free(b[i].mem); memset(&b[i], 0, sizeof b[i]); } *n = 0; }

static int d_close(int fd)
{
    dfd *f = find(fd);
    if (!f) { errno = EBADF; return -1; }
    free_bufs(f->ob, &f->nout);
    free_bufs(f->cb, &f->ncap);
    f->used = 0;
    ST.closes++;
    return 0;
}

static void fill_cap_fmt(const dfd *f, struct v4l2_format *x)
{
    x->fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    x->fmt.pix_mp.num_planes = 1;
    if (f->geom_known) {
        x->fmt.pix_mp.width = f->fmt_w; x->fmt.pix_mp.height = f->scan;
        x->fmt.pix_mp.plane_fmt[0].bytesperline = f->bpl;
        x->fmt.pix_mp.plane_fmt[0].sizeimage = f->sizeimage;
    } else {
        x->fmt.pix_mp.width = f->out_w; x->fmt.pix_mp.height = f->out_h;
        x->fmt.pix_mp.plane_fmt[0].bytesperline = (f->out_w + 127) & ~127u;
        x->fmt.pix_mp.plane_fmt[0].sizeimage = x->fmt.pix_mp.plane_fmt[0].bytesperline * ((f->out_h + 31) & ~31u) * 3 / 2;
    }
}

static int fail(int e) { errno = e; return -1; }

static int d_ioctl(int fd, unsigned long req, void *arg)
{
    dfd *f = find(fd);
    if (!f) return fail(EBADF);
    switch (req) {
    case VIDIOC_QUERYCAP: {
        struct v4l2_capability *c = arg;
        memset(c, 0, sizeof *c);
        snprintf((char *)c->card, sizeof c->card, "v4l2 boundary double");
        snprintf((char *)c->driver, sizeof c->driver, "%s", C.driver ? C.driver : "v4l2_double");
        c->device_caps = V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_STREAMING;
        c->capabilities = c->device_caps | V4L2_CAP_DEVICE_CAPS;
        return 0;
    }
    case VIDIOC_ENUM_FMT: {
        struct v4l2_fmtdesc *d = arg;
        if (d->index) return fail(EINVAL);
        if (d->type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) { d->pixelformat = V4L2_PIX_FMT_H264; return 0; }
        if (d->type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) {
            if (C.cap_after_out && !f->out_set) return fail(EINVAL);   /* raw formats of the coded format only */
            d->pixelformat = V4L2_PIX_FMT_NV12;
            return 0;
        }
        return fail(EINVAL);
    }
    case VIDIOC_ENUM_FRAMESIZES: {
        struct v4l2_frmsizeenum *s = arg;
        if (s->pixel_format != V4L2_PIX_FMT_H264 || C.frmsize == 2) return fail(C.frmsize == 2 ? ENOTTY : EINVAL);
        if (C.frmsize == 1) {
            if (s->index > 1) return fail(EINVAL);
            s->type = V4L2_FRMSIZE_TYPE_DISCRETE;
            s->discrete.width = s->index ? 1280 : 1920; s->discrete.height = s->index ? 720 : 1080;
            return 0;
        }
        if (s->index) return fail(EINVAL);
        if (C.frmsize == 4) {
            s->type = V4L2_FRMSIZE_TYPE_STEPWISE;
            s->stepwise.min_width = C.fs_min_w; s->stepwise.min_height = C.fs_min_h;
            s->stepwise.max_width = C.fs_max_w; s->stepwise.max_height = C.fs_max_h;
            s->stepwise.step_width = C.fs_step_w; s->stepwise.step_height = C.fs_step_h;
            return 0;
        }
        s->type = C.frmsize == 3 ? V4L2_FRMSIZE_TYPE_CONTINUOUS : V4L2_FRMSIZE_TYPE_STEPWISE;
        s->stepwise.min_width = C.frmsize == 3 ? 16 : 96; s->stepwise.min_height = C.frmsize == 3 ? 16 : 96;
        s->stepwise.max_width = C.frmsize == 3 ? 1920 : 8192; s->stepwise.max_height = C.frmsize == 3 ? 1088 : 8192;
        s->stepwise.step_width = s->stepwise.step_height = 1;
        return 0;
    }
    case VIDIOC_S_FMT: case VIDIOC_G_FMT: {
        struct v4l2_format *x = arg;
        if (x->type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
            if (req == VIDIOC_S_FMT) {
                if (x->fmt.pix_mp.pixelformat != V4L2_PIX_FMT_H264) return fail(EINVAL);
                f->out_w = x->fmt.pix_mp.width; f->out_h = x->fmt.pix_mp.height;
                f->out_set = 1;
            }
            x->fmt.pix_mp.width = f->out_w; x->fmt.pix_mp.height = f->out_h;
            x->fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264; x->fmt.pix_mp.num_planes = 1;
            x->fmt.pix_mp.plane_fmt[0].sizeimage = OUTLEN;
            return 0;
        }
        if (x->type != V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) return fail(EINVAL);
        fill_cap_fmt(f, x);
        return 0;
    }
    case VIDIOC_SUBSCRIBE_EVENT: return 0;
    case VIDIOC_DQEVENT: {
        struct v4l2_event *e = arg;
        if (!f->ev.n) return fail(ENOENT);
        memset(e, 0, sizeof *e);
        e->type = (uint32_t)fpop(&f->ev);
        if (e->type == V4L2_EVENT_SOURCE_CHANGE) e->u.src_change.changes = V4L2_EVENT_SRC_CH_RESOLUTION;
        return 0;
    }
    case VIDIOC_G_SELECTION: {
        struct v4l2_selection *s = arg;
        if (C.no_selection || !f->geom_known || s->target != V4L2_SEL_TGT_COMPOSE ||
            (s->type != V4L2_BUF_TYPE_VIDEO_CAPTURE && s->type != V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE))
            return fail(EINVAL);
        s->r.left = (int32_t)C.org_x; s->r.top = (int32_t)C.org_y; s->r.width = f->g.vw; s->r.height = f->g.vh;
        return 0;
    }
    case VIDIOC_G_CTRL: {
        struct v4l2_control *c = arg;
        int en = c->id == V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, dl = c->id == V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY;
        if (en || dl) {
            if (!f->ctl_mode || f->ctl_mode == 5) return fail(EINVAL);
            c->value = en ? f->ctl_en : f->ctl_delay;
            ST.ctrl_gets++;
            return 0;
        }
        if (c->id != V4L2_CID_MIN_BUFFERS_FOR_CAPTURE) return fail(EINVAL);
        c->value = 4;
        return 0;
    }
    case VIDIOC_QUERYCTRL: {
        /* the pair as v4l2_ctrl_new_std creates it from the patched iris caps (min 0, max 1, step 1, default 0):
         * ENABLE boolean, DELAY integer; cfg.ctrl_desc perturbs one field (a driver whose controls mean otherwise) */
        struct v4l2_queryctrl *q = arg;
        int en = q->id == V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, dl = q->id == V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY;
        if ((!en && !dl) || !f->ctl_mode) return fail(EINVAL);
        uint32_t id = q->id;
        memset(q, 0, sizeof *q);
        q->id = id;
        q->type = en ? V4L2_CTRL_TYPE_BOOLEAN : V4L2_CTRL_TYPE_INTEGER;
        q->minimum = 0; q->maximum = 1; q->step = 1; q->default_value = en ? 0 : C.delay_default;
        if (C.ctrl_desc == 1 && en) q->type = V4L2_CTRL_TYPE_INTEGER;
        if (C.ctrl_desc == 2 && dl) q->minimum = 1;
        if (C.ctrl_desc == 3 && en) q->flags = V4L2_CTRL_FLAG_READ_ONLY;
        if (C.ctrl_desc == 4 && dl) q->flags = V4L2_CTRL_FLAG_DISABLED;
        if (C.ctrl_desc == 5 && en) q->maximum = 3;
        ST.ctrl_queries++;
        return 0;
    }
    case VIDIOC_S_CTRL: {                                  /* the struct is never written back */
        const struct v4l2_control *c = arg;
        int en = c->id == V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, dl = c->id == V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY;
        if ((!en && !dl) || !f->ctl_mode) return fail(EINVAL);
        if (f->ctl_mode == 2 && dl) return fail(EINVAL);
        if (f->ctl_mode == 4 && en && c->value == 0) return fail(EINVAL);
        if (f->out_on) { ST.ctrl_while_streaming++; return fail(EBUSY); }   /* not dynamic */
        if (c->value < 0 || c->value > 1) return fail(ERANGE);
        if (en) f->ctl_en = c->value;
        else f->ctl_delay = (f->ctl_mode == 3 || f->ctl_mode == 4) ? 1 : c->value;
        ST.ctrl_sets++;
        return 0;
    }
    case VIDIOC_TRY_DECODER_CMD: case VIDIOC_DECODER_CMD: {
        struct v4l2_decoder_cmd *c = arg;
        if (C.no_drain || (c->cmd != V4L2_DEC_CMD_STOP && c->cmd != V4L2_DEC_CMD_START)) return fail(EINVAL);
        if (req == VIDIOC_TRY_DECODER_CMD) return 0;
        if (c->cmd == V4L2_DEC_CMD_STOP) {
            /* iris_allow_cmd: STOP only while OUTPUT streams and no DRAIN sub-state (iris_state.c:270-273) */
            if (!f->out_on || f->sd) { ST.stop_ebusy++; return fail(EBUSY); }
            f->sd = 1; f->sdl = 0;
            f->stop_req = 1; ST.stops++;
            f->drain_on = 1; f->drain_last = 0;
            for (int i = 0; i < DOUT; i++) f->prestop[i] = f->queued[i];
        } else {
            /* iris_allow_cmd (iris_state.c:266-269) + iris_vdec_start_cmd (iris_vdec.c:477-537) */
            if (!(f->out_on || f->cap_on) || !((f->sdrc && f->sdrcl) || (f->sd && f->sdl))) {
                ST.start_ebusy++;
                return fail(EBUSY);
            }
            if (f->sdrc && f->sdrcl) {
                f->sdrc = f->sdrcl = 0;                   /* the resolution change first (not used by the client) */
            } else {
                if (f->drain_on) ST.start_early++;
                f->sd = f->sdl = 0;
                f->drain_on = 0;
                f->stopped = 0; ST.starts++;
            }
            f->epipe = 0;                                 /* vb2_clear_last_buffer_dequeued */
        }
        process(f);
        return 0;
    }
    case VIDIOC_REQBUFS: {
        struct v4l2_requestbuffers *rb = arg;
        if (rb->memory != V4L2_MEMORY_MMAP) return fail(EINVAL);
        if (rb->type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
            for (int i = 0; i < f->nout; i++) free(f->ob[i].mem);
            memset(f->ob, 0, sizeof f->ob);
            f->nout = rb->count > DOUT ? DOUT : (int)rb->count;
            for (int i = 0; i < f->nout; i++) { f->ob[i].mem = calloc(1, OUTLEN); f->ob[i].len = OUTLEN; }
            rb->count = (uint32_t)f->nout;
            fclear(&f->oq); fclear(&f->odone); fclear(&f->ol);
            memset(f->queued, 0, sizeof f->queued); memset(f->prestop, 0, sizeof f->prestop);
            return 0;
        }
        if (rb->type != V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) return fail(EINVAL);
        for (int i = 0; i < f->ncap; i++) free(f->cb[i].mem);
        memset(f->cb, 0, sizeof f->cb);
        memset(f->cown, 0, sizeof f->cown);
        f->ncap = 0;
        fclear(&f->cq); fclear(&f->cdone); fclear(&f->cpre);
        if (!rb->count) return 0;
        if (!f->geom_known) return fail(EINVAL);
        f->ncap = rb->count > DCAP ? DCAP : (int)rb->count;
        for (int i = 0; i < f->ncap; i++) { f->cb[i].len = f->sizeimage + 4096; f->cb[i].mem = calloc(1, f->cb[i].len); }
        rb->count = (uint32_t)f->ncap;
        return 0;
    }
    case VIDIOC_QUERYBUF: case VIDIOC_QBUF: case VIDIOC_DQBUF: {
        struct v4l2_buffer *b = arg;
        int cap = b->type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        if (!cap && b->type != V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) return fail(EINVAL);
        if (req == VIDIOC_DQBUF) {
            if (f->fatal) return fail(EIO);
            if (!cap) {
                if (!f->odone.n) return fail(EAGAIN);
                int h = fpop(&f->odone);
                f->queued[h] = 0; f->prestop[h] = 0;
                drain_check(f);
                if (f->ob[h].outerr) return fail(EIO);   /* only this dequeue fails: the client must route it itself */
                b->index = (uint32_t)h; b->flags = 0;
                b->timestamp.tv_sec = (time_t)(f->ob[h].ts / 1000000u); b->timestamp.tv_usec = (suseconds_t)(f->ob[h].ts % 1000000u);
                return 0;
            }
            /* vb2 (__vb2_wait_for_done_vb): EPIPE once a LAST was dequeued, before looking at the done list */
            if (f->epipe) return fail(EPIPE);
            if (!f->cdone.n) return fail(EAGAIN);
            int i = fpop(&f->cdone);
            dbuf *c = &f->cb[i];
            b->index = (uint32_t)i; b->flags = c->flags;
            b->timestamp.tv_sec = (time_t)(c->ts / 1000000u); b->timestamp.tv_usec = (suseconds_t)(c->ts % 1000000u);
            b->m.planes[0].bytesused = c->used; b->m.planes[0].data_offset = c->used ? c->off : 0;
            b->m.planes[0].length = (uint32_t)c->len;
            f->cown[i] = 0;
            if (c->flags & V4L2_BUF_FLAG_LAST) {
                f->epipe = 1; ST.lasts_dequeued++;          /* vb2: EPIPE after any LAST until START/STREAMOFF */
                if (c->lastkind & 2) {                      /* the old sequence's LAST */
                    f->last_dequeued = 1;
                    if (f->ev_held) { f->ev_held = 0; fpush(&f->ev, V4L2_EVENT_SOURCE_CHANGE); }
                }
                if ((c->lastkind & 1) && f->drain_on) { f->drain_last = 1; drain_check(f); }
            }
            return 0;
        }
        if ((int)b->index >= (cap ? f->ncap : f->nout)) return fail(EINVAL);
        dbuf *x = cap ? &f->cb[b->index] : &f->ob[b->index];
        if (req == VIDIOC_QUERYBUF) {
            b->m.planes[0].length = (uint32_t)x->len;
            b->m.planes[0].m.mem_offset = (cap ? CAPOFF : 0) + b->index * 0x10000u;
            return 0;
        }
        if (cap) {
            int i = (int)b->index;
            if (f->cown[i]) { ST.cap_qbuf_owned++; return fail(EINVAL); }   /* vb2: not a dequeued buffer */
            f->cown[i] = 1;
            if (!f->cap_on) { fpush(&f->cpre, i); return 0; }               /* reaches the driver at STREAMON */
            drv_cap_queue(f, i);
            process(f);
            return 0;
        }
        x->used = b->m.planes[0].bytesused;
        x->ts = (uint64_t)b->timestamp.tv_sec * 1000000u + (uint64_t)b->timestamp.tv_usec;
        f->queued[b->index] = 1;
        ST.out_qbufs++;
        if (C.snap_seq && x->ts == C.snap_seq) {
            ST.snap_len = x->used < sizeof ST.snap ? x->used : sizeof ST.snap;
            memcpy(ST.snap, x->mem, ST.snap_len);
        }
        x->geom_done = 0; x->no_pic = 0; x->drc_begun = 0;
        x->outerr = C.outerr_seq && x->ts == C.outerr_seq && !g_outerr_fired;
        if (x->outerr) g_outerr_fired = 1;
        if (!f->first_out_done) {
            f->first_out_done = 1;
            ST.first_out_len = x->used < sizeof ST.first_out ? x->used : sizeof ST.first_out;
            memcpy(ST.first_out, x->mem, ST.first_out_len);
        }
        fpush(&f->oq, (int)b->index);
        if (f->oq.n > ST.max_out_queued) ST.max_out_queued = f->oq.n;
        process(f);
        return 0;
    }
    case VIDIOC_STREAMON: case VIDIOC_STREAMOFF: {
        int t = *(int *)arg, on = req == VIDIOC_STREAMON;
        int drc_off = !on && t == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE && f->src_last_out && f->last_dequeued;
        if (drc_off) {
            /* the CAPTURE STREAMOFF of a resolution change: iris clears no sub-state (iris_common.c:211-236); what the
             * firmware does with a pending drain is the configured case */
            if (C.drc_aborts_drain && f->sd) {             /* a generic driver: the drain is aborted */
                f->sd = f->sdl = 0; f->drain_on = 0; f->stop_req = 0; memset(f->prestop, 0, sizeof f->prestop);
                ST.drains_aborted++;
            } else if (C.fw_drops_drain && f->stop_req) {
                f->stop_req = 0;                           /* DRAIN stays set; no LAST will come */
                ST.drains_dropped++;
            }
        } else if (!on && f->sd) {                         /* teardown: the instance ends */
            f->sd = f->sdl = 0; f->drain_on = 0; f->stop_req = 0; memset(f->prestop, 0, sizeof f->prestop);
            ST.drains_aborted++;
        }
        if (t == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
            if (on && !f->out_on) {                   /* the output order is fixed when the bitstream starts */
                f->order_on = f->ctl_en == 1 && f->ctl_delay == 0;
                ST.out_streamons++;
                ST.order_streamons += f->order_on;
            }
            f->out_on = on;
            if (on) f->drv_lbd = 0;                        /* iris_common.c:96 */
            if (!on) { fclear(&f->oq); fclear(&f->odone); fclear(&f->ol); memset(f->queued, 0, sizeof f->queued); }
        } else if (t == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) {
            if (!on) {
                if (f->src_last_out && !f->last_dequeued) ST.src_streamoff_before_last++;
                fclear(&f->cq); fclear(&f->cdone); fclear(&f->cpre);
                memset(f->cown, 0, sizeof f->cown);        /* every buffer back to the client */
                f->cap_on = 0; f->epipe = 0;
            } else {
                /* vb2_start_streaming: the buffers queued before STREAMON reach the driver first, then the driver's
                 * start_streaming (iris_process_streamon_output) clears the pending DRC / drain */
                while (f->cpre.n) drv_cap_queue(f, fpop(&f->cpre));
                f->cap_on = 1; f->epipe = 0; f->drv_lbd = 0;   /* iris_common.c:163 */
                if (f->sdrc && f->sdrcl) f->sdrc = f->sdrcl = 0;                   /* iris_common.c:112-121 */
                else if (f->sd && f->sdl) { f->sd = f->sdl = 0; ST.drain_cleared_by_streamon++; }
                if (f->reconf) { f->reconf = 0; f->src_last_out = 0; }
            }
        } else {
            return fail(EINVAL);
        }
        process(f);
        return 0;
    }
    default:
        return fail(ENOTTY);
    }
}

static int d_poll1(int fd, short events, short *rev, int ms)
{
    dfd *f = find(fd);
    short r = 0;
    *rev = 0;
    if (!f) return fail(EBADF);
    process(f);
    lag_tick(f);
    if (f->fatal) r = POLLERR;
    else {
        if (f->ev.n) r |= POLLPRI;
        if (f->cdone.n || f->epipe) r |= POLLIN;
        if (f->odone.n) r |= POLLOUT;
    }
    *rev = (short)(r & (events | POLLERR));
    if (!*rev && ms > 0) { struct timespec t = { 0, 1000000 }; nanosleep(&t, NULL); }
    return *rev ? 1 : 0;
}

static void *d_mmap(size_t len, int prot, int fd, int64_t off)
{
    dfd *f = find(fd);
    (void)prot;
    if (!f) return NULL;
    int cap = off >= CAPOFF;
    int i = (int)(((uint64_t)off & (CAPOFF - 1)) / 0x10000u);
    if (i >= (cap ? f->ncap : f->nout)) return NULL;
    dbuf *x = cap ? &f->cb[i] : &f->ob[i];
    return len <= x->len ? x->mem : NULL;
}

static int d_munmap(void *p, size_t len) { (void)p; (void)len; return 0; }

static const vtpv_v4l2_sys g_double = { d_open, d_close, d_ioctl, d_poll1, d_mmap, d_munmap };

void v4d_reset(const v4d_cfg *cfg)
{
    for (int i = 0; i < DMAXFD; i++) if (F[i].used) d_close(FDBASE + i);
    memset(&ST, 0, sizeof ST);
    memset(&C, 0, sizeof C);
    if (cfg) C = *cfg;
    g_fatal_fired = g_outerr_fired = 0;
}

const vtpv_v4l2_sys *v4d_sys(void) { return &g_double; }
const v4d_stats *v4d_get_stats(void) { return &ST; }
