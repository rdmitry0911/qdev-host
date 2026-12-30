/* KMS-ZC-FLIP-01 host fetch and completion boundary contract.
 *
 * The actual qdev-host.c is compiled below with only its executable main
 * renamed. The plugin and KMS are controlled doubles. The plugin double
 * explicitly implements a last-two-fetches promise; this is a TEST
 * PRECONDITION, not a claim about old QDP plugins (qdp.h:209-223).
 * KMS completion is modeled by invoking a callback only if production host
 * registered one. No DRM device, QEMU, plugin DSO, GPU or guest is used.
 *
 * Oracle: DRM_MODE_PAGE_FLIP_EVENT keeps the old FB until its vblank event;
 * fetching a third slot before that event can release the scanned one. A
 * `frame_ready` callback names the latest presented frame (qdp.h:77-82), and
 * qdev-host coalesces its damage (`host_frame_ready`). If the only producer
 * wake has already been drained, completion must itself arrange a refetch;
 * otherwise a final frame can remain undisplayed forever.
 */
#define _GNU_SOURCE
#define main qdev_host_unused_main
#include "qdev-host.c"
#undef main

#include <sys/stat.h>

struct FakeKms {
    bool zc, pending, refused, refuse_next;
    uint32_t scanned, target;
    unsigned scanouts, flips_while_busy;
    void (*ready)(void *);
    void *ready_data;
};
static struct FakeKms fake;
static int scan_fd, get_count, cursor_count;
static uint32_t producer_front;
static int producer_held = -1, producer_prev = -1;
static unsigned sink_scanouts, sink_flips, sink_updates;
static int update_x, update_y, update_w, update_h;
static unsigned checks, failures;

static void check_contract(bool ok, const char *description)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", description);
    fflush(stdout); checks++; failures += !ok;
}
static bool test_get_scanout(void *context, qdp_scanout *out)
{
    (void)context; get_count++;
    producer_prev = producer_held;
    producer_held = (int)producer_front;
    *out = (qdp_scanout){ .enabled = true, .fd = scan_fd, .offset = producer_front * 4096,
                          .width = 8, .height = 8, .stride = 32, .pixman_format = 0x20020888u };
    return true;
}
static bool test_get_cursor(void *context, qdp_cursor *out)
{
    (void)context; (void)out; cursor_count++; return false;
}
static const qdp_device_ops test_plugin = {
    .abi_version = 4, .name = "scanout-test", .version = "test",
    .get_scanout = test_get_scanout, .flags = QDP_F_PLUGIN_DAMAGE,
    .get_cursor = test_get_cursor,
};
static void observe_scanout(sink_t *s) { (void)s; sink_scanouts++; }
static void observe_flip(sink_t *s) { (void)s; sink_flips++; }
static void observe_update(sink_t *s, int x, int y, int w, int h)
{
    (void)s; sink_updates++; update_x=x; update_y=y; update_w=w; update_h=h;
}
static sink_t observer = { "observer", observe_scanout, observe_update, NULL, observe_flip };
static sink_t test_kms_sink = { "kms", kms_sink_scanout, kms_sink_update, NULL, kms_sink_flip };

/* The following methods are a KMS boundary double, not a second version of
 * the host dispatch logic. No completion callback exists on baseline 6ecf.
 * A future sink/host integration may register the callback using this test
 * seam or adapt this fixture to its equivalent externally observable event. */
bool kms_zero_copy(kms_t *k) { (void)k; return fake.zc; }
bool kms_scanout(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride,
                 bool enabled, int memfd, uint32_t offset)
{
    (void)k; (void)pix; (void)w; (void)h; (void)stride; (void)memfd;
    fake.scanouts++;
    if (!enabled) return false;
    if (fake.scanouts == 1) { fake.scanned = offset; return false; }
    if (!fake.zc) { fake.scanned = offset; return false; }
    if (fake.pending || fake.refused) { fake.flips_while_busy++; return true; }
    if (fake.refuse_next) { fake.refuse_next = false; fake.refused = true; return true; }
    fake.target = offset; fake.pending = true;
    return true;
}
/* L118 KMS-OWNER-FRAME-IOCTLS R2 (kms-sink.h): the snapshot form of the same call, and the source re-point (no pixels
 * are read by this double) */
