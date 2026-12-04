/*
 * vtpv_v4l2.c - the AppleGVA decoder over a V4L2 stateful mem2mem decoder (see vtpv_v4l2.h for the contract).
 * CLEAN-ROOM: V4L2 stateful decoder interface (Documentation/userspace-api/media/v4l/dev-decoder.rst) and ITU-T H.264.
 */
#define _GNU_SOURCE
#include "vtpv_v4l2.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define OUTQ   V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define CAPQ   V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
#define NOUT   2
#define MAXCAP 32
#define MAXDEC 64
#define H264_MAXDIM 4096u   /* the H.264 limit the stream core advertises (vtpv_lavc_query_caps) */

struct vtpv_v4l2 {
    char      dev[128];
    uint32_t  max_w, max_h;
    unsigned  wait_ms;
    uint32_t  next_id;
    vtpv_v4l2_dec *decs[MAXDEC];
};

typedef struct mbuf { uint8_t *p; size_t len; } mbuf;

struct vtpv_v4l2_dec {
    vtpv_v4l2 *v;
    uint32_t   id;
    int        fd;
    uint32_t   w, h;            /* description size                          */
    int        nls;             /* avcC NAL length size                      */
    uint8_t   *hdr;  size_t hdr_len;    /* avcC SPS/PPS as Annex-B           */
    uint8_t   *carry; size_t carry_len, carry_cap; /* non-VCL NALs for the next picture unit */
    int        need_hdr, need_idr, out_on, cap_on, first;
    mbuf       ob[NOUT]; int ob_free[NOUT]; unsigned nout;
    mbuf       cb[MAXCAP]; unsigned ncap;
    uint32_t   vis_w, vis_h, bpl, scan;
    int        held;            /* CAPTURE index of the current picture, -1  */
    uint64_t   seq;
    unsigned   wait_ms;
    vtpv_v4l2_stats st;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do r = ioctl(fd, req, arg); while (r < 0 && errno == EINTR);
    return r;
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* ---- H.264 SPS: V4L2-ADMIT-01 (ITU-T H.264 7.3.2.1.1) ----------------------------------------------------- */

typedef struct rbsp { uint8_t *b; size_t n, pos; int err; } rbsp;

static uint32_t rb_u(rbsp *r, int bits)
{
    uint32_t v = 0;
    while (bits-- > 0) {
        if (r->pos >= r->n * 8) { r->err = 1; return 0; }
        v = v << 1 | ((r->b[r->pos >> 3] >> (7 - (r->pos & 7))) & 1u);
        r->pos++;
    }
    return v;
}

static uint32_t rb_ue(rbsp *r)
{
    int z = 0;
    while (!r->err && rb_u(r, 1) == 0) if (++z > 31) { r->err = 1; return 0; }
    if (r->err) return 0;
    return (uint32_t)((1ull << z) - 1 + rb_u(r, z));
}

static int32_t rb_se(rbsp *r)
{
    uint32_t k = rb_ue(r);
    return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
}

static void scaling_list(rbsp *r, int size)
{
    int last = 8, next = 8, j;
    for (j = 0; j < size && !r->err; j++) {
        if (next != 0) next = (last + rb_se(r) + 256) % 256;
        last = next == 0 ? last : next;
    }
}

int vtpv_v4l2_h264_admit(const uint8_t *sps, size_t len, const char **why)
{
    static const char *dummy;
    uint8_t buf[512];
    size_t i, n = 0;
    int z = 0, chroma = 1, bd_l = 0, bd_c = 0, poc, frame_mbs_only;
    rbsp r;

    if (!why) why = &dummy;
    *why = NULL;
    if (!sps || len < 4 || (sps[0] & 0x1f) != 7) { *why = "not an SPS"; return -1; }
    for (i = 1; i < len && n < sizeof buf; i++) {          /* RBSP: drop emulation-prevention bytes */
        if (z >= 2 && sps[i] == 3) { z = 0; continue; }
        buf[n++] = sps[i];
        z = sps[i] ? 0 : z + 1;
    }
    r = (rbsp){ buf, n, 0, 0 };
    uint32_t profile = rb_u(&r, 8);
    (void)rb_u(&r, 16);                                    /* constraint flags, level_idc */
    (void)rb_ue(&r);                                       /* seq_parameter_set_id */
    switch (profile) {
    case 100: case 110: case 122: case 244: case 44: case 83: case 86: case 118: case 128: case 138: case 139:
    case 134: case 135:
        chroma = (int)rb_ue(&r);
        if (chroma == 3) (void)rb_u(&r, 1);                /* separate_colour_plane_flag */
        bd_l = (int)rb_ue(&r); bd_c = (int)rb_ue(&r);
        (void)rb_u(&r, 1);                                 /* qpprime_y_zero_transform_bypass_flag */
        if (rb_u(&r, 1)) {                                 /* seq_scaling_matrix_present_flag */
            for (i = 0; i < (chroma != 3 ? 8u : 12u) && !r.err; i++)
                if (rb_u(&r, 1)) scaling_list(&r, i < 6 ? 16 : 64);
        }
        break;
    default:
        break;
    }
    (void)rb_ue(&r);                                       /* log2_max_frame_num_minus4 */
    poc = (int)rb_ue(&r);
    if (poc == 0) {
        (void)rb_ue(&r);
    } else if (poc == 1) {
        uint32_t k, cyc;
        (void)rb_u(&r, 1); (void)rb_se(&r); (void)rb_se(&r);
        cyc = rb_ue(&r);
        if (cyc > 255) { *why = "malformed SPS"; return -1; }
        for (k = 0; k < cyc && !r.err; k++) (void)rb_se(&r);
    }
    (void)rb_ue(&r); (void)rb_u(&r, 1);                    /* max_num_ref_frames, gaps */
    (void)rb_ue(&r); (void)rb_ue(&r);                      /* pic width / height in mbs / map units */
    frame_mbs_only = (int)rb_u(&r, 1);
    if (r.err || poc > 2) { *why = "malformed SPS"; return -1; }
    if (chroma != 1)           { *why = "not 4:2:0"; return 0; }
    if (bd_l || bd_c)          { *why = "not 8-bit"; return 0; }
    if (!frame_mbs_only)       { *why = "interlaced (frame_mbs_only_flag 0)"; return 0; }
    if (poc != 2)              { *why = "pic_order_cnt_type != 2 (the stream may reorder pictures)"; return 0; }
    return 1;
}

/* ---- device ------------------------------------------------------------------------------------------------- */

static int fmt_supported(int fd, uint32_t type, uint32_t fourcc, uint32_t *maxw, uint32_t *maxh)
{
    for (uint32_t i = 0;; i++) {
        struct v4l2_fmtdesc d = { .index = i, .type = type };
        if (xioctl(fd, VIDIOC_ENUM_FMT, &d)) return 0;
        if (d.pixelformat != fourcc) continue;
        if (maxw) {
            struct v4l2_frmsizeenum s = { .index = 0, .pixel_format = fourcc };
            *maxw = *maxh = H264_MAXDIM;
            if (xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &s) == 0) {
                if (s.type == V4L2_FRMSIZE_TYPE_DISCRETE) { *maxw = s.discrete.width; *maxh = s.discrete.height; }
                else { *maxw = s.stepwise.max_width; *maxh = s.stepwise.max_height; }
            }
        }
        return 1;
    }
}

