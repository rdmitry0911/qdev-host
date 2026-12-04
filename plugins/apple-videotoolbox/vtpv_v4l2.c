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
#define NSPS   32
#define NPPS   256

/* internal outcomes of the wait (never returned to the caller) */
#define R_FATAL  (-100)   /* VT-V4L2-FATAL-01: reset the instance */
enum { ORDER_UNKNOWN = -1, ORDER_OFF = 0, ORDER_ON = 1 };   /* V4L2-ADMIT-02 control state, read back */

/* ---- the system-call boundary ---------------------------------------------------------------------------------- */

static int sys_open(const char *p, int fl) { return open(p, fl); }
static int sys_close(int fd) { return close(fd); }
static int sys_ioctl(int fd, unsigned long r, void *a) { return ioctl(fd, r, a); }
static int sys_poll1(int fd, short ev, short *rev, int ms)
{
    struct pollfd p = { .fd = fd, .events = ev };
    int r = poll(&p, 1, ms);
    *rev = r > 0 ? p.revents : 0;
    return r;
}
static void *sys_mmap(size_t len, int prot, int fd, int64_t off)
{
    void *p = mmap(NULL, len, prot, MAP_SHARED, fd, (off_t)off);
    return p == MAP_FAILED ? NULL : p;
}
static int sys_munmap(void *p, size_t len) { return munmap(p, len); }
static const vtpv_v4l2_sys g_libc = { sys_open, sys_close, sys_ioctl, sys_poll1, sys_mmap, sys_munmap };
static const vtpv_v4l2_sys *S = &g_libc;

void vtpv_v4l2_set_sys(const vtpv_v4l2_sys *s) { S = s ? s : &g_libc; }

static int g_live;
int vtpv_v4l2_live(void) { return __atomic_load_n(&g_live, __ATOMIC_SEQ_CST); }

/* ---- state ------------------------------------------------------------------------------------------------------ */

struct vtpv_v4l2 {
    char      dev[128];
    uint32_t  min_w, min_h, max_w, max_h, dev_max_w, dev_max_h;   /* CODED sizes (V4L2-DOMAIN-01) */
    uint32_t  step_w, step_h;
    int       can_drain;
    int       iris;             /* VIDIOC_QUERYCAP driver "iris_driver" (the V4L2-ADMIT-02 domain)          */
    int       dec_order;        /* the probe confirmed decode-order output (V4L2-ADMIT-02); atomic, only 1 -> 0 */
    int       order_unproved;   /* an instance's control state was not proved: dec_order 0 for good; atomic   */
    unsigned  wait_ms, drain_ms;
    uint32_t  next_id;
    vtpv_v4l2_dec *decs[MAXDEC];
};

typedef struct mbuf { uint8_t *p; size_t len; } mbuf;
typedef struct psn  { uint8_t *p; size_t len; } psn;   /* one parameter-set NAL (header byte first) */

struct vtpv_v4l2_dec {
    vtpv_v4l2 *v;
    uint32_t   id;
    int        fd;
    uint32_t   w, h;            /* description size                          */
    int        nls;             /* avcC NAL length size                      */
    psn        sps[NSPS], pps[NPPS];               /* latest admitted per id */
    uint8_t   *carry; size_t carry_len, carry_cap; /* non-VCL NALs for the next picture unit (Annex-B) */
    int        need_hdr, need_idr, out_on, cap_on, first;
    int        resync;          /* VT-V4L2-RESYNC-01: a parameter set was refused; wait for an admitted SPS */
    mbuf       ob[NOUT]; int ob_free[NOUT]; unsigned nout;
    mbuf       cb[MAXCAP]; unsigned ncap;
    uint32_t   bpl, scan, need;                    /* need: bytes from data_offset that the rectangle's rows use */
    uint32_t   vis_x, vis_y, vis_w, vis_h;
    int        held;            /* CAPTURE index of the current picture, -1  */
    uint32_t   held_off;        /* its plane data_offset                     */
    uint64_t   seq;
    unsigned   wait_ms, drain_ms;
    int        can_drain;
    int        dec_order;       /* this instance accepted the decode-order controls before streaming */
    int        reorder;         /* an admitted SPS of this session has pic_order_cnt_type != 2       */
    vtpv_v4l2_stats st;
};

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do r = S->ioctl(fd, req, arg); while (r < 0 && errno == EINTR);
    return r;
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* ---- H.264 bitstream: RBSP, V4L2-ADMIT-01 (ITU-T H.264 7.3.2.1.1), parameter-set ids (7.3.2.1.1, 7.3.2.2) ------- */

typedef struct rbsp { const uint8_t *b; size_t n, pos; int err; } rbsp;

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

/* the RBSP of a NAL after its header byte (emulation-prevention bytes dropped), at most cap bytes */
static size_t to_rbsp(const uint8_t *nal, size_t len, uint8_t *buf, size_t cap)
{
    size_t i, n = 0;
    int z = 0;
    for (i = 1; i < len && n < cap; i++) {
        if (z >= 2 && nal[i] == 3) { z = 0; continue; }
        buf[n++] = nal[i];
        z = nal[i] ? 0 : z + 1;
    }
    return n;
}

/* V4L2-ADMIT-01 except the picture-order condition: 1 in the domain (*poc_type set), 0 refused (*why), <0 malformed */
static int sps_domain(const uint8_t *sps, size_t len, int *poc_type, const char **why)
{
    uint8_t buf[512];
    size_t i;
    int chroma = 1, bd_l = 0, bd_c = 0, poc, frame_mbs_only;
    rbsp r;

    *why = NULL;
    if (!sps || len < 4 || (sps[0] & 0x1f) != 7) { *why = "not an SPS"; return -1; }
    r = (rbsp){ buf, to_rbsp(sps, len, buf, sizeof buf), 0, 0 };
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
    *poc_type = poc;
    return 1;
}

/* V4L2-ADMIT-01: type 2 always; V4L2-ADMIT-02: type 0 with confirmed decode-order output; type 1 is held (no
 * qualified positive fixture) */
static int poc_admitted(int poc, int decode_order) { return poc == 2 || (poc == 0 && decode_order); }

int vtpv_v4l2_h264_admit_order(const uint8_t *sps, size_t len, int decode_order, const char **why)
{
    static const char *dummy;
    int poc = -1, a;
    if (!why) why = &dummy;
    a = sps_domain(sps, len, &poc, why);
    if (a == 1 && !poc_admitted(poc, decode_order)) {
        *why = poc == 1 ? "pic_order_cnt_type 1 (held: not qualified)"
                        : "pic_order_cnt_type != 2 (the stream may reorder pictures)";
        return 0;
    }
    return a;
}

