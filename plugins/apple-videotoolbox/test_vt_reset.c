/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_vt_reset.c - the device ends a dead driver's video sessions (VIDEO-SESSION-LEAK-16).
 *
 * The plugin's own source is included (its functions are static); vt_setup runs on a real libvfio-user context, the driver's
 * register writes go through vt_bar0, QEMU's reset through the ops table in the host's order (quiesce, reset, resume).
 * Double: force_h264=1 stands for a decoder. No GPU, no guest, no client.
 *
 * VTR-01 status 0 written by the driver closes every session, says how many in one line and drops the undelivered messages
 * VTR-02 QEMU's reset does the same
 * VTR-03 neither says anything when no session is open; a status other than 0 closes nothing
 * VTR-04 an open that is refused reaches the host's log
 * VTR-05 as many replies as decoders wait for a guest that is slow to take them, in order, none lost
 * VTR-06 the ring is full: the request stays in the guest's queue, untouched, until the guest takes a message; none is lost
 * VTR-07 a reset takes the old driver's queues, vectors and interrupt cause away, and does so before it ends the sessions: a late
 *        notify finds nothing, and the old rings stay as they were
 * VTR-08 no queue is served before the new driver has enabled it and set DRIVER_OK; then the exchange starts at index 0.
 *        (Apple's transport: updateStatus 1, 2, 8, 4 in performDeviceInitialization, notifyQueue returns while bit 4 is clear,
 *        reset writes 0 and reads until 0. AppleVirtIO 25C56 x86_64, 0x1ff7e and AppleVirtIOPCITransport.)
 * VTR-09 room is counted with what a landing and the messages held behind it still send; the end of the landing takes the waiting
 *        request without a notify
 * VTR-10 QEMU's reset switches MSI-X off before it resets the device (vfio_user_pci_reset: vfio_pci_pre_reset, then DEVICE_RESET). A
 *        picture that is finished in between raises nothing and is no error; with MSI-X on the same picture raises vector 1. Here with a
 *        real libvfio-user client and libvfio-user's own error lines. As D-PVG-MSI-DISABLED-RAISE for the graphics device.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "aw_session.h"
#include "vt_worker.h"
#include "aw_sbuf.h"
static void probe(void);
#define vt_worker_reset(w, q) (probe(), vt_worker_reset(w, q))
#define aw_engine_reset(e) (probe(), aw_engine_reset(e))
/* a decoder that opens, instead of force_h264's that refuses */
static const aw_session_cfg *with_decoder(const aw_session_cfg *c);
#define aw_engine_create(c) aw_engine_create(with_decoder(c))
#include "apple-videotoolbox.c"
#include "../uniq-vgpu/vfu_mini_client.h"
#include <sys/eventfd.h>
static int g_opened, g_closed;
static int dec_open(void *c, uint32_t codec, uint32_t w, uint32_t h, const uint8_t *x, size_t n, void **dec)
{ (void)c; (void)codec; (void)w; (void)h; (void)x; (void)n; *dec = &g_opened; g_opened++; return 0; }
static void dec_close(void *dec) { (void)dec; g_closed++; }
static int g_hold;      /* the decoder takes that long */
static int dec_decode(void *dec, const uint8_t *s, size_t n, vtpv_decoded_frame *f)
{ (void)dec; (void)s; (void)n; (void)f; while (__atomic_load_n(&g_hold, __ATOMIC_ACQUIRE)) usleep(200); return 0; }
static int lend(void *c, const uint8_t u[16], uint64_t id, uint32_t w, uint32_t h, aw_out_buffer *o)
{ (void)c; (void)w; (void)h; memcpy(o->uuid, u, 16); o->mapping_id = id; return 0; }
static int land(void *c, const vtpv_decoded_frame *f, const aw_out_buffer *b) { (void)c; (void)f; (void)b; return 0; }
static const aw_session_cfg *with_decoder(const aw_session_cfg *c)
{
    static vtpv_decoder_backend be; static aw_session_cfg mine;
    mine = *c; be = *c->be; be.open_decoder = dec_open; be.close_decoder = dec_close; be.decode = dec_decode; mine.be = &be;
    mine.resolve_buffer = lend; mine.copy_frame = land;
    return &mine;
}

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char g_log[8192], g_info[512];      /* errors and warnings; the last line of level 2 */
static void cap_log(void *host, int level, const char *fmt, ...)
{
    size_t n = strlen(g_log);
    va_list ap;
    (void)host;
    va_start(ap, fmt);
    if (level <= 1) vsnprintf(g_log + n, sizeof g_log - n, fmt, ap);
    else if (level == 2) vsnprintf(g_info, sizeof g_info, fmt, ap);
    va_end(ap);
}
static int g_irqs;
static vfu_ctx_t *g_real;          /* VTR-10: the interrupts go to its client, as host_irq_trigger does */
static int no_irq(void *host, uint32_t sub) { (void)host; g_irqs++; return g_real && vfu_irq_trigger(g_real, sub) < 0 ? -EINVAL : 0; }
static const qdp_host_ops g_host = { .size = sizeof(qdp_host_ops), .irq_trigger = no_irq, .log = cap_log };
/* the device's raises since irqs_from(): called for, or withheld because no client has MSI-X on (every test without a client) */
static uint64_t g_off_from;
static void irqs_from(const vt_dev *d) { g_irqs = 0; g_off_from = d->line.msi_disabled_raises; }
static int raises(const vt_dev *d) { return g_irqs + (int)(d->line.msi_disabled_raises - g_off_from); }