int vtpv_v4l2_open(const char *dev, vtpv_v4l2 **out, char *errbuf, size_t errlen)
{
    struct v4l2_capability cap;
    vtpv_v4l2 *v;
    uint32_t mw = 0, mh = 0;
    int fd;

    if (errbuf && errlen) errbuf[0] = 0;
    *out = NULL;
    if (!dev || strlen(dev) >= sizeof v->dev) { snprintf(errbuf, errlen, "bad device path"); return VTPV_ERR_MALFORMED; }
    fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { snprintf(errbuf, errlen, "open %s: %s", dev, strerror(errno)); return VTPV_ERR_UNSUPPORTED; }
    memset(&cap, 0, sizeof cap);
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) ||
        !((cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities) & V4L2_CAP_VIDEO_M2M_MPLANE)) {
        snprintf(errbuf, errlen, "%s: not a multiplanar mem2mem device", dev);
        close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    if (!fmt_supported(fd, OUTQ, V4L2_PIX_FMT_H264, &mw, &mh) || !fmt_supported(fd, CAPQ, V4L2_PIX_FMT_NV12, NULL, NULL)) {
        snprintf(errbuf, errlen, "%s (%s): no H.264 -> NV12 decode", dev, (const char *)cap.card);
        close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    close(fd);
    v = calloc(1, sizeof *v);
    if (!v) return VTPV_ERR_BACKEND;
    snprintf(v->dev, sizeof v->dev, "%s", dev);
    v->max_w = mw < H264_MAXDIM ? mw : H264_MAXDIM;
    v->max_h = mh < H264_MAXDIM ? mh : H264_MAXDIM;
    v->wait_ms = VTPV_V4L2_WAIT_MS;
    v->next_id = 1;
    *out = v;
    return VTPV_OK;
}

void vtpv_v4l2_close(vtpv_v4l2 *v)
{
    if (!v) return;
    for (int i = 0; i < MAXDEC; i++) if (v->decs[i]) vtpv_v4l2_close_decoder(v->decs[i]);
    free(v);
}

const char *vtpv_v4l2_dev(const vtpv_v4l2 *v) { return v ? v->dev : ""; }
void vtpv_v4l2_set_wait_ms(vtpv_v4l2 *v, unsigned ms) { if (v && ms) v->wait_ms = ms; }

int vtpv_v4l2_query_caps(vtpv_v4l2 *v, vtpv_caps *out, size_t out_cap)
{
    vtpv_codec_cap *c;
    if (!v || !out || out_cap < sizeof(*out) + sizeof(vtpv_codec_cap)) return VTPV_ERR_MALFORMED;
    out->magic = VTPV_CAPS_MAGIC;
    out->abi = VTPV_ABI;
    c = (vtpv_codec_cap *)(out + 1);
    memset(c, 0, sizeof *c);
    c->codec = VTPV_CODEC_H264; c->can_decode = 1;
    c->max_width = v->max_w; c->max_height = v->max_h; c->out_pixfmt = VTPV_PIXFMT_NV12;
    out->n_codecs = 1;
    return 1;
}

/* ---- session ------------------------------------------------------------------------------------------------ */

static int append(uint8_t **b, size_t *len, size_t *cap, const uint8_t *src, size_t n)
{
    if (*len + n > *cap) {
        size_t nc = (*len + n) * 2 + 256;
        uint8_t *p = realloc(*b, nc);
        if (!p) return -1;
        *b = p; *cap = nc;
    }
    memcpy(*b + *len, src, n);
    *len += n;
    return 0;
}

static void unmap_capture(vtpv_v4l2_dec *d)
{
    for (unsigned i = 0; i < d->ncap; i++) if (d->cb[i].p) munmap(d->cb[i].p, d->cb[i].len);
    memset(d->cb, 0, sizeof d->cb);
    d->ncap = 0;
    d->held = -1;
}

static void close_fd(vtpv_v4l2_dec *d)
{
    if (d->fd < 0) return;
    int t = CAPQ; (void)xioctl(d->fd, VIDIOC_STREAMOFF, &t);
    t = OUTQ;     (void)xioctl(d->fd, VIDIOC_STREAMOFF, &t);
    unmap_capture(d);
    for (unsigned i = 0; i < d->nout; i++) if (d->ob[i].p) munmap(d->ob[i].p, d->ob[i].len);
    memset(d->ob, 0, sizeof d->ob);
    d->nout = 0;
    close(d->fd);
    d->fd = -1;
    d->out_on = d->cap_on = 0;
}

/* open the fd, set the formats, OUTPUT buffers; capture is set up at the first SOURCE_CHANGE */
static int open_fd(vtpv_v4l2_dec *d)
{
    struct v4l2_format f;
    struct v4l2_requestbuffers rb;
    struct v4l2_event_subscription es;

    d->fd = open(d->v->dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (d->fd < 0) return VTPV_ERR_BACKEND;
    memset(&f, 0, sizeof f);
    f.type = OUTQ;
    f.fmt.pix_mp.width = d->w; f.fmt.pix_mp.height = d->h;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264; f.fmt.pix_mp.num_planes = 1;
    f.fmt.pix_mp.plane_fmt[0].sizeimage = (d->w * d->h * 3 / 2 > (2u << 20)) ? d->w * d->h * 3 / 2 : (2u << 20);
    if (xioctl(d->fd, VIDIOC_S_FMT, &f)) goto fail;
    memset(&f, 0, sizeof f);
    f.type = CAPQ;
    if (xioctl(d->fd, VIDIOC_G_FMT, &f)) goto fail;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    if (xioctl(d->fd, VIDIOC_S_FMT, &f) || f.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_NV12) goto fail;
    memset(&es, 0, sizeof es);
    es.type = V4L2_EVENT_SOURCE_CHANGE;
    if (xioctl(d->fd, VIDIOC_SUBSCRIBE_EVENT, &es)) goto fail;
    es.type = V4L2_EVENT_EOS;
    (void)xioctl(d->fd, VIDIOC_SUBSCRIBE_EVENT, &es);
    memset(&rb, 0, sizeof rb);
    rb.count = NOUT; rb.type = OUTQ; rb.memory = V4L2_MEMORY_MMAP;
    if (xioctl(d->fd, VIDIOC_REQBUFS, &rb) || rb.count < 1) goto fail;
    d->nout = rb.count > NOUT ? NOUT : rb.count;
    for (unsigned i = 0; i < d->nout; i++) {
        struct v4l2_plane pl[1];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
        b.index = i; b.type = OUTQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
        if (xioctl(d->fd, VIDIOC_QUERYBUF, &b)) goto fail;
        d->ob[i].len = pl[0].length;
        d->ob[i].p = mmap(NULL, pl[0].length, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, pl[0].m.mem_offset);
        if (d->ob[i].p == MAP_FAILED) { d->ob[i].p = NULL; goto fail; }
        d->ob_free[i] = 1;
    }
    d->need_hdr = 1;
    d->first = 1;
    return VTPV_OK;
fail:
    close_fd(d);
    return VTPV_ERR_BACKEND;
}

static int setup_capture(vtpv_v4l2_dec *d)
{
    struct v4l2_format f;
    struct v4l2_control c;
    struct v4l2_selection s;
    struct v4l2_requestbuffers rb;
    int t = CAPQ;

    if (d->cap_on) {                                   /* a resolution change: drop the old capture set */
        (void)xioctl(d->fd, VIDIOC_STREAMOFF, &t);
        unmap_capture(d);
        memset(&rb, 0, sizeof rb);
        rb.count = 0; rb.type = CAPQ; rb.memory = V4L2_MEMORY_MMAP;
        (void)xioctl(d->fd, VIDIOC_REQBUFS, &rb);
        d->cap_on = 0;
    }
    memset(&f, 0, sizeof f);
    f.type = CAPQ;
    if (xioctl(d->fd, VIDIOC_G_FMT, &f) || f.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_NV12 ||
        f.fmt.pix_mp.num_planes != 1)
        return VTPV_ERR_BACKEND;
    d->bpl = f.fmt.pix_mp.plane_fmt[0].bytesperline;
    d->scan = f.fmt.pix_mp.height;                     /* CbCr at bpl * scanlines (B0 LAYOUT: align32(h)) */
    memset(&s, 0, sizeof s);
    s.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; s.target = V4L2_SEL_TGT_COMPOSE;
    if (xioctl(d->fd, VIDIOC_G_SELECTION, &s) == 0 && s.r.width && s.r.height && !s.r.left && !s.r.top) {
        d->vis_w = s.r.width; d->vis_h = s.r.height;
    } else {
        d->vis_w = f.fmt.pix_mp.width; d->vis_h = f.fmt.pix_mp.height;
    }
    if (!d->bpl || d->bpl < d->vis_w || d->scan < d->vis_h) return VTPV_ERR_BACKEND;
    memset(&c, 0, sizeof c);
    c.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
    if (xioctl(d->fd, VIDIOC_G_CTRL, &c) || c.value < 1) c.value = 4;
    memset(&rb, 0, sizeof rb);
    rb.count = (unsigned)c.value + 2 > MAXCAP ? MAXCAP : (unsigned)c.value + 2;
    rb.type = CAPQ; rb.memory = V4L2_MEMORY_MMAP;
    if (xioctl(d->fd, VIDIOC_REQBUFS, &rb) || rb.count < 1) return VTPV_ERR_BACKEND;
    d->ncap = rb.count > MAXCAP ? MAXCAP : rb.count;
    for (unsigned i = 0; i < d->ncap; i++) {
        struct v4l2_plane pl[1];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
        b.index = i; b.type = CAPQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
        if (xioctl(d->fd, VIDIOC_QUERYBUF, &b)) return VTPV_ERR_BACKEND;
        if ((size_t)d->bpl * d->scan + (size_t)d->bpl * ((d->vis_h + 1) / 2) > pl[0].length) return VTPV_ERR_BACKEND;
        d->cb[i].len = pl[0].length;
        d->cb[i].p = mmap(NULL, pl[0].length, PROT_READ, MAP_SHARED, d->fd, pl[0].m.mem_offset);
        if (d->cb[i].p == MAP_FAILED) { d->cb[i].p = NULL; return VTPV_ERR_BACKEND; }
        if (xioctl(d->fd, VIDIOC_QBUF, &b)) return VTPV_ERR_BACKEND;
    }
    if (xioctl(d->fd, VIDIOC_STREAMON, &t)) return VTPV_ERR_BACKEND;
    d->cap_on = 1;
    return VTPV_OK;
}

static int requeue_capture(vtpv_v4l2_dec *d, unsigned i)
{
    struct v4l2_plane pl[1];
    struct v4l2_buffer b;
    memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
    b.index = i; b.type = CAPQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
    return xioctl(d->fd, VIDIOC_QBUF, &b) ? VTPV_ERR_BACKEND : VTPV_OK;
}

static int fatal_reset(vtpv_v4l2_dec *d)
{
    close_fd(d);
    d->st.reopens++;
    d->need_idr = 1;
    d->carry_len = 0;
    return open_fd(d);
}

int vtpv_v4l2_open_decoder(vtpv_v4l2 *v, uint32_t codec, uint32_t width, uint32_t height,
                           const uint8_t *extradata, size_t extradata_len, vtpv_v4l2_dec **out)
{
    vtpv_v4l2_dec *d;
    size_t q, cap = 0;
    int slot = -1, i, n, nsps = 0;

    *out = NULL;
    if (!v) return VTPV_ERR_MALFORMED;
    if (codec != VTPV_CODEC_H264) return VTPV_ERR_UNSUPPORTED;
    if (!width || !height || width > v->max_w || height > v->max_h) return VTPV_ERR_UNSUPPORTED;
    if (!extradata || extradata_len < 7 || extradata[0] != 1) return VTPV_ERR_MALFORMED;
    for (i = 0; i < MAXDEC; i++) if (!v->decs[i]) { slot = i; break; }
    if (slot < 0) return VTPV_ERR_NO_SLOTS;
    d = calloc(1, sizeof *d);
    if (!d) return VTPV_ERR_BACKEND;
    d->v = v; d->fd = -1; d->w = width; d->h = height; d->held = -1; d->wait_ms = v->wait_ms;
    d->nls = (extradata[4] & 3) + 1;
    /* avcC: every SPS and PPS to Annex-B; V4L2-ADMIT-01 on every SPS */
    q = 5;
    for (int pass = 0; pass < 2; pass++) {
        if (q >= extradata_len) goto malformed;
        n = pass ? extradata[q] : (extradata[q] & 0x1f);
        q++;
        for (i = 0; i < n; i++) {
            size_t l;
            if (q + 2 > extradata_len) goto malformed;
            l = (size_t)extradata[q] << 8 | extradata[q + 1];
            q += 2;
            if (!l || q + l > extradata_len) goto malformed;
            if (!pass) {
                const char *why = NULL;
                int a = vtpv_v4l2_h264_admit(extradata + q, l, &why);
                if (a < 0) goto malformed;
                if (a == 0) { free(d->hdr); free(d); return VTPV_ERR_UNSUPPORTED; }
                nsps++;
            }
            if (append(&d->hdr, &d->hdr_len, &cap, (const uint8_t *)"\0\0\0\1", 4) ||
                append(&d->hdr, &d->hdr_len, &cap, extradata + q, l))
                goto oom;
            q += l;
        }
    }
    if (!nsps) goto malformed;
    if (open_fd(d) != VTPV_OK) { free(d->hdr); free(d); return VTPV_ERR_BACKEND; }
    d->id = v->next_id++;
    if (!v->next_id) v->next_id = 1;
    v->decs[slot] = d;
    *out = d;
    return VTPV_OK;
malformed:
    free(d->hdr); free(d);
    return VTPV_ERR_MALFORMED;
oom:
    free(d->hdr); free(d);
    return VTPV_ERR_BACKEND;
}

void vtpv_v4l2_close_decoder(vtpv_v4l2_dec *d)
{
    if (!d) return;
    for (int i = 0; i < MAXDEC; i++) if (d->v->decs[i] == d) d->v->decs[i] = NULL;
    close_fd(d);
    free(d->hdr);
    free(d->carry);
    free(d);
}

uint32_t vtpv_v4l2_output_format(const vtpv_v4l2_dec *d) { (void)d; return VTPV_CV_420V; } /* = vtpv_lavc for H.264 */

void vtpv_v4l2_get_stats(const vtpv_v4l2_dec *d, vtpv_v4l2_stats *out)
{
    if (d && out) *out = d->st;
}

static void fill_frame(const vtpv_v4l2_dec *d, vtpv_v4l2_frame *out)
{
    const uint8_t *b = d->cb[d->held].p;
    out->width = d->vis_w; out->height = d->vis_h; out->pixfmt = VTPV_PIXFMT_NV12;
    out->plane[0] = b;     out->stride[0] = d->bpl;
    out->plane[1] = b + (size_t)d->bpl * d->scan; out->stride[1] = d->bpl;
}

/* Service events and buffers until this unit's picture (timestamp == d->seq) is dequeued, or the bound. */
static int wait_picture(vtpv_v4l2_dec *d, double deadline)
{
    for (;;) {
        struct pollfd p = { .fd = d->fd, .events = POLLIN | POLLOUT | POLLPRI };
        double left = deadline - now_ms();
        if (left <= 0) { d->st.timeouts++; return VTPV_ERR_BACKEND; }
        if (poll(&p, 1, left > 50 ? 50 : (int)left + 1) < 0 && errno != EINTR) return VTPV_ERR_BACKEND;
        if ((p.revents & POLLERR) && d->cap_on) return -100;           /* fatal: reset */
        if (p.revents & POLLPRI) {
            struct v4l2_event e;
            while (xioctl(d->fd, VIDIOC_DQEVENT, &e) == 0)
                if (e.type == V4L2_EVENT_SOURCE_CHANGE && setup_capture(d) != VTPV_OK) return -100;
        }
        for (;;) {                                                     /* reclaim OUTPUT buffers */
            struct v4l2_plane pl[1];
            struct v4l2_buffer b;
            memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
            b.type = OUTQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
            if (xioctl(d->fd, VIDIOC_DQBUF, &b)) break;
            if (b.index < d->nout) d->ob_free[b.index] = 1;
        }
        if (!d->cap_on) continue;
        for (;;) {
            struct v4l2_plane pl[1];
            struct v4l2_buffer b;
            uint64_t ts;
            memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
            b.type = CAPQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
            if (xioctl(d->fd, VIDIOC_DQBUF, &b)) {
                if (errno == EAGAIN) break;
                return -100;
            }
            if (b.index >= d->ncap) return -100;
            ts = (uint64_t)b.timestamp.tv_sec * 1000000u + (uint64_t)b.timestamp.tv_usec;
            if (!pl[0].bytesused) { if (requeue_capture(d, b.index)) return -100; continue; }
            if (ts != d->seq) {                                        /* another unit's picture: not ours */
                d->st.foreign++;
                if (requeue_capture(d, b.index)) return -100;
                continue;
            }
            if (b.flags & V4L2_BUF_FLAG_ERROR) {
                if (requeue_capture(d, b.index)) return -100;
                return VTPV_ERR_BACKEND;
            }
            d->held = (int)b.index;
            return VTPV_OK;
        }
    }
}

int vtpv_v4l2_decode(vtpv_v4l2_dec *d, const uint8_t *sample, size_t sample_len, vtpv_v4l2_frame *out)
{
    size_t s = 0, len = 0;
    int has_vcl = 0, idr = 0, bi = -1, rc;
    uint8_t *dst;
    unsigned i;

    if (!d || !out) return VTPV_ERR_MALFORMED;
    memset(out, 0, sizeof *out);
    d->st.units++;
    if (d->held >= 0) {                                    /* the previous picture has landed */
        int h = d->held;
        d->held = -1;
        if (d->fd >= 0 && requeue_capture(d, (unsigned)h) != VTPV_OK && fatal_reset(d) != VTPV_OK) {
            d->st.errors++;
            return VTPV_ERR_BACKEND;
        }
    }
    if (d->fd < 0 && fatal_reset(d) != VTPV_OK) { d->st.errors++; return VTPV_ERR_BACKEND; }
    /* walk the NAL units: admission of in-band SPS, VCL presence */
    while (s + (size_t)d->nls <= sample_len) {
        size_t nl = 0;
        for (int k = 0; k < d->nls; k++) nl = nl << 8 | sample[s + k];
        s += (size_t)d->nls;
        if (!nl || nl > sample_len - s) { d->st.errors++; return VTPV_ERR_MALFORMED; }
        int t = sample[s] & 0x1f;
        if (t == 7) {
            const char *why = NULL;
            if (vtpv_v4l2_h264_admit(sample + s, nl, &why) != 1) { d->st.errors++; return VTPV_ERR_UNSUPPORTED; }
        }
        if (t >= 1 && t <= 5) has_vcl = 1;
        if (t == 5) idr = 1;
        len += 4 + nl;
        s += nl;
    }
    if (s != sample_len) { d->st.errors++; return VTPV_ERR_MALFORMED; }
    if (!has_vcl) {                                        /* parameter sets / SEI: kept for the next picture unit */
        s = 0;
        while (s < sample_len) {
            size_t nl = 0;
            for (int k = 0; k < d->nls; k++) nl = nl << 8 | sample[s + k];
            s += (size_t)d->nls;
            if (append(&d->carry, &d->carry_len, &d->carry_cap, (const uint8_t *)"\0\0\0\1", 4) ||
                append(&d->carry, &d->carry_len, &d->carry_cap, sample + s, nl)) { d->st.errors++; return VTPV_ERR_BACKEND; }
            s += nl;
        }
        d->st.dropped++;
        return VTPV_DROPPED;
    }
    if (d->need_idr && !idr) { d->st.errors++; return VTPV_ERR_BACKEND; } /* after a reset: wait for an IDR */
    /* a free OUTPUT buffer (one unit in flight: the previous one is back within its own wait) */
    double deadline = now_ms() + (d->first ? 2.0 : 1.0) * d->wait_ms;
    for (;;) {
        for (i = 0; i < d->nout; i++) if (d->ob_free[i]) { bi = (int)i; break; }
        if (bi >= 0) break;
        struct v4l2_plane pl[1];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
        b.type = OUTQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
        if (xioctl(d->fd, VIDIOC_DQBUF, &b) == 0) { if (b.index < d->nout) d->ob_free[b.index] = 1; continue; }
        if (now_ms() > deadline) { d->st.timeouts++; d->st.errors++; return VTPV_ERR_BACKEND; }
        struct pollfd p = { .fd = d->fd, .events = POLLOUT };
        (void)poll(&p, 1, 5);
    }
    if ((d->need_hdr ? d->hdr_len : 0) + d->carry_len + len > d->ob[bi].len) { d->st.errors++; return VTPV_ERR_TOO_LARGE; }
    dst = d->ob[bi].p;
    len = 0;
    if (d->need_hdr) { memcpy(dst, d->hdr, d->hdr_len); len = d->hdr_len; }
    if (d->carry_len) { memcpy(dst + len, d->carry, d->carry_len); len += d->carry_len; }
    for (s = 0; s < sample_len; ) {
        size_t nl = 0;
        for (int k = 0; k < d->nls; k++) nl = nl << 8 | sample[s + k];
        s += (size_t)d->nls;
        memcpy(dst + len, "\0\0\0\1", 4);
        memcpy(dst + len + 4, sample + s, nl);
        len += 4 + nl;
        s += nl;
    }
    {
        struct v4l2_plane pl[1];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
        d->seq++;
        pl[0].bytesused = (uint32_t)len;
        b.index = (unsigned)bi; b.type = OUTQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
        b.timestamp.tv_sec = (time_t)(d->seq / 1000000u);
        b.timestamp.tv_usec = (suseconds_t)(d->seq % 1000000u);
        if (xioctl(d->fd, VIDIOC_QBUF, &b)) rc = -100;
        else {
            d->ob_free[bi] = 0;
            rc = VTPV_OK;
            if (!d->out_on) {
                int t = OUTQ;
                if (xioctl(d->fd, VIDIOC_STREAMON, &t)) rc = -100;
                else d->out_on = 1;
            }
        }
    }
    if (rc == VTPV_OK) {
        d->need_hdr = 0;
        d->carry_len = 0;
        rc = wait_picture(d, deadline);
    }
    d->first = 0;
    if (rc == -100) {                                       /* fatal: a fresh instance, recovery at the next IDR */
        (void)fatal_reset(d);
        d->st.errors++;
        return VTPV_ERR_BACKEND;
    }
    if (rc != VTPV_OK) { d->st.errors++; return rc; }
    d->need_idr = 0;
    d->st.pictures++;
    fill_frame(d, out);
    return VTPV_OK;
}

int vtpv_v4l2_get_frame(vtpv_v4l2 *v, uint32_t surface_id, vtpv_v4l2_frame *out)
{
    if (!v || !surface_id || !out) return VTPV_ERR_MALFORMED;
    for (int i = 0; i < MAXDEC; i++) {
        vtpv_v4l2_dec *d = v->decs[i];
        if (d && d->id == surface_id && d->held >= 0) { fill_frame(d, out); return VTPV_OK; }
    }
    return VTPV_ERR_NO_SESSION;
}

/* ---- vtable adapter ----------------------------------------------------------------------------------------- */

static int be_query_caps(void *ctx, vtpv_caps *out, size_t cap) { return vtpv_v4l2_query_caps(ctx, out, cap); }

static int be_open_decoder(void *ctx, uint32_t codec, uint32_t w, uint32_t h,
                           const uint8_t *extradata, size_t extradata_len, void **dec)
{
    vtpv_v4l2_dec *d = NULL;
    int rc = vtpv_v4l2_open_decoder(ctx, codec, w, h, extradata, extradata_len, &d);
    *dec = d;
    return rc;
}

static int be_decode(void *dec, const uint8_t *sample, size_t sample_len, vtpv_decoded_frame *out)
{
    vtpv_v4l2_dec *d = dec;
    vtpv_v4l2_frame f;
    int rc = vtpv_v4l2_decode(d, sample, sample_len, &f);
    memset(out, 0, sizeof(*out));
    if (rc != VTPV_OK) return rc;                            /* VTPV_DROPPED or an error */
    out->surface_id = d->id;
    out->width = f.width;
    out->height = f.height;
    out->pixfmt = f.pixfmt;
    return VTPV_OK;
}

static void be_close_decoder(void *dec) { vtpv_v4l2_close_decoder(dec); }
static uint32_t be_output_format(void *dec) { return vtpv_v4l2_output_format(dec); }

static const vtpv_decoder_backend g_v4l2_backend = {
    be_query_caps, be_open_decoder, be_decode, be_close_decoder, be_output_format, NULL
};

const vtpv_decoder_backend *vtpv_v4l2_backend(void) { return &g_v4l2_backend; }