int vtpv_v4l2_h264_admit(const uint8_t *sps, size_t len, const char **why)
{
    return vtpv_v4l2_h264_admit_order(sps, len, 0, why);
}

/* seq_parameter_set_id (type 7) / pic_parameter_set_id (type 8): 0..31 / 0..255, or -1 malformed */
static int ps_id(const uint8_t *nal, size_t len)
{
    uint8_t buf[16];
    rbsp r = { buf, to_rbsp(nal, len, buf, sizeof buf), 0, 0 };
    uint32_t id;
    if ((nal[0] & 0x1f) == 7) {
        (void)rb_u(&r, 24);                                /* profile_idc, constraint flags, level_idc */
        id = rb_ue(&r);
        return r.err || id >= NSPS ? -1 : (int)id;
    }
    id = rb_ue(&r);
    return r.err || id >= NPPS ? -1 : (int)id;
}

static int ps_store(vtpv_v4l2_dec *d, const uint8_t *nal, size_t len)
{
    int id = ps_id(nal, len);
    psn *e = ((nal[0] & 0x1f) == 7 ? d->sps : d->pps) + id;
    uint8_t *p;
    if (id < 0) return VTPV_ERR_MALFORMED;
    if (e->p && e->len == len && !memcmp(e->p, nal, len)) return VTPV_OK;
    if (!(p = malloc(len))) return VTPV_ERR_BACKEND;
    memcpy(p, nal, len);
    free(e->p);
    e->p = p; e->len = len;
    return VTPV_OK;
}

static void ps_free(vtpv_v4l2_dec *d)
{
    for (int i = 0; i < NSPS; i++) free(d->sps[i].p);
    for (int i = 0; i < NPPS; i++) free(d->pps[i].p);
}

/* every held parameter set as Annex-B (SPS by id, then PPS by id) into dst (NULL: size only) */
static size_t ps_header(const vtpv_v4l2_dec *d, uint8_t *dst)
{
    size_t n = 0;
    for (int k = 0; k < NSPS + NPPS; k++) {
        const psn *e = k < NSPS ? &d->sps[k] : &d->pps[k - NSPS];
        if (!e->p) continue;
        if (dst) { memcpy(dst + n, "\0\0\0\1", 4); memcpy(dst + n + 4, e->p, e->len); }
        n += 4 + e->len;
    }
    return n;
}

/* (r5) the size ps_header() will have once this unit's parameter sets are stored, computed WITHOUT storing them
 * (VT-V4L2-CARRY-01: nothing of a unit is committed before its capacity check). The unit is already validated
 * (framing, ids); the last set per id in the unit wins, as in ps_store. */
static size_t ps_header_after(const vtpv_v4l2_dec *d, const uint8_t *u, size_t n)
{
    size_t h = ps_header(d, NULL);
    for (size_t s = 0; s < n; ) {
        size_t nl = 0, q;
        for (int k = 0; k < d->nls; k++) nl = nl << 8 | u[s + k];
        s += (size_t)d->nls;
        int t = u[s] & 0x1f, id = (t == 7 || t == 8) ? ps_id(u + s, nl) : -1, later = 0;
        if (id >= 0) {
            for (q = s + nl; q < n && !later; ) {          /* a later set of the same type and id replaces this one */
                size_t ml = 0;
                for (int k = 0; k < d->nls; k++) ml = ml << 8 | u[q + k];
                q += (size_t)d->nls;
                later = (u[q] & 0x1f) == t && ps_id(u + q, ml) == id;
                q += ml;
            }
            if (!later) {
                const psn *e = (t == 7 ? d->sps : d->pps) + id;
                h += 4 + nl;
                if (e->p) h -= 4 + e->len;
            }
        }
        s += nl;
    }
    return h;
}

/* the smallest OUTPUT buffer: a unit that fits it fits whichever buffer is free */
static size_t out_cap(const vtpv_v4l2_dec *d)
{
    size_t m = 0;
    for (unsigned i = 0; i < d->nout; i++) if (!i || d->ob[i].len < m) m = d->ob[i].len;
    return m;
}

/* ---- device ----------------------------------------------------------------------------------------------------- */

static int fmt_supported(int fd, uint32_t type, uint32_t fourcc)
{
    for (uint32_t i = 0;; i++) {
        struct v4l2_fmtdesc d = { .index = i, .type = type };
        if (xioctl(fd, VIDIOC_ENUM_FMT, &d)) return 0;
        if (d.pixelformat == fourcc) return 1;
    }
}

static int try_dec_cmd(int fd, uint32_t cmd)
{
    struct v4l2_decoder_cmd c;
    memset(&c, 0, sizeof c);
    c.cmd = cmd;
    return xioctl(fd, VIDIOC_TRY_DECODER_CMD, &c) == 0;
}

static uint32_t down16(uint32_t x) { return x & ~15u; }
static uint32_t up16(uint32_t x) { return (x + 15u) & ~15u; }
/* a frame-size step on which every multiple of 16 (an H.264 coded size, frame_mbs_only) from min is a grid point */
static int step_ok(uint32_t step, uint32_t min) { return (step == 1 || step == 2 || step == 4 || step == 8 || step == 16) && !(min % step); }

/* VIDIOC_S_CTRL's value is write-only (vidioc-g-ctrl.rst): success says nothing about the value in effect */
static int set_ctrl(int fd, uint32_t id, int32_t value)
{
    struct v4l2_control c;
    memset(&c, 0, sizeof c);
    c.id = id; c.value = value;
    return xioctl(fd, VIDIOC_S_CTRL, &c) == 0;
}

static int get_ctrl(int fd, uint32_t id, int32_t *value)
{
    struct v4l2_control c;
    memset(&c, 0, sizeof c);
    c.id = id;
    if (xioctl(fd, VIDIOC_G_CTRL, &c)) return 0;
    *value = c.value;
    return 1;
}

/* the pair as the instance holds it (VIDIOC_G_CTRL): ON = ENABLE 1 and DELAY 0, OFF = ENABLE 0 (no display delay
 * override: the decoder's own display order), UNKNOWN = anything else or not readable */
static int order_state(int fd)
{
    int32_t en = -1, dl = -1;
    if (!get_ctrl(fd, V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, &en)) return ORDER_UNKNOWN;
    if (en == 0) return ORDER_OFF;
    if (en == 1 && get_ctrl(fd, V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY, &dl) && dl == 0) return ORDER_ON;
    return ORDER_UNKNOWN;
}

/* V4L2-ADMIT-02: request DISPLAY_DELAY_ENABLE = 1 and DISPLAY_DELAY = 0 on a not yet streaming instance and return
 * the state read back. A pair that did not end at ON is withdrawn (ENABLE 0) and the withdrawal is read back too:
 * ORDER_UNKNOWN when neither ON nor OFF is proved (the caller refuses that instance). */