/* ---- the guest's side: two rings of 8 in its memory, set up through the registers ---- */
#define RAM 0x100000u              /* where it lies in the guest */
static _Alignas(4096) uint8_t g_ram[0x10000];
enum { R_DESC = 0, R_AVAIL = 0x400, R_USED = 0x800, R_BUF = 0x1000, R_Q = 0x8000 };   /* queue 1 lies R_Q further */
static void reg(unsigned off, unsigned n, uint64_t v) { (void)vt_bar0(NULL, (char *)&v, n, VT_CFG_COMMON + off, true); }
static uint64_t rreg(unsigned off, unsigned n) { uint64_t v = 0; (void)vt_bar0(NULL, (char *)&v, n, VT_CFG_COMMON + off, false); return v; }
static void notify(unsigned q) { uint16_t v = (uint16_t)q; (void)vt_bar0(NULL, (char *)&v, 2, VT_CFG_NOTIFY + 4 * q, true); }
static void set_queues(void)
{
    memset(g_ram, 0, sizeof g_ram);
    reg(0x10, 2, 2);
    for (unsigned q = 0; q < 2; q++) {
        reg(0x16, 2, q); reg(0x18, 2, 8); reg(0x1a, 2, q);
        reg(0x20, 8, RAM + q * R_Q + R_DESC); reg(0x28, 8, RAM + q * R_Q + R_AVAIL); reg(0x30, 8, RAM + q * R_Q + R_USED);
        reg(0x1c, 2, 1);
    }
}
static uint16_t *avail(unsigned q) { return (uint16_t *)(void *)(g_ram + q * R_Q + R_AVAIL); }
static uint16_t used(unsigned q) { return ((uint16_t *)(void *)(g_ram + q * R_Q + R_USED))[1]; }
static vtpv_vq_desc *desc(unsigned q) { return (vtpv_vq_desc *)(void *)(g_ram + q * R_Q + R_DESC); }
static void post(unsigned q, unsigned head) { avail(q)[2 + avail(q)[1] % 8] = (uint16_t)head; avail(q)[1]++; }
static void post_receiver(void) { desc(1)[0] = (vtpv_vq_desc){ RAM + R_Q + R_BUF, 0x1000, VTPV_VQ_DESC_F_WRITE, 0 }; post(1, 0); }
static size_t pdec(uint8_t *m, unsigned i, uint64_t id)
{
    uint8_t u[16] = { 0xe0, (uint8_t)i, (uint8_t)(i >> 8), 1 };
    aw_builder b;
    aw_builder_init(&b, m, 256);
    aw_build_header(&b, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, u, id);
    return aw_build_finalize(&b);
}
static int32_t *send_open(unsigned i)          /* a +dec in queue 0; returns where its status will be */
{
    int32_t *st = (int32_t *)(void *)(g_ram + R_BUF + 0x800);
    desc(0)[0] = (vtpv_vq_desc){ RAM + R_BUF, (uint32_t)pdec(g_ram + R_BUF, i, 100 + i), VTPV_VQ_DESC_F_NEXT, 1 };
    desc(0)[1] = (vtpv_vq_desc){ RAM + R_BUF + 0x800, 4, VTPV_VQ_DESC_F_WRITE, 0 };
    *st = 0x5a5a5a5a;
    post(0, 0);
    return st;
}