bool kms_scanout_snapshot(kms_t *k, struct _GBytes *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                          int memfd, uint32_t offset)
{ return kms_scanout(k, pix ? g_bytes_get_data(pix, NULL) : NULL, w, h, stride, enabled, memfd, offset); }
void kms_set_source(kms_t *k, const uint8_t *pix, uint32_t stride) { (void)k; (void)pix; (void)stride; }
void kms_update(kms_t *k, const uint8_t *p, uint32_t st, int x, int y, int w, int h)
{ (void)k; (void)p; (void)st; (void)x; (void)y; (void)w; (void)h; }
/* L118 KMS-OWNER-FRAME-IOCTLS R4 (kms-sink.h): this double never models a zero-copy exit that turned the CRTC off, so
 * no update owes the copied mode set and the resume transition is unreachable here.  The real resume path (SETCRTC on
 * a KX_SCANOUT thread) is kms-zc-scale-host-test's SH-17/17b, against the real sink; this is not that evidence. */
bool kms_update_owes_mode(const kms_t *k) { (void)k; return false; }
void kms_update_snapshot(kms_t *k, struct _GBytes *pix, uint32_t stride)
{
    (void)k; (void)pix; (void)stride;
    fprintf(stderr, "kms-host-fetch-contract double: kms_update_snapshot reached, but kms_update_owes_mode is false "
            "here: unreachable test-double operation\n");
    abort();
}
/* L118 D-KMS-OWNER-FRAME-IOCTLS residual (a) (kms-sink.h): this double has no zero-copy flip refusals, so nothing is
 * ever escalated: the hook is recorded nowhere, nothing is owed, and the escalation's worker call is unreachable here.
 * The real path is kms-zc-scale-host-test's SH-18/18b/18c against the real sink; this is not that evidence. */
void kms_set_escalate(kms_t *k, void (*ask)(void *), void *ctx) { (void)k; (void)ask; (void)ctx; }
bool kms_escalation_owed(const kms_t *k) { (void)k; return false; }
void kms_escalate_snapshot(kms_t *k, struct _GBytes *pix, uint32_t stride)
{
    (void)k; (void)pix; (void)stride;
    fprintf(stderr, "kms-host-fetch-contract double: kms_escalate_snapshot reached, but kms_escalation_owed is false "
            "here: unreachable test-double operation\n");
    abort();
}
void kms_cursor(kms_t *k, const uint32_t *p, uint32_t w, uint32_t h, uint32_t hx, uint32_t hy,
                bool d, bool v, int32_t x, int32_t y)
{ (void)k; (void)p; (void)w; (void)h; (void)hx; (void)hy; (void)d; (void)v; (void)x; (void)y; }
bool kms_dump_front(kms_t *k, const char *path) { (void)k; (void)path; errno=ENODATA; return false; }
/* Proposed adapter only: baseline never calls it. It deliberately does not
 * synthesize a wake if production host has not registered a callback. */
/* L19 adaptation: the seam carries the production name kms_set_fetch_ready (kms-sink.h); the double is unchanged */
void kms_set_fetch_ready(kms_t *k, void (*ready)(void *), void *context)
{ (void)k; fake.ready=ready; fake.ready_data=context; }
/* PANEL-HANDOVER-01 (kms-sink.h): this fixture's sink is always the panel's owner; the panel verbs are not exercised here
 * (tools/panel-handover-test.c is their host-level test) */
bool kms_is_owner(kms_t *k) { (void)k; return true; }
int kms_take(kms_t *k) { (void)k; return 0; }
int kms_release(kms_t *k) { (void)k; return -ENOTSUP; }
const char *kms_release_failed(const kms_t *k) { (void)k; return NULL; }
void kms_set_before_drop(kms_t *k, void (*hook)(void *), void *ctx) { (void)k; (void)hook; (void)ctx; }
/* L118 U5: qdev-host.c's "panel lease" links this; the fetch contract never leases */
int kms_lease(kms_t *k, const char *name, kms_lease_info_t *info) { (void)k; (void)name; (void)info; return -ENOTSUP; }
/* L124 D-U6B-ORPHAN-TERMINAL: qdev-host.c's grant record and orphan terminal link these; never leased here */
bool kms_lease_recorded(const kms_t *k, uint32_t lessee, uint64_t gen) { (void)k; (void)lessee; (void)gen; return false; }
int kms_lease_held(kms_t *k, uint32_t lessee, uint64_t gen) { (void)k; (void)lessee; (void)gen; return 0; }
void kms_lease_reconcile(kms_t *k) { (void)k; }   /* R4: the orphan terminal's owed off (never owed here) */
bool kms_blank(kms_t *k) { (void)k; return false; }
bool kms_sleep(kms_t *k) { (void)k; return true; }
bool kms_mode(kms_t *k, uint32_t *w, uint32_t *h, uint32_t *hz) { (void)k; (void)w; (void)h; (void)hz; return false; }
const char *kms_connector_name(kms_t *k) { (void)k; return "test"; }
/* L118 D-KMS-OWNER-FRAME-IOCTLS: a guest scanout change runs on the transition thread with the sink held (KX_SCANOUT);
 * this double has no loop sources to hold.  kx_settle: the main loop's part (kx_done) right after the dispatch, so
 * the cases observe its outcome as before */