static int set_decode_order(int fd)
{
    int st;
    (void)set_ctrl(fd, V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, 1);
    (void)set_ctrl(fd, V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY, 0);
    st = order_state(fd);
    if (st != ORDER_UNKNOWN) return st;
    (void)set_ctrl(fd, V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, 0);
    return order_state(fd) == ORDER_OFF ? ORDER_OFF : ORDER_UNKNOWN;
}

/* V4L2-ADMIT-02 capability proof beyond the driver name: the pair is described (VIDIOC_QUERYCTRL) as the patched
 * iris creates it - v4l2_ctrl_new_std from the caps min 0 / max 1 / step 1 / default 0 (patched iris_ctrls.c:404-410,
 * iris_hfi_gen2.c:1109-1134): DISPLAY_DELAY_ENABLE a boolean 0..1, DISPLAY_DELAY an integer whose range holds 0 -
 * readable and writable (no DISABLED / READ_ONLY / WRITE_ONLY flag). Anything else: the controls are not touched. */
static int order_ctrl_ok(int fd, uint32_t id, uint32_t type)
{
    struct v4l2_queryctrl q;
    memset(&q, 0, sizeof q);
    q.id = id;
    if (xioctl(fd, VIDIOC_QUERYCTRL, &q) || q.id != id || q.type != type) return 0;
    if (q.flags & (V4L2_CTRL_FLAG_DISABLED | V4L2_CTRL_FLAG_READ_ONLY | V4L2_CTRL_FLAG_WRITE_ONLY)) return 0;
    if (type == V4L2_CTRL_TYPE_BOOLEAN) return q.minimum == 0 && q.maximum == 1;
    return q.minimum <= 0 && q.maximum >= 0;
}

static int order_ctrls_described(int fd)
{
    return order_ctrl_ok(fd, V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, V4L2_CTRL_TYPE_BOOLEAN) &&
           order_ctrl_ok(fd, V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY, V4L2_CTRL_TYPE_INTEGER);
}

static int order_on(const vtpv_v4l2 *v) { return __atomic_load_n(&v->dec_order, __ATOMIC_ACQUIRE); }

/* an instance whose control state could not be proved (neither ON nor a confirmed withdrawal): the device departs
 * from the qualified source, so it serves no reordering stream for the rest of this handle's life */
static void order_demote(vtpv_v4l2 *v)
{
    __atomic_store_n(&v->order_unproved, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&v->dec_order, 0, __ATOMIC_RELEASE);
}