/* called where the device ends the sessions: is the old driver's way in and out closed by then? */
static int g_probes, g_open_way;
static void probe(void)
{
    const vt_dev *d = g_dev;
    g_probes++;
    g_open_way += d->device_status || d->queues[0].ready || d->queues[1].ready || d->pend_count || d->isr ||
                  d->msix_config != VT_MSIX_NO_VECTOR || d->queue_msix[0] != VT_MSIX_NO_VECTOR || d->queue_msix[1] != VT_MSIX_NO_VECTOR;
}

static void status(uint8_t v) { char b = (char)v; g_log[0] = 0; (void)vt_bar0(NULL, &b, 1, VT_CFG_COMMON + 0x14, true); }
static void open_sessions(vt_dev *d, unsigned n)
{
    pthread_mutex_lock(&d->m);
    for (unsigned i = 0; i < n; i++) {
        uint8_t m[256];
        CHECK(aw_engine_deliver(d->engine, m, pdec(m, i, 100 + i)) == AW_NOERR, "open %u", i);
    }
    pthread_mutex_unlock(&d->m);
}

static int32_t open_one(vt_dev *d, unsigned i)
{
    uint8_t m[256];
    pthread_mutex_lock(&d->m);
    const int32_t st = aw_engine_deliver(d->engine, m, pdec(m, i, 100 + i));
    pthread_mutex_unlock(&d->m);
    return st;
}

/* the exchange a new driver starts: a receiver, a +dec, its status and its reply */
static void exchange(vt_dev *d, unsigned i, const char *what)
{
    aw_msg_view v;
    int32_t *st;
    const uint16_t u0 = used(0), u1 = used(1);
    const unsigned open = aw_engine_open_sessions(d->engine);
    post_receiver(); notify(1);
    st = send_open(i); notify(0);
    CHECK(*st == AW_NOERR && used(0) == u0 + 1 && used(1) == u1 + 1 && aw_engine_open_sessions(d->engine) == open + 1 && d->pend_count == 0 &&
          aw_parse(g_ram + R_Q + R_BUF, aw_get_be32(g_ram + R_Q + R_BUF), &v) == AW_PARSE_OK && v.reply_id == 100 + i, "%s: status %d, used %u %u", what, *st, used(0), used(1));
}