void kms_hold(kms_t *k) { (void)k; }
void kms_unhold(kms_t *k) { (void)k; }
/* L124 D-KMS-OPEN-BEFORE-VFU: qdev-host.c's KX_PROBE (kx_thread) and its failed-probe degrade (panel_probe_finish) link
 * these; this fixture's sink is open from the start and never probed or closed */
int kms_probe(kms_t *k) { (void)k; return 0; }
const char *kms_probe_failed(kms_t *k) { (void)k; return NULL; }
const struct panel_list *kms_panel_list(kms_t *k) { (void)k; return NULL; }   /* L130: no panel list here */
void kms_close(kms_t *k) { (void)k; }
/* R8: kx_begin(KX_PROBE) and kx_done set and clear the probe's master-settled hook (never probed here) */
void kms_set_probe_settled(kms_t *k, void (*hook)(void *), void *ctx) { (void)k; (void)hook; (void)ctx; }
static void kx_settle(void)
{
    for (int i = 0; i < 2000 && kx.kind != KX_NONE; i++) { g_main_context_iteration(NULL, FALSE); usleep(1000); }
    if (kx.kind != KX_NONE) { fprintf(stderr, "invalid test: a transition did not end\n"); exit(2); }
}
static void test_complete_flip(void)
{
    if (!fake.pending) { fprintf(stderr, "invalid test: no pending flip\n"); exit(2); }
    fake.scanned = fake.target; fake.pending = false;
    if (fake.ready) fake.ready(fake.ready_data);
    for (unsigned i=0; i<128 && g_main_context_pending(NULL); ++i)
        g_main_context_iteration(NULL, FALSE);
}
static void write_frame(uint32_t slot, unsigned value)
{
    unsigned char bytes[256]; memset(bytes, (int)value, sizeof(bytes));
    if (pwrite(scan_fd, bytes, sizeof(bytes), (off_t)slot * 4096) != sizeof(bytes)) {
        perror("pwrite frame"); exit(2);
    }
    producer_front = slot;
}
static void announce(uint64_t seq, unsigned x, unsigned y, unsigned w, unsigned h)
{
    qdp_frame_info f = { .seq=seq, .x=x, .y=y, .w=w, .h=h };
    host_frame_ready(NULL, &f);
}
static void run_wake(void) { wake_cb(wake_fd, G_IO_IN, NULL); kx_settle(); }
static void fixture_init(bool with_kms, bool zc, bool plugin_damage)
{
    memset(&disp, 0, sizeof(disp)); memset(&hs, 0, sizeof(hs)); memset(&hstat, 0, sizeof(hstat));
    memset(&fake, 0, sizeof(fake)); memset(&v2, 0, sizeof(v2));
    get_count=cursor_count=producer_front=sink_scanouts=sink_flips=sink_updates=0;
    producer_held=producer_prev=-1; update_x=update_y=update_w=update_h=0;
    scan_fd = memfd_create("host-fetch-contract", MFD_CLOEXEC);
    if (scan_fd < 0 || ftruncate(scan_fd, 4 * 4096) < 0) { perror("memfd"); exit(2); }
    wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd < 0) { perror("eventfd"); exit(2); }
    fake.zc=zc; kms=with_kms ? (kms_t *)&fake : NULL;
    ops=&test_plugin; priv=NULL; abi=4; v2.get_cursor=test_get_cursor;
    v2.flags=plugin_damage ? QDP_F_PLUGIN_DAMAGE : 0;
    opt.idle_fps=0; opt.fps=30; listeners=g_ptr_array_new();
    disp.sinks=g_ptr_array_new(); g_ptr_array_add(disp.sinks, &observer);
    if (with_kms) g_ptr_array_add(disp.sinks, &test_kms_sink);
    write_frame(0, 0x10); disp_initial(); kx_settle();
}
static void fixture_finish(void)
{
    disp_unmap(); g_ptr_array_free(disp.sinks, TRUE); g_ptr_array_free(listeners, TRUE);
    close(wake_fd); close(scan_fd); wake_fd=-1; kms=NULL;
}
static void test_pending_damage(void)
{
    fixture_init(true, true, true);
    check_contract(get_count==1 && producer_held==0 && fake.scanned==0 && sink_scanouts==1,
                   "H-01 initial fetch and non-KMS sink execute without a pending flip");
    write_frame(1, 0x21); announce(11, 0, 0, 1, 1); run_wake();
    check_contract(get_count==2 && fake.pending && fake.scanned==0 && producer_prev==0 && producer_held==1,
                   "H-02 second fetch starts flip and preserves the scanned slot");
    write_frame(2, 0x32); announce(12, 1, 1, 2, 2);
    announce(13, 4, 3, 2, 3); host_cursor_changed(NULL); run_wake();
    bool deferred = get_count==2 && producer_prev==0 && producer_held==1 && !fake.flips_while_busy && disp.seq==11;
    check_contract(deferred,
                   "H-03 pending flip defers further get_scanout and retains both fetched slots");
    check_contract(cursor_count==1, "H-04 cursor callback still runs while frame fetch is deferred");
    int before=get_count;
    test_complete_flip();
    check_contract(fake.scanned==4096 && get_count==before+1 && producer_held==2,
                   "H-05 completion refetches the final deferred frame without another producer event");
    check_contract(deferred && disp.seq==13 && update_x<=1 && update_y<=1 &&
                   update_x+update_w>=6 && update_y+update_h>=6 && update_x+update_w<=8 && update_y+update_h<=8,
                   "H-06 completion delivers latest sequence and covers coalesced damage to non-KMS sink");
    fixture_finish();
}
static void test_pending_poll(void)
{
    fixture_init(true, true, false);
    check_contract(get_count==1, "P-01 polling plugin initial fetch succeeds");
    write_frame(1, 0x41); disp_tick(NULL);
    check_contract(get_count==2 && fake.pending, "P-02 polling fetch starts a zero-copy flip");
    write_frame(2, 0x42); disp_tick(NULL);
    bool deferred = get_count==2 && !fake.flips_while_busy;
    check_contract(deferred,
                   "P-03 polling path also defers fetch while flip is pending");
    test_complete_flip();
    disp_tick(NULL); /* the next existing polling timer callback */
    check_contract(deferred && get_count>=3 && producer_held==2,
                   "P-04 latest polling frame is available after completion and next timer tick");
    fixture_finish();
}
static void test_refusal(void)
{
    fixture_init(true, true, true);
    fake.refuse_next=true;
    write_frame(1, 0x51); announce(21, 0, 0, 0, 0); run_wake();
    check_contract(get_count==2 && fake.refused && fake.scanned==0,
                   "R-01 flip refusal leaves previous slot scanned");
    write_frame(2, 0x52); announce(22, 0, 0, 0, 0); run_wake();
    bool deferred = get_count==2 && producer_prev==0 && producer_held==1 && !fake.flips_while_busy;
    check_contract(deferred,
                   "R-02 unresolved refusal defers fetch and preserves the scanned slot");
    /* Controlled KMS boundary: the held target is retried and accepted. This
     * demonstrates the needed host response to recovery, not that any real
     * DRM driver or current production KMS performs a retry. */
    fake.refused=false; fake.pending=true; fake.target=4096;
    test_complete_flip();
    check_contract(deferred && get_count==3 && producer_held==2 && disp.seq==22,
                   "R-03 accepted retry completion replays the final deferred frame");
    fixture_finish();
}
static void test_controls(bool with_kms)
{
    fixture_init(with_kms, false, true);
    write_frame(1, 0x61); announce(31, 0, 0, 1, 1); run_wake();
    write_frame(2, 0x62); announce(32, 1, 1, 1, 1); run_wake();
    check_contract(get_count==3 && disp.seq==32 && sink_updates>=3 && producer_held==2,
                   with_kms ? "C-01 copied KMS path retains immediate fetch and sink updates"
                            : "C-02 non-KMS path retains immediate fetch and sink updates");
    fixture_finish();
}
int main(void)
{
    test_pending_damage(); test_pending_poll(); test_refusal(); test_controls(true); test_controls(false);
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