int vtpv_v4l2_open(const char *dev, vtpv_v4l2 **out, char *errbuf, size_t errlen)
{
    struct v4l2_capability cap;
    struct v4l2_frmsizeenum fs;
    struct v4l2_format f;
    vtpv_v4l2 *v;
    uint32_t sw, sh, mw, mh;
    int fd, drain, iris, ost = ORDER_OFF;

    if (errbuf && errlen) errbuf[0] = 0;
    *out = NULL;
    if (!dev || !dev[0] || strlen(dev) >= sizeof v->dev) { snprintf(errbuf, errlen, "bad device path"); return VTPV_ERR_MALFORMED; }
    fd = S->open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { snprintf(errbuf, errlen, "open %s: %s", dev, strerror(errno)); return VTPV_ERR_UNSUPPORTED; }
    memset(&cap, 0, sizeof cap);
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) ||
        !((cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities) & V4L2_CAP_VIDEO_M2M_MPLANE)) {
        snprintf(errbuf, errlen, "%s: not a multiplanar mem2mem device", dev);
        S->close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    if (!fmt_supported(fd, OUTQ, V4L2_PIX_FMT_H264)) {
        snprintf(errbuf, errlen, "%s (%s): no H.264 decode", dev, (const char *)cap.card);
        S->close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    /* V4L2-DOMAIN-01: the coded H.264 frame-size range with its step, or refuse (never a guessed maximum, never one
     * entry of a list, never a grid the coded sizes are not on) */
    memset(&fs, 0, sizeof fs);
    fs.index = 0; fs.pixel_format = V4L2_PIX_FMT_H264;
    if (xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs)) {
        snprintf(errbuf, errlen, "%s: no H.264 frame-size enumeration (the supported sizes are unknown)", dev);
        S->close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE || !fs.stepwise.min_width || !fs.stepwise.min_height ||
        fs.stepwise.max_width < fs.stepwise.min_width || fs.stepwise.max_height < fs.stepwise.min_height) {
        snprintf(errbuf, errlen, "%s: H.264 frame sizes are %s (only a range is served)", dev,
                 fs.type == V4L2_FRMSIZE_TYPE_DISCRETE ? "a discrete list" : "not a usable range");
        S->close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    sw = fs.type == V4L2_FRMSIZE_TYPE_STEPWISE ? fs.stepwise.step_width : 1;    /* CONTINUOUS: step 1 */
    sh = fs.type == V4L2_FRMSIZE_TYPE_STEPWISE ? fs.stepwise.step_height : 1;
    mw = down16(fs.stepwise.max_width < VTPV_V4L2_MAXDIM ? fs.stepwise.max_width : VTPV_V4L2_MAXDIM);
    mh = down16(fs.stepwise.max_height < VTPV_V4L2_MAXDIM ? fs.stepwise.max_height : VTPV_V4L2_MAXDIM);
    if (!step_ok(sw, fs.stepwise.min_width) || !step_ok(sh, fs.stepwise.min_height)) {
        snprintf(errbuf, errlen, "%s: H.264 frame sizes %ux%u.. step %ux%u: not every 16-aligned coded size is on that "
                 "grid (not served)", dev, fs.stepwise.min_width, fs.stepwise.min_height, sw, sh);
        S->close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    if (mw < up16(fs.stepwise.min_width) || mh < up16(fs.stepwise.min_height)) {
        snprintf(errbuf, errlen, "%s: H.264 frame sizes %ux%u..%ux%u hold no 16-aligned coded size up to %u", dev,
                 fs.stepwise.min_width, fs.stepwise.min_height, fs.stepwise.max_width, fs.stepwise.max_height,
                 VTPV_V4L2_MAXDIM);
        S->close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    /* dev-decoder.rst "Querying capabilities": the raw (CAPTURE) formats are those of the current coded format, so
     * H.264 is selected on OUTPUT before NV12 is looked for */
    memset(&f, 0, sizeof f);
    f.type = OUTQ;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264; f.fmt.pix_mp.num_planes = 1;
    f.fmt.pix_mp.width = up16(fs.stepwise.min_width); f.fmt.pix_mp.height = up16(fs.stepwise.min_height);
    if (xioctl(fd, VIDIOC_S_FMT, &f) || f.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_H264 ||
        !fmt_supported(fd, CAPQ, V4L2_PIX_FMT_NV12)) {
        snprintf(errbuf, errlen, "%s (%s): no H.264 -> NV12 decode", dev, (const char *)cap.card);
        S->close(fd);
        return VTPV_ERR_UNSUPPORTED;
    }
    drain = try_dec_cmd(fd, V4L2_DEC_CMD_STOP) && try_dec_cmd(fd, V4L2_DEC_CMD_START);
    /* V4L2-ADMIT-02 only in its qualified domain (the driver whose source was audited), and there only with the
     * drain (the recovery of a unit whose picture does not come) and the pair described as that source creates it;
     * any other device's controls are not touched. The probe fd never streams; it is closed next. */
    iris = !strncmp((const char *)cap.driver, VTPV_V4L2_ORDER_DRIVER, sizeof cap.driver);
    if (iris && drain && order_ctrls_described(fd)) ost = set_decode_order(fd);
    S->close(fd);
    v = calloc(1, sizeof *v);
    if (!v) return VTPV_ERR_BACKEND;
    snprintf(v->dev, sizeof v->dev, "%s", dev);
    v->min_w = fs.stepwise.min_width; v->min_h = fs.stepwise.min_height;
    v->dev_max_w = fs.stepwise.max_width; v->dev_max_h = fs.stepwise.max_height;
    v->max_w = mw; v->max_h = mh;
    v->step_w = sw; v->step_h = sh;
    v->can_drain = drain;
    v->iris = iris;
    v->dec_order = ost == ORDER_ON;
    v->order_unproved = ost == ORDER_UNKNOWN;
    v->wait_ms = VTPV_V4L2_WAIT_MS;
    v->drain_ms = VTPV_V4L2_DRAIN_MS;
    v->next_id = 1;
    __atomic_add_fetch(&g_live, 1, __ATOMIC_SEQ_CST);
    *out = v;
    return VTPV_OK;
}

void vtpv_v4l2_close(vtpv_v4l2 *v)
{
    if (!v) return;
    for (int i = 0; i < MAXDEC; i++) if (v->decs[i]) vtpv_v4l2_close_decoder(v->decs[i]);
    free(v);
    __atomic_sub_fetch(&g_live, 1, __ATOMIC_SEQ_CST);
}

const char *vtpv_v4l2_dev(const vtpv_v4l2 *v) { return v ? v->dev : ""; }
void vtpv_v4l2_set_wait_ms(vtpv_v4l2 *v, unsigned ms) { if (v && ms) v->wait_ms = ms; }
void vtpv_v4l2_set_drain_ms(vtpv_v4l2 *v, unsigned ms) { if (v && ms) v->drain_ms = ms; }

void vtpv_v4l2_describe(const vtpv_v4l2 *v, char *buf, size_t n)
{
    if (!buf || !n) return;
    if (!v) { buf[0] = 0; return; }
    snprintf(buf, n, "coded frame sizes %ux%u..%ux%u (device max %ux%u, step %ux%u), drain %s, decode order %s",
             v->min_w, v->min_h, v->max_w, v->max_h, v->dev_max_w, v->dev_max_h, v->step_w, v->step_h,
             v->can_drain ? "yes" : "no",
             order_on(v) ? "yes (iris_driver, confirmed by G_CTRL)"
             : __atomic_load_n(&v->order_unproved, __ATOMIC_ACQUIRE) ? "no (iris_driver, control state unproved: refused)"
             : v->iris ? "no (iris_driver, not confirmed)" : "no");
}

int vtpv_v4l2_decode_order(const vtpv_v4l2 *v) { return v ? order_on(v) : 0; }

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
    for (unsigned i = 0; i < d->ncap; i++) if (d->cb[i].p) S->munmap(d->cb[i].p, d->cb[i].len);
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
    for (unsigned i = 0; i < d->nout; i++) if (d->ob[i].p) S->munmap(d->ob[i].p, d->ob[i].len);
    memset(d->ob, 0, sizeof d->ob);
    d->nout = 0;
    S->close(d->fd);
    d->fd = -1;
    d->out_on = d->cap_on = 0;
}

/* open the fd, set the formats, OUTPUT buffers; capture is set up at the first SOURCE_CHANGE */
static int open_fd(vtpv_v4l2_dec *d)
{
    struct v4l2_format f;
    struct v4l2_requestbuffers rb;
    struct v4l2_event_subscription es;

    d->fd = S->open(d->v->dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (d->fd < 0) return VTPV_ERR_BACKEND;
    memset(&f, 0, sizeof f);
    f.type = OUTQ;
    f.fmt.pix_mp.width = up16(d->w); f.fmt.pix_mp.height = up16(d->h);   /* the coded size (a placeholder) */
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
    /* V4L2-ADMIT-02: before this instance streams, read back; an instance whose state is not proved (neither ON nor
     * a confirmed withdrawal) is refused and demotes the device (no reordering stream for the rest of the handle's
     * life: new reordering sessions are refused at open, reopens of running ones here), and a reordering session
     * needs ON (never display order) */
    if (order_on(d->v)) {
        int st = set_decode_order(d->fd);
        d->dec_order = st == ORDER_ON;
        if (st == ORDER_UNKNOWN) {
            d->st.order_unproved++;
            order_demote(d->v);
            close_fd(d);
            return VTPV_ERR_UNSUPPORTED;
        }
    } else {
        d->dec_order = 0;                                  /* not probed: the controls are never touched */
    }
    if (d->reorder && !d->dec_order) { close_fd(d); return VTPV_ERR_UNSUPPORTED; }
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
        if (!(d->ob[i].p = S->mmap(pl[0].length, PROT_READ | PROT_WRITE, d->fd, pl[0].m.mem_offset))) goto fail;
        d->ob_free[i] = 1;
    }
    d->need_hdr = 1;
    d->first = 1;
    return VTPV_OK;
fail:
    close_fd(d);
    return VTPV_ERR_BACKEND;
}

static int requeue_capture(vtpv_v4l2_dec *d, unsigned i);

/* V4L2-GEOM-01: (re)allocate CAPTURE for the current format and compose rectangle.
 * (B1 r5) A reallocation after a resolution change queues the new pool only AFTER STREAMON: vb2 hands buffers queued
 * before STREAMON to the driver ahead of its start_streaming (vb2_start_streaming), i.e. while the change's LAST is
 * still pending, and iris returns such a buffer at once as another LAST when the old LAST was an empty (ERROR) one
 * (iris_vb2.c:321-336; iris_hfi_gen2_response.c:392-395 and iris_buffer.c:899-904 leave "LAST returned" unset) - a
 * LAST nobody asked for. CAPTURE STREAMON clears the pending change first (iris_common.c:112-121) and resets "LAST
 * returned" (iris_common.c:163); vb2 starts a queue with no buffer when the driver sets no minimum (iris sets none).
 * The first setup (no change pending) keeps queue-then-STREAMON. */
static int setup_capture(vtpv_v4l2_dec *d)
{
    struct v4l2_format f;
    struct v4l2_control c;
    struct v4l2_selection s;
    struct v4l2_requestbuffers rb;
    int t = CAPQ, realloc = d->cap_on;

    if (d->cap_on) {                                   /* after the old sequence's LAST buffer (VT-V4L2-SRC-01) */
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
    if (xioctl(d->fd, VIDIOC_G_SELECTION, &s) || s.r.left < 0 || s.r.top < 0 || !s.r.width || !s.r.height ||
        (s.r.left & 1) || (s.r.top & 1))
        return VTPV_ERR_BACKEND;                       /* no rectangle, or one NV12 cannot address: refused */
    d->vis_x = (uint32_t)s.r.left; d->vis_y = (uint32_t)s.r.top; d->vis_w = s.r.width; d->vis_h = s.r.height;
    if ((uint64_t)d->vis_x + d->vis_w > f.fmt.pix_mp.width || (uint64_t)d->vis_x + d->vis_w > d->bpl ||
        (uint64_t)d->vis_y + d->vis_h > d->scan || (uint64_t)d->bpl * d->scan * 3 > UINT32_MAX)
        return VTPV_ERR_BACKEND;
    d->need = d->bpl * d->scan + d->bpl * ((d->vis_y + d->vis_h + 1) / 2);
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
        if (d->need > pl[0].length) return VTPV_ERR_BACKEND;
        d->cb[i].len = pl[0].length;
        if (!(d->cb[i].p = S->mmap(pl[0].length, PROT_READ, d->fd, pl[0].m.mem_offset))) return VTPV_ERR_BACKEND;
        if (!realloc && xioctl(d->fd, VIDIOC_QBUF, &b)) return VTPV_ERR_BACKEND;
    }
    if (xioctl(d->fd, VIDIOC_STREAMON, &t)) return VTPV_ERR_BACKEND;
    d->cap_on = 1;
    for (unsigned i = 0; realloc && i < d->ncap; i++)
        if (requeue_capture(d, i) != VTPV_OK) return VTPV_ERR_BACKEND;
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

static int dec_cmd(vtpv_v4l2_dec *d, uint32_t cmd)
{
    struct v4l2_decoder_cmd c;
    memset(&c, 0, sizeof c);
    c.cmd = cmd;
    return xioctl(d->fd, VIDIOC_DECODER_CMD, &c) ? R_FATAL : VTPV_OK;
}

/* VT-V4L2-FATAL-01: a fresh instance; the next unit gets every held parameter set, recovery at the next IDR */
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
    size_t q;
    int slot = -1, i, n, nsps = 0, rc = VTPV_ERR_MALFORMED;

    *out = NULL;
    if (!v) return VTPV_ERR_MALFORMED;
    if (codec != VTPV_CODEC_H264) return VTPV_ERR_UNSUPPORTED;
    /* V4L2-DOMAIN-01 on the CODED size (16-aligned, frame_mbs_only); max_* are 16-aligned, so visible <= max too */
    if (!width || !height || width > VTPV_V4L2_MAXDIM || height > VTPV_V4L2_MAXDIM || up16(width) < v->min_w ||
        up16(height) < v->min_h || up16(width) > v->max_w || up16(height) > v->max_h)
        return VTPV_ERR_UNSUPPORTED;
    if (!extradata || extradata_len < 7 || extradata[0] != 1) return VTPV_ERR_MALFORMED;
    for (i = 0; i < MAXDEC; i++) if (!v->decs[i]) { slot = i; break; }
    if (slot < 0) return VTPV_ERR_NO_SLOTS;
    d = calloc(1, sizeof *d);
    if (!d) return VTPV_ERR_BACKEND;
    d->v = v; d->fd = -1; d->w = width; d->h = height; d->held = -1;
    d->wait_ms = v->wait_ms; d->drain_ms = v->drain_ms; d->can_drain = v->can_drain;
    d->nls = (extradata[4] & 3) + 1;
    /* avcC: every SPS (V4L2-ADMIT-01) and PPS into the per-id store */
    q = 5;
    for (int pass = 0; pass < 2; pass++) {
        if (q >= extradata_len) goto fail;
        n = pass ? extradata[q] : (extradata[q] & 0x1f);
        q++;
        for (i = 0; i < n; i++) {
            size_t l;
            if (q + 2 > extradata_len) goto fail;
            l = (size_t)extradata[q] << 8 | extradata[q + 1];
            q += 2;
            if (!l || q + l > extradata_len || (extradata[q] & 0x1f) != (pass ? 8 : 7)) goto fail;
            if (l > VTPV_V4L2_PS_MAX) { rc = VTPV_ERR_UNSUPPORTED; goto fail; }
            if (!pass) {
                const char *why = NULL;
                int poc = -1, a = sps_domain(extradata + q, l, &poc, &why);
                if (a < 0) goto fail;
                if (a == 0) { rc = VTPV_ERR_UNSUPPORTED; goto fail; }
                if (!poc_admitted(poc, order_on(v))) { rc = VTPV_ERR_UNSUPPORTED; goto fail; }   /* no instance */
                if (poc != 2) d->reorder = 1;              /* V4L2-ADMIT-02 */
                nsps++;
            }
            if ((rc = ps_store(d, extradata + q, l)) != VTPV_OK) goto fail;
            rc = VTPV_ERR_MALFORMED;
            q += l;
        }
    }
    if (!nsps) goto fail;
    if ((rc = open_fd(d)) != VTPV_OK) { if (rc != VTPV_ERR_UNSUPPORTED) rc = VTPV_ERR_BACKEND; goto fail; }
    d->id = v->next_id++;
    if (!v->next_id) v->next_id = 1;
    v->decs[slot] = d;
    *out = d;
    return VTPV_OK;
fail:
    ps_free(d);
    free(d);
    return rc;
}

void vtpv_v4l2_close_decoder(vtpv_v4l2_dec *d)
{
    if (!d) return;
    for (int i = 0; i < MAXDEC; i++) if (d->v->decs[i] == d) d->v->decs[i] = NULL;
    close_fd(d);
    ps_free(d);
    free(d->carry);
    free(d);
}

uint32_t vtpv_v4l2_output_format(const vtpv_v4l2_dec *d) { (void)d; return VTPV_CV_420V; } /* = vtpv_lavc for H.264 */

void vtpv_v4l2_get_stats(const vtpv_v4l2_dec *d, vtpv_v4l2_stats *out)
{
    if (!d || !out) return;
    *out = d->st;
    out->decode_order = (unsigned)d->dec_order;
    out->reorder = (unsigned)d->reorder;
}

static void fill_frame(const vtpv_v4l2_dec *d, vtpv_v4l2_frame *out)
{
    const uint8_t *b = d->cb[d->held].p + d->held_off;
    out->width = d->vis_w; out->height = d->vis_h; out->pixfmt = VTPV_PIXFMT_NV12;
    out->plane[0] = b + (size_t)d->vis_y * d->bpl + d->vis_x;
    out->plane[1] = b + (size_t)d->bpl * d->scan + (size_t)(d->vis_y / 2) * d->bpl + d->vis_x;
    out->stride[0] = out->stride[1] = d->bpl;
}

/* every finished OUTPUT buffer back; a failing dequeue or an errored bitstream buffer is VT-V4L2-FATAL-01 */
static int reclaim_output(vtpv_v4l2_dec *d)
{
    for (;;) {
        struct v4l2_plane pl[1];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
        b.type = OUTQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
        if (xioctl(d->fd, VIDIOC_DQBUF, &b)) return errno == EAGAIN ? VTPV_OK : R_FATAL;
        if (b.index >= d->nout || (b.flags & V4L2_BUF_FLAG_ERROR)) return R_FATAL;
        d->ob_free[b.index] = 1;
    }
}

/* Service events and buffers until this unit's picture (timestamp == d->seq) is held, within the bound, draining
 * a deferred picture (VT-V4L2-DEFER-01) and following a resolution change (VT-V4L2-SRC-01). VTPV_OK, VTPV_ERR_BACKEND
 * (this unit has no usable picture; the instance stays) or R_FATAL. */
static int all_output_back(const vtpv_v4l2_dec *d)
{
    for (unsigned i = 0; i < d->nout; i++) if (!d->ob_free[i]) return 0;
    return 1;
}

/* every queued event: a SOURCE_CHANGE before CAPTURE exists sets CAPTURE up; one after it marks the old sequence as
 * ending at its LAST buffer (*src) */
static int take_events(vtpv_v4l2_dec *d, int *src)
{
    struct v4l2_event e;
    while (xioctl(d->fd, VIDIOC_DQEVENT, &e) == 0) {
        if (e.type != V4L2_EVENT_SOURCE_CHANGE) continue;
        if (!d->cap_on) { if (setup_capture(d) != VTPV_OK) return R_FATAL; }
        else *src = 1;
    }
    return VTPV_OK;
}

/* a resolution change handled inside a drain: its CAPTURE STREAMOFF may have ended the drain (dev-decoder.rst
 * "Drain": STREAMOFF on either queue aborts it) or not (iris clears no sub-state at it, iris_common.c:211-236). A
 * second STOP decides without guessing: accepted = no drain was in progress, a new drain of the same (one in flight)
 * input starts; EBUSY = a drain is in progress (iris: DRAIN set, iris_state.c:270-273) and its LAST follows - from the
 * firmware, or, if the firmware ended it with the change's own LAST (DRAIN_LAST already set), as the first CAPTURE
 * buffer queued after STREAMON (STREAMON resets "LAST returned", iris_common.c:163; a buffer queued while a drain LAST
 * is pending comes back as an empty LAST, iris_vb2.c:321-336). If the firmware dropped the drain, no LAST comes: the
 * bound ends the unit (qualification hold, VT-V4L2-SRC-01). VTPV_OK or R_FATAL. */
static int restop(vtpv_v4l2_dec *d, int *busy)
{
    struct v4l2_decoder_cmd c;
    memset(&c, 0, sizeof c);
    c.cmd = V4L2_DEC_CMD_STOP;
    if (xioctl(d->fd, VIDIOC_DECODER_CMD, &c) == 0) { d->st.drain_restops++; return VTPV_OK; }
    if (errno == EBUSY) { d->st.drain_busy++; *busy = 1; return VTPV_OK; }
    return R_FATAL;
}

typedef struct wstate { int draining, drained_last, busy, src, got, pic_err; } wstate;

/* (B1 r5) every dequeueable CAPTURE buffer, until EAGAIN or a LAST: VTPV_OK or R_FATAL.
 * A LAST is classified BEFORE its buffer is held or requeued (the old sequence's or the drain's; the SOURCE_CHANGE is
 * queued before the old sequence's LAST, dev-decoder.rst "Dynamic Resolution Change" steps 1-2 and
 * iris_hfi_gen2_response.c:666-681 with the PSC LAST refused without DRC, :363-367 and iris_state.c:209-226, but can
 * be queued after this pass's DQEVENT: every queued event is taken first). Once a change is known (w->src), every
 * buffer dequeued is of the CAPTURE generation it retires: never held, never requeued (STREAMOFF returns it). This
 * unit's picture there is refused (old_seq_pictures): the admitted unit carries every parameter set before its first
 * slice (V4L2-ADMIT-03), so its picture follows the change point; a picture already held in that generation is
 * released before the pool is (pointers into it are never published). An ERROR buffer that is not LAST fails this
 * unit (iris sends ERROR buffers with payload 0 and timestamp 0, iris_buffer.c:899-904, so the timestamp cannot
 * match; one unit is in flight, so it is this unit's: VT-V4L2-ERR-01). */
static int cap_pass(vtpv_v4l2_dec *d, wstate *w)
{
    for (;;) {
        struct v4l2_plane pl[1];
        struct v4l2_buffer b;
        int last = 0;
        memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
        b.type = CAPQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
        if (xioctl(d->fd, VIDIOC_DQBUF, &b)) {
            if (errno == EAGAIN) return VTPV_OK;
            if (errno != EPIPE) return R_FATAL;
            last = 2;                                          /* LAST already dequeued: no buffer */
            if (!w->src && take_events(d, &w->src) != VTPV_OK) return R_FATAL;
        } else {
            uint64_t ts = (uint64_t)b.timestamp.tv_sec * 1000000u + (uint64_t)b.timestamp.tv_usec;
            uint32_t off = pl[0].data_offset, used = pl[0].bytesused;
            int keep = 0, old;
            if (b.index >= d->ncap || used > d->cb[b.index].len) return R_FATAL;
            last = (b.flags & V4L2_BUF_FLAG_LAST) ? 1 : 0;
            if (last && !w->src && take_events(d, &w->src) != VTPV_OK) return R_FATAL;
            old = w->src;
            if (b.flags & V4L2_BUF_FLAG_ERROR) {
                if (!last && !w->got && !w->pic_err) { d->st.pic_errors++; w->pic_err = 1; }
            } else if (used && ts == d->seq && !w->got) {
                if (old) { d->st.old_seq_pictures++; w->pic_err = 1; }
                else if (off >= used || (uint64_t)off + d->need > used) { d->st.bad_payload++; w->pic_err = 1; }
                else { d->held = (int)b.index; d->held_off = off; w->got = keep = 1; }
            } else if (used) {
                d->st.foreign++;                               /* another unit's picture: not ours */
            }
            if (!keep && !old && requeue_capture(d, b.index) != VTPV_OK) return R_FATAL;
        }
        if (!last) continue;
        if (w->src) {
            if (w->got) {                                      /* held in the generation being retired */
                w->got = 0; d->held = -1;
                d->st.old_seq_pictures++; w->pic_err = 1;
            }
            if (setup_capture(d) != VTPV_OK) return R_FATAL;
            w->src = 0;
            d->st.src_changes++;
            if (w->draining && restop(d, &w->busy) != VTPV_OK) return R_FATAL;
            return VTPV_OK;
        }
        if (!w->draining) return R_FATAL;                      /* an unsolicited end of stream */
        w->drained_last = 1;                                   /* START once the OUTPUT side is back too */
        if (w->busy) d->st.drain_continued++;
        return VTPV_OK;
    }
}

static int wait_picture(vtpv_v4l2_dec *d, double t_queue, double deadline)
{
    wstate w;
    memset(&w, 0, sizeof w);
    for (;;) {
        double t = now_ms(), left = deadline - t;
        short rev = 0;
        if (left <= 0) { d->st.timeouts++; return R_FATAL; }
        if (!w.got && !w.pic_err && !w.draining && !w.src && d->can_drain && d->cap_on && t - t_queue >= d->drain_ms) {
            if (dec_cmd(d, V4L2_DEC_CMD_STOP) != VTPV_OK) return R_FATAL;
            w.draining = 1;
            d->st.drains++;
        }
        /* VT-V4L2-DEFER-01 drain completion (dev-decoder.rst "Drain"): the LAST CAPTURE buffer AND every OUTPUT
         * buffer queued before STOP dequeued (one unit in flight: every OUTPUT buffer queued now), then START. (B1 r5)
         * The LAST no longer blocks the CAPTURE queue then: one sweep collects this unit's picture if it is already
         * done (a drain that ended with a resolution change's LAST: the unit decodes after the reallocation). */
        if (w.draining && w.drained_last && all_output_back(d)) {
            if (dec_cmd(d, V4L2_DEC_CMD_START) != VTPV_OK) return R_FATAL;   /* EBUSY included: reset */
            w.draining = w.drained_last = 0;
            if (!w.got && !w.pic_err && cap_pass(d, &w) != VTPV_OK) return R_FATAL;
            return w.got ? VTPV_OK : VTPV_ERR_BACKEND;
        }
        if (S->poll1(d->fd, w.drained_last ? (POLLOUT | POLLPRI) : (POLLIN | POLLOUT | POLLPRI), &rev,
                     left > 5 ? 5 : (int)left + 1) < 0 && errno != EINTR)
            return R_FATAL;
        if ((rev & POLLERR) && d->cap_on) return R_FATAL;
        if ((rev & POLLPRI) && take_events(d, &w.src) != VTPV_OK) return R_FATAL;
        if (reclaim_output(d) != VTPV_OK) return R_FATAL;
        if (!d->cap_on || w.drained_last) continue;
        if (cap_pass(d, &w) != VTPV_OK) return R_FATAL;
        if (w.src || w.draining) continue;
        if (w.got) return VTPV_OK;
        if (w.pic_err) return VTPV_ERR_BACKEND;
    }
}

/* the unit's parameter sets become the held ones (VT-V4L2-FATAL-01); a partial store: re-supply it, resync */
static int commit_ps(vtpv_v4l2_dec *d, const uint8_t *sample, size_t sample_len)
{
    for (size_t s = 0; s < sample_len; ) {
        size_t nl = 0;
        for (int k = 0; k < d->nls; k++) nl = nl << 8 | sample[s + k];
        s += (size_t)d->nls;
        int t = sample[s] & 0x1f;
        if ((t == 7 || t == 8) && ps_store(d, sample + s, nl) != VTPV_OK) {
            d->need_hdr = 1;
            d->resync = 1;
            return VTPV_ERR_BACKEND;
        }
        s += nl;
    }
    return VTPV_OK;
}

int vtpv_v4l2_decode(vtpv_v4l2_dec *d, const uint8_t *sample, size_t sample_len, vtpv_v4l2_frame *out)
{
    size_t s = 0, len = 0, add = 0, hdr = 0;
    int has_vcl = 0, idr = 0, ref = 0, has_ps = 0, has_sps = 0, ps_refused = 0, bi = -1, rc, reo = 0;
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
    /* walk the NAL units: framing, admission of in-band SPS, parameter-set ids and sizes, VCL presence. Nothing is
     * stored or sent before every check of the unit has passed (VT-V4L2-RESYNC-01). */
    rc = VTPV_OK;
    while (s + (size_t)d->nls <= sample_len) {
        size_t nl = 0;
        for (int k = 0; k < d->nls; k++) nl = nl << 8 | sample[s + k];
        s += (size_t)d->nls;
        if (!nl || nl > sample_len - s) { rc = VTPV_ERR_MALFORMED; break; }
        int t = sample[s] & 0x1f;
        if (t == 7 || t == 8) {
            has_ps = 1;
            /* V4L2-ADMIT-03 (B1 r5): every parameter set before the unit's first slice. One after a slice would
             * begin the next access unit (ITU-T H.264 7.4.1.2.3), and a sequence change there would put this unit's
             * picture before the change point (in the CAPTURE generation it retires): refused */
            if (has_vcl) { ps_refused = 1; rc = VTPV_ERR_MALFORMED; break; }
            if (nl > VTPV_V4L2_PS_MAX) { ps_refused = 1; rc = VTPV_ERR_TOO_LARGE; break; }
            if (ps_id(sample + s, nl) < 0) { ps_refused = 1; rc = VTPV_ERR_MALFORMED; break; }
        }
        if (t == 7) {                                      /* V4L2-ADMIT-01/02 on this instance */
            const char *why = NULL;
            int poc = -1;
            if (sps_domain(sample + s, nl, &poc, &why) != 1 || !poc_admitted(poc, d->dec_order)) {
                ps_refused = 1;
                rc = VTPV_ERR_UNSUPPORTED;                 /* VT-V4L2-RESYNC-01 */
                break;
            }
            if (poc != 2) reo = 1;
            has_sps = 1;
        }
        if (t >= 1 && t <= 5) { has_vcl = 1; if (sample[s] & 0x60) ref = 1; }
        if (t == 5) idr = 1;
        len += 4 + nl;
        s += nl;
    }
    if (rc == VTPV_OK && s != sample_len) rc = VTPV_ERR_MALFORMED;
    if (rc != VTPV_OK) {
        /* a REFUSED parameter set (B1 r5: only that - a unit failing for its framing is just malformed): the decoder
         * never sees it and the store keeps the last coherent sets; the following units would decode against the
         * old ones, so they fail until an admitted SPS (VT-V4L2-RESYNC-01) */
        if (ps_refused) { d->resync = 1; d->carry_len = 0; d->need_hdr = 1; }
        d->st.errors++;
        return rc;
    }
    if (d->resync && !has_sps) { d->st.errors++; return VTPV_ERR_BACKEND; }   /* no device work, nothing stored */
    if (has_vcl && (d->need_idr || d->resync) && !idr) {
        /* (B1 r5) an inter unit while recovery waits for an IDR: no device work. Its parameter sets are the stream's
         * current ones - committed, the IDR's header carries them - and an admitted SPS ends a resync ("the next IDR
         * (this unit or a later one)", VT-V4L2-RESYNC-01). The carry belonged to this picture (VT-V4L2-CARRY-01). */
        if (has_ps && commit_ps(d, sample, sample_len) != VTPV_OK) { d->st.errors++; return VTPV_ERR_BACKEND; }
        if (reo) d->reorder = 1;                           /* the committed SPS: a reopened instance orders by decode */
        if (has_ps || d->carry_len) d->need_hdr = 1;
        if (d->resync) { d->resync = 0; d->need_idr = 1; }
        d->carry_len = 0;
        d->st.errors++;
        return VTPV_ERR_BACKEND;
    }
    if (!has_vcl && d->carry_len + len > VTPV_V4L2_CARRY_MAX) {    /* VT-V4L2-CARRY-01, before anything is stored */
        d->carry_len = 0;
        d->need_hdr = 1;                                   /* the discarded carry's parameter sets: re-supplied */
        d->st.carry_overflows++;
        d->st.errors++;
        return VTPV_ERR_TOO_LARGE;
    }
    /* VT-V4L2-CARRY-01 (r5): a picture unit too large for an OUTPUT buffer is refused before anything of it is
     * committed - its parameter sets never enter the store, a resync stays; the unchanged store goes with the next
     * unit, and a lost reference picture makes the following inter units wait for an IDR. (B1 r5) The carry is
     * emptied, as on an overflow: its SEI belonged to the refused picture, its parameter sets are in the store. */
    if (has_vcl && (d->need_hdr ? ps_header_after(d, sample, sample_len) : 0) + d->carry_len + len > out_cap(d)) {
        d->need_hdr = 1;
        d->carry_len = 0;
        if (ref) d->need_idr = 1;
        d->st.errors++;
        return VTPV_ERR_TOO_LARGE;
    }
    if (d->resync) { d->resync = 0; d->need_idr = 1; }     /* an admitted SPS: recovery at an IDR (this or later) */
    /* the unit is well formed and admitted: its parameter sets are now the held ones (VT-V4L2-FATAL-01) */
    if (has_ps && commit_ps(d, sample, sample_len) != VTPV_OK) { d->st.errors++; return VTPV_ERR_BACKEND; }
    if (reo) d->reorder = 1;                               /* a reopened instance must order by decode too */
    if (!has_vcl) {                                        /* parameter sets / SEI: carried to the next picture unit */
        for (s = 0; s < sample_len; ) {
            size_t nl = 0;
            for (int k = 0; k < d->nls; k++) nl = nl << 8 | sample[s + k];
            s += (size_t)d->nls;
            if (append(&d->carry, &d->carry_len, &d->carry_cap, (const uint8_t *)"\0\0\0\1", 4) ||
                append(&d->carry, &d->carry_len, &d->carry_cap, sample + s, nl)) {
                d->need_hdr = 1;                           /* the store holds what the carry lost */
                d->st.errors++;
                return VTPV_ERR_BACKEND;
            }
            s += nl;
        }
        d->st.dropped++;
        return VTPV_DROPPED;
    }
    /* a free OUTPUT buffer (one unit in flight: the previous one is back within its own wait) */
    double t0 = now_ms(), deadline = t0 + (d->first ? 2.0 : 1.0) * d->wait_ms;
    for (rc = VTPV_OK;;) {
        for (i = 0; i < d->nout; i++) if (d->ob_free[i]) { bi = (int)i; break; }
        if (bi >= 0) break;
        if ((rc = reclaim_output(d)) != VTPV_OK) break;
        for (i = 0; i < d->nout; i++) if (d->ob_free[i]) { bi = (int)i; break; }
        if (bi >= 0) break;
        if (now_ms() > deadline) { d->st.timeouts++; rc = R_FATAL; break; }
        short rev = 0;
        (void)S->poll1(d->fd, POLLOUT, &rev, 5);
    }
    if (rc == VTPV_OK) {
        hdr = d->need_hdr ? ps_header(d, NULL) : 0;
        add = hdr + d->carry_len + len;
        if (add > d->ob[bi].len) rc = R_FATAL;             /* unreachable: checked against out_cap() before commit */
    }
    if (rc == VTPV_OK) {
        dst = d->ob[bi].p;
        len = 0;
        if (hdr) len = ps_header(d, dst);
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
        struct v4l2_plane pl[1];
        struct v4l2_buffer b;
        memset(pl, 0, sizeof pl); memset(&b, 0, sizeof b);
        d->seq++;
        pl[0].bytesused = (uint32_t)len;
        b.index = (unsigned)bi; b.type = OUTQ; b.memory = V4L2_MEMORY_MMAP; b.m.planes = pl; b.length = 1;
        b.timestamp.tv_sec = (time_t)(d->seq / 1000000u);
        b.timestamp.tv_usec = (suseconds_t)(d->seq % 1000000u);
        if (xioctl(d->fd, VIDIOC_QBUF, &b)) rc = R_FATAL;
        else {
            d->ob_free[bi] = 0;
            if (!d->out_on) {
                int t = OUTQ;
                if (xioctl(d->fd, VIDIOC_STREAMON, &t)) rc = R_FATAL;
                else d->out_on = 1;
            }
        }
    }
    if (rc == VTPV_OK) {
        d->need_hdr = 0;
        d->carry_len = 0;
        rc = wait_picture(d, now_ms(), deadline);
    }
    d->first = 0;
    if (rc == R_FATAL) {                                    /* VT-V4L2-FATAL-01 */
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