static void rings(vt_dev *d, void *priv, const qdp_device_ops *ops, const char *args)
{
    uint8_t was[sizeof g_ram];
    d->regions[0] = (qdp_dma_region){ .iova = RAM, .len = sizeof g_ram, .vaddr = g_ram };
    d->n_regions = 1;
    for (int how = 0; how < 2; how++) {
        const char *w = how ? "device reset" : "status 0";
        /* VTR-08: enabled queues wait for DRIVER_OK, DRIVER_OK for enabled queues */
        status(0); status(1); status(3); status(11);
        set_queues();
        CHECK(open_one(d, 9) == AW_NOERR && d->pend_count == 1, "a reply waits");
        post_receiver(); (void)send_open(1);
        memcpy(was, g_ram, sizeof was); irqs_from(d); g_log[0] = 0;
        notify(1); notify(0);
        CHECK(!memcmp(was, g_ram, sizeof was) && !raises(d) && !g_log[0] && aw_engine_open_sessions(d->engine) == 1 && d->pend_count == 1, "VTR-08 %s %s: served before DRIVER_OK: %s", args, w, g_log);
        status(15);
        notify(1); post_receiver(); notify(0);
        CHECK(used(0) == 1 && used(1) == 2 && raises(d) == 3 && aw_engine_open_sessions(d->engine) == 2, "VTR-08 %s %s: after DRIVER_OK what waited is served (%u %u, %d interrupts)", args, w, used(0), used(1), raises(d));
        exchange(d, 2, "VTR-08 the exchange goes on");
        /* VTR-07 */
        post_receiver(); (void)send_open(3);
        d->isr = 1; pvg_intx_raise(&d->line.intx);
        memcpy(was, g_ram, sizeof was); irqs_from(d); g_probes = g_open_way = 0;
        if (how) { CHECK(ops->quiesce(priv) == 0 && ops->reset(priv, VFU_RESET_DEVICE) == 0, "reset"); ops->resume(priv); }
        else status(0);
        CHECK(g_probes == 1 && !g_open_way, "VTR-07 %s %s: the queues went after the sessions (%d %d)", args, w, g_probes, g_open_way);
        g_log[0] = 0;
        notify(0); notify(1);
        CHECK(!memcmp(was, g_ram, sizeof was) && !raises(d) && !g_log[0] && aw_engine_open_sessions(d->engine) == 0, "VTR-07 %s %s: a late notify was served: %s", args, w, g_log);
        status(15);
        notify(0); notify(1);
        CHECK(!memcmp(was, g_ram, sizeof was) && !raises(d) && !g_log[0], "VTR-07 %s %s: DRIVER_OK brought the old queues back: %s", args, w, g_log);
        for (unsigned q = 0; q < 2; q++) {
            reg(0x16, 2, q);
            CHECK(!rreg(0x1c, 2) && !rreg(0x20, 8) && !rreg(0x28, 8) && !rreg(0x30, 8) && rreg(0x1a, 2) == 0xffff && rreg(0x10, 2) == 0xffff,
                  "VTR-07 %s %s: queue %u's registers", args, w, q);
        }
        /* DRIVER_OK and vectors, but no queue: a message waits without an error line, and a notify raises nothing */
        for (unsigned q = 0; q < 2; q++) { reg(0x16, 2, q); reg(0x1a, 2, q); }
        CHECK(open_one(d, 8) == AW_NOERR && d->pend_count == 1, "VTR-08 %s %s: it waits", args, w);
        notify(0); notify(1);
        CHECK(d->pend_count == 1 && !raises(d) && !g_log[0], "VTR-08 %s %s: a queue that is not enabled was served: %d interrupts, %s", args, w, raises(d), g_log);
        CHECK(!pvg_intx_set_mask(&d->line.intx, false), "VTR-07 %s %s: the line comes up again for the old driver's interrupt", args, w);
    }
    status(0);
}

static int32_t start_dec(vt_dev *d, unsigned i)      /* the dsta of session i */
{
    static const uint8_t avcc[7] = { 0x01, 0x42, 0x00, 0x1e, 0xff, 0xe1, 0x00 };
    uint8_t fds[160], m[512], u[16] = { 0xe0, (uint8_t)i, (uint8_t)(i >> 8), 1 };
    aw_builder b;
    aw_builder_init(&b, m, sizeof m);
    aw_build_header(&b, AW_MSG_DSTA, AW_FLAG_GUEST_REQ, u, 5000 + i);
    aw_put_bytes(&b, AW_KEY_FDS, AW_VT_FDS, fds, aw_imgdesc_build(fds, sizeof fds, AW_4CC('a','v','c','1'), 640, 480, AW_4CC('a','v','c','C'), avcc, sizeof avcc));
    pthread_mutex_lock(&d->m);
    const int32_t st = aw_engine_deliver(d->engine, m, aw_build_finalize(&b));
    pthread_mutex_unlock(&d->m);
    return st;
}
/* the i-th message that waits: its type, or the bare rels box */
static uint32_t type_of(const vt_dev *d, unsigned i)
{
    const unsigned k = (d->pend_head + i) % VT_PENDING_MAX;
    aw_msg_view v;
    if (aw_get_be32(d->pending[k].buf + 4) == AW_ATOM_RELS) return AW_ATOM_RELS;
    return aw_parse(d->pending[k].buf, d->pending[k].len, &v) == AW_PARSE_OK ? v.type : 0;
}

static void full_ring(vt_dev *d, const char *args)
{
    unsigned n = 0, bad = 0;
    aw_msg_view v;
    status(0); set_queues(); status(15);
    for (; n < 2 * VT_PENDING_MAX; n++) {        /* no receiver: each request leaves one message */
        const uint16_t u = used(0);
        const int32_t *st = send_open(n);
        notify(0);
        if (used(0) == u) { CHECK(*st == 0x5a5a5a5a, "VTR-06 %s: an untaken request got status %d", args, *st); break; }
        bad += *st != AW_NOERR;
    }
    CHECK(!bad && n == VT_PENDING_MAX - AW_MSG_OWES + 1 && d->pend_count == n && aw_engine_open_sessions(d->engine) == 1024, "VTR-06 %s: %u requests taken, %u messages wait, %u refused", args, n, d->pend_count, bad);
    CHECK(strstr(g_log, "q0 waits: the guest has not taken 8174 messages, up to 0 more follow (1 times") && !strstr(g_log, "DROPPED"), "VTR-06 %s: %s", args, g_log);
    notify(0); notify(1);
    CHECK(used(0) == n && d->pend_count == n && !strstr(g_log, "(2 times"), "VTR-06 %s: a notify alone changes nothing: %s", args, g_log);
    for (unsigned i = 0; i <= n; i++) {          /* the guest takes them: the first makes room for the request */
        post_receiver(); notify(1);
        bad += used(1) != i + 1 || aw_parse(g_ram + R_Q + R_BUF, aw_get_be32(g_ram + R_Q + R_BUF), &v) != AW_PARSE_OK || v.reply_id != 100 + i;
        if (!i) CHECK(used(0) == n + 1 && d->pend_count == n && !d->q0_waits, "VTR-06 %s: one taken: the request follows (%u, %u)", args, used(0), d->pend_count);
    }
    CHECK(!bad && d->pend_count == 0 && d->pend_head == 0 && d->pend_dropped == 0, "VTR-06 %s: %u of %u replies missing or out of order", args, bad, n + 1);
    status(0);
}

static int32_t give(vt_dev *d, uint32_t type, uint32_t flags, uint64_t id)      /* session 1: a dfrm, or the Dbuf reply */
{
    static const uint8_t au[8] = { 0, 0, 0, 4, 0x65, 1, 2, 3 };
    uint8_t m[512], sbf[256], u[16] = { 0xe0, 1, 0, 1 }, buffer[16] = { 0xb0 };
    uint64_t ids[AW_SUBS_IDS] = { 0x7700 };
    aw_builder b;
    size_t at = type == AW_MSG_DBUF ? aw_subs_write(m, sizeof m, ids) : 0;
    aw_builder_init(&b, m + at, sizeof m - at);
    aw_build_header(&b, type, flags, u, id);
    if (type == AW_MSG_DBUF) aw_put_uui(&b, AW_KEY_UUI, buffer);
    else aw_put_bytes(&b, AW_KEY_SBF, AW_VT_SBF, sbf, aw_sbuf_write(sbf, sizeof sbf, NULL, au, sizeof au));
    at += aw_build_finalize(&b);
    pthread_mutex_lock(&d->m);
    const int32_t st = aw_engine_deliver(d->engine, m, at);
    pthread_mutex_unlock(&d->m);
    return st;
}
static void owed_room(vt_dev *d, const char *args)
{
    static const uint32_t want[] = { AW_MSG_DEMT, AW_ATOM_RELS, AW_MSG_DFRM, AW_MSG_DBUF };
    for (unsigned over = 0; over < 2; over++) {
        status(0); set_queues(); status(15);
        CHECK(open_one(d, 1) == AW_NOERR && start_dec(d, 1) == AW_NOERR, "VTR-09 %s: started", args);
        __atomic_store_n(&g_hold, 1, __ATOMIC_RELEASE);
        /* a synchronous picture lands, and the guest gives it up: the next dfrm is held, and will send rels, a reply, Dbuf */
        CHECK(give(d, AW_MSG_DFRM, AW_FLAG_GUEST_REQ, 901) == AW_NOERR && give(d, AW_MSG_DBUF, AW_FLAG_GUEST_REPLY, 100) == AW_NOERR && give(d, AW_MSG_DFRM, AW_FLAG_GUEST_REQ, 902) == AW_NOERR, "VTR-09 %s: held", args);
        pthread_mutex_lock(&d->m);
        const unsigned owed = aw_engine_owes(d->engine);
        const unsigned at = VT_PENDING_MAX - AW_MSG_OWES - owed + over;
        uint8_t m[48] = { 0 };
        while (d->pend_count < at) vt_emit(d, m, sizeof m);
        pthread_mutex_unlock(&d->m);
        CHECK(owed >= 4, "VTR-09 %s: the landing and the held dfrm owe %u", args, owed);
        const int32_t *st = send_open(2);
        notify(0);
        CHECK(used(0) == !over && (*st == AW_NOERR) == !over, "VTR-09 %s: %u wait, %u owed: the request is%s taken", args, at, owed, over ? " not" : "");
        __atomic_store_n(&g_hold, 0, __ATOMIC_RELEASE);
        for (int t = 0; t < 5000; t++) {         /* no notify from here on */
            pthread_mutex_lock(&d->m);
            const int done = !aw_engine_jobs(d->engine) && used(0) == 1;
            pthread_mutex_unlock(&d->m);
            if (done) break;
            usleep(1000);
        }
        pthread_mutex_lock(&d->m);
        CHECK(used(0) == 1 && *st == AW_NOERR && d->pend_count == at + 5 && d->pend_dropped == 0 && aw_engine_owes(d->engine) == 0,
              "VTR-09 %s: after the landing (used %u, %u wait, %llu lost)", args, used(0), d->pend_count, (unsigned long long)d->pend_dropped);
        for (unsigned i = 0; i < 4; i++) CHECK(type_of(d, at + !over + i) == want[i], "VTR-09 %s: message %u after the landing", args, i);
        CHECK(type_of(d, over ? at + 4 : at) == AW_MSG_PDEC, "VTR-09 %s: the reply of the request", args);
        pthread_mutex_unlock(&d->m);
    }
    status(0);
}

static void run(const char *args, const char *path, int fresh)   /* fresh: the exchange with a guest */
{
    const qdp_device_ops *ops = qdp_plugin_v1();
    qdp_host_env env = { .size = sizeof env, .host_ops = &g_host };
    void *priv = NULL;
    vfu_ctx_t *ctx = vfu_create_ctx(VFU_TRANS_SOCK, path, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx || ops->setup(ctx, args, &env, &priv) != 0) { CHECK(0, "%s: setup", args); return; }
    vt_dev *d = priv;
    if (fresh) {
        rings(d, priv, ops, args);
        full_ring(d, args);
        if (d->worker_on) owed_room(d, args);
        ops->teardown(priv);
        vfu_destroy_ctx(ctx);
        return;
    }

    status(0);
    CHECK(!g_log[0], "VTR-03 %s: status 0, nothing open: no line: %s", args, g_log);
    status(7);
    open_sessions(d, 3);
    CHECK(aw_engine_open_sessions(d->engine) == 3 && d->pend_count == 3, "%s: 3 open, 3 replies wait (%u)", args, d->pend_count);
    status(15);
    CHECK(aw_engine_open_sessions(d->engine) == 3 && !g_log[0], "VTR-03 %s: status 15 closes nothing", args);
    status(0);
    CHECK(aw_engine_open_sessions(d->engine) == 0 && d->pend_count == 0, "VTR-01 %s: %u open, %u messages", args, aw_engine_open_sessions(d->engine), d->pend_count);
    CHECK(!strcmp(g_log, "device status 0: closed 3 video sessions the guest had left open"), "VTR-01 %s: %s", args, g_log);

    open_sessions(d, 1);
    g_log[0] = 0;
    CHECK(ops->quiesce(priv) == 0 && ops->reset(priv, VFU_RESET_DEVICE) == 0, "VTR-02 %s: reset", args);
    ops->resume(priv);
    CHECK(aw_engine_open_sessions(d->engine) == 0 && d->pend_count == 0 &&
          !strcmp(g_log, "device reset: closed 1 video session the guest had left open"), "VTR-02 %s: %s", args, g_log);
    g_log[0] = 0;
    CHECK(ops->quiesce(priv) == 0 && ops->reset(priv, VFU_RESET_DEVICE) == 0 && !g_log[0], "VTR-03 %s: reset, nothing open: %s", args, g_log);
    ops->resume(priv);

    open_sessions(d, 1024);
    CHECK(!strstr(g_log, "no place") && !strstr(g_log, "DROPPED") && d->pend_count == 1024, "VTR-05 %s: 1024 replies wait, none lost (%u)", args, d->pend_count);
    for (unsigned i = 0, bad = 0; i < d->pend_count; i++) {
        aw_msg_view v; const unsigned k = (d->pend_head + i) % VT_PENDING_MAX;
        bad += aw_parse(d->pending[k].buf, d->pending[k].len, &v) != AW_PARSE_OK || v.reply_id != 100 + i;
        if (i + 1 == d->pend_count) CHECK(!bad, "VTR-05 %s: %u out of order", args, bad);
    }
    {
        uint8_t m[256], u[16] = { 0xef };
        aw_builder b;
        aw_builder_init(&b, m, sizeof m);
        aw_build_header(&b, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, u, 1);
        g_log[0] = 0;
        pthread_mutex_lock(&d->m);
        (void)aw_engine_deliver(d->engine, m, aw_build_finalize(&b));
        CHECK(strstr(g_log, "no place for another decoder: 1024 sessions") != NULL, "VTR-04 %s: %s", args, g_log);
        pthread_mutex_unlock(&d->m);
    }
    ops->teardown(priv);
    vfu_destroy_ctx(ctx);
}

/* VTR-10 */
static const qdp_device_ops *g_ops;
static void vfu_line(vfu_ctx_t *ctx, int level, const char *msg) { (void)ctx; if (level <= LOG_ERR) cap_log(NULL, 0, "libvfio-user error: %s", msg); }
static int client_reset(vfu_ctx_t *ctx, vfu_reset_type_t type)
{
    void *priv = g_dev;
    (void)ctx;
    if (type != VFU_RESET_DEVICE) return 0;
    const int rc = g_ops->quiesce(priv) || g_ops->reset(priv, type);
    g_ops->resume(priv);
    return rc;
}
static int g_stop;
static void *serve(void *arg)
{
    vfu_ctx_t *ctx = arg;
    while (vfu_attach_ctx(ctx) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) usleep(500);
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) if (vfu_run_ctx(ctx) <= 0) usleep(500);
    return NULL;
}
static int msix(const int *fds)          /* two vectors, or none: the client switches MSI-X off */
{
    struct vfio_irq_set s = { .argsz = sizeof s, .index = VFIO_PCI_MSIX_IRQ_INDEX, .count = fds ? 2 : 0,
                              .flags = VFIO_IRQ_SET_ACTION_TRIGGER | (fds ? VFIO_IRQ_SET_DATA_EVENTFD : VFIO_IRQ_SET_DATA_NONE) };
    return xfer(VFIO_USER_DEVICE_SET_IRQS, &s, sizeof s, fds, fds ? 2 : 0, NULL, 0);
}
static void picture(vt_dev *d, uint64_t id, int fd, bool on)     /* a picture that is being decoded; !on: MSI-X goes off meanwhile */
{
    while ((uint16_t)(avail(1)[1] - used(1)) < 8) post_receiver();
    __atomic_store_n(&g_hold, 1, __ATOMIC_RELEASE);
    CHECK(give(d, AW_MSG_DFRM, AW_FLAG_GUEST_REQ, id) == AW_NOERR && give(d, AW_MSG_DBUF, AW_FLAG_GUEST_REPLY, 100) == AW_NOERR, "VTR-10: picture %u", (unsigned)id);
    pthread_mutex_lock(&d->m);
    CHECK(aw_engine_jobs(d->engine) == 1, "VTR-10: it is being decoded");
    pthread_mutex_unlock(&d->m);
    if (!on) CHECK(msix(NULL) == 0, "VTR-10: MSI-X off");
    (void)take(fd);
    const uint16_t u = used(1);
    const int n = g_irqs;
    __atomic_store_n(&g_hold, 0, __ATOMIC_RELEASE);
    for (int t = 0, done = 0; t < 5000 && !done; t++) {
        pthread_mutex_lock(&d->m);
        done = !aw_engine_jobs(d->engine);
        pthread_mutex_unlock(&d->m);
        if (!done) usleep(1000);
    }
    CHECK(used(1) != u, "VTR-10: the finished picture reached the guest's queue");
    CHECK((g_irqs != n) == on, "VTR-10: MSI-X %s: %d interrupts asked for", on ? "on" : "off", g_irqs - n);
}
static void interrupts_off(const char *args, const char *path)
{
    qdp_host_env env = { .size = sizeof env, .host_ops = &g_host };
    const int fds[2] = { eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK) };
    void *priv = NULL;
    pthread_t th;
    g_ops = qdp_plugin_v1();
    vfu_ctx_t *ctx = vfu_create_ctx(VFU_TRANS_SOCK, path, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx || vfu_setup_log(ctx, vfu_line, LOG_ERR) < 0 || g_ops->setup(ctx, args, &env, &priv) != 0 ||
        vfu_setup_device_reset_cb(ctx, client_reset) < 0 || vfu_realize_ctx(ctx) < 0) { CHECK(0, "VTR-10 setup: %s", strerror(errno)); return; }
    vt_dev *d = priv;
    d->regions[0] = (qdp_dma_region){ .iova = RAM, .len = sizeof g_ram, .vaddr = g_ram };
    d->n_regions = 1;
    g_real = ctx;
    pthread_create(&th, NULL, serve, ctx);
    vfu_mini_connect(path);
    CHECK(msix(fds) == 0 && vfu_irq_trigger_index(ctx) == VFU_DEV_MSIX_IRQ, "VTR-10: MSI-X on");
    status(0); set_queues(); status(15);
    CHECK(open_one(d, 1) == AW_NOERR && start_dec(d, 1) == AW_NOERR, "VTR-10: started");
    g_log[0] = 0; (void)take(fds[1]);
    picture(d, 901, fds[1], true);
    CHECK(take(fds[1]) && !g_log[0], "VTR-10: with MSI-X on the picture raises vector 1: %s", g_log);
    picture(d, 902, fds[1], false);
    CHECK(!take(fds[0]) && !take(fds[1]) && !g_log[0], "VTR-10: with MSI-X off a finished picture is no error: %s", g_log);
    g_log[0] = 0;
    const unsigned long long off = d->line.msi_disabled_raises;
    char said[96];
    snprintf(said, sizeof said, "device reset: %llu interrupt%s not raised, the client had switched them off", off, off == 1 ? "" : "s");
    CHECK(xfer(VFIO_USER_DEVICE_RESET, NULL, 0, NULL, 0, NULL, 0) == 0 && !strcmp(g_log, "device reset: closed 1 video session the guest had left open"), "VTR-10: reset: %s", g_log);
    CHECK(off && !strcmp(g_info, said), "VTR-10: the reset says what was not raised: %s", g_info);
    /* the next driver has its interrupts again */
    CHECK(msix(fds) == 0, "VTR-10: MSI-X on again");
    status(0); set_queues(); status(15); g_log[0] = 0;
    post_receiver();
    CHECK(open_one(d, 2) == AW_NOERR && take(fds[1]) == 1 && !g_log[0], "VTR-10: after the reset a reply raises vector 1: %s", g_log);
    status(0);
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    pthread_join(th, NULL);
    g_real = NULL;
    close(sock);
    g_ops->teardown(priv);
    vfu_destroy_ctx(ctx);
    close(fds[0]); close(fds[1]);
}

int main(void)
{
    char dir[] = "/tmp/vt-reset-XXXXXX", path[64];
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    snprintf(path, sizeof path, "%s/s", dir);
    for (int fresh = 0; fresh < 2; fresh++) {
        run("force_h264=1,render_node=/nonexistent,worker=1", path, fresh);
        run("force_h264=1,render_node=/nonexistent,worker=0", path, fresh);
    }
    unlink(path);
    interrupts_off("force_h264=1,render_node=/nonexistent,worker=1", path);
    unlink(path); rmdir(dir);
    if (g_fail) { printf("FAILED: %d of %d checks\n", g_fail, g_checks); return 1; }
    printf("OK: %d checks of the reset passed\n", g_checks);
    return 0;
}
