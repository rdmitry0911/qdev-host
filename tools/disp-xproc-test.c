/* disp-xproc-test - L118 D-U6B-XPROC-TEST: the production slot producer against the production slot receiver, across
 * processes.
 *
 * Producer: the production qdev-host binary, a separate process, with plugins/slot-test/slot-test.so (a minimal qdp
 * ABI v5 test plugin: one slot, port 1, 4 buffers under the RETAIN2 rule of plugins/uniq-vgpu, driven over a FIFO,
 * logging every fetch and write) and --display-slot-p2p DIR: its slot export (U6b-1 R5, qdev-host.c slot_*) serves
 * DIR/display1.sock.  Receiver: the production disp-frames.c (U6b-2 R5, qdev-disp's receiver) in this process, on the
 * production kms-sink.c opened by kms_open_lessee.  Scope (coordinator 2026-12-08, accepted limit (a)): the DRM device
 * under the receiver's sink is the kms-lessee double of tools/kms-lessee-test.c (no DRM device may be used here: the
 * local card is the wedged AMD iGPU); flip completions are delivered by the test (settle()).  No GPU, guest or panel:
 * not E2E evidence.
 *
 * Oracle (not derived from qdev-host.c or disp-frames.c): the custody contract as agreed for U6b (apple-virgl
 * analysis/20261208-L118-U6B-R4-NONBLOCKING-CUSTODY-DESIGN.md; disp-frames.h): the producer keeps every slot it sent
 * to a SlotCustody1 listener unwritten until FetchReady names its generation, sent only from the sink's terminal (the
 * slot on screen with nothing in flight, or a later flip completed); a listener connection's close releases nothing
 * unless Off(its last generation) came first; the receiver sends Off only once its sink shows nothing of that
 * registration (an acknowledged off), never after a refused off.  With RETAIN2 the plugin writes none of front, held,
 * prev, so a fetch is what lets it reuse a buffer: "no fetch" is the producer's hold, observable in the plugin's log.
 *
 *   XP-01 ScanoutMap -> sink terminal -> FetchReady -> fetch: the receiver registers (Unix.Map, SlotCustody1) and scans
 *         slot A zero-copy; frame B is fetched and its flip is pending; frames C, D, E meanwhile are not fetched (the
 *         producer holds) and no write touches the scanned or pending buffer; once the flip completes (FetchReady),
 *         exactly one fetch follows, of the newest frame E, and E goes on screen
 *   XP-02 orderly close: dframes_free with the off acknowledged: the producer's listener is gone, no orphan is
 *         reported, and the next frame is fetched (progress)
 *   XP-03 refused off: a second receiver registers and shows the current frame; dframes_free with the CRTC off refused,
 *         then the caller's kms_close: the producer reports the close as not acknowledged off and holds the slot - the
 *         frames after it are not fetched and no write touches the buffer that was on screen
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define KCT_DEVICE_MEMORY 1
#define KL_LIB 1
#include "kms-lessee-test.c"
#include <gio/gio.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "disp-frames.h"

#define SPACING 65536u                     /* plugins/slot-test/slot-test.c SLOT_SPACING */

static char dir[] = "/tmp/disp-xproc-XXXXXX";
static char sock[300], fifo[300], plog[300], hlog[300], devsock[300];
static int cmd_fd = -1;
static pid_t host = -1;

static double now_ms(void) { return g_get_monotonic_time() / 1000.0; }
static bool run_until(bool (*cond)(void), double ms)
{
    for (double t0 = now_ms(); !cond(); ) {
        if (now_ms() - t0 > ms) return false;
        g_main_context_iteration(NULL, FALSE);
        g_usleep(1000);
    }
    return true;
}
static void run_for(double ms) { for (double t0 = now_ms(); now_ms() - t0 < ms;) { g_main_context_iteration(NULL, FALSE); g_usleep(1000); } }

/* ------------------------------------------------------------------ the plugin's and the host's logs */
static char *slurp(const char *p) { char *s = NULL; if (!g_file_get_contents(p, &s, NULL, NULL)) s = g_strdup(""); return s; }
static int fetches(void) { g_autofree char *s = slurp(plog); return count_of(s, "fetch buf="); }
static int writes(void) { g_autofree char *s = slurp(plog); return count_of(s, "write buf="); }
/* the n-th "fetch"/"write" line (0-based), its buf and seq; false if absent */
static bool nth(const char *kind, int n, int *buf, unsigned long long *seq)
{
    g_autofree char *s = slurp(plog);
    g_autofree char *key = g_strdup_printf("%s buf=", kind);
    const char *q = s;
    for (int i = 0; (q = strstr(q, key)); q++, i++)
        if (i == n) return sscanf(q + strlen(key), "%d seq=%llu", buf, seq) == 2;
    return false;
}
static bool host_has(const char *needle) { g_autofree char *s = slurp(hlog); return strstr(s, needle) != NULL; }
static int host_count(const char *needle) { g_autofree char *s = slurp(hlog); return count_of(s, needle); }

static void produce(void)
{
    if (write(cmd_fd, "produce\n", 8) != 8) perror("fifo");
}
static int want_fetches, want_writes;
static bool fetched(void) { return fetches() >= want_fetches; }
static bool written(void) { return writes() >= want_writes; }
static bool produce_wait(void)          /* one frame written by the plugin */
{
    want_writes = writes() + 1;
    produce();
    return run_until(written, 2000);
}

/* which memfd buffer the scanned zero-copy fb imports (kms-lessee-test.c's model), -1 none */
static int scanned_buf(void)
{
    if (T.scan_fb < 2000 || T.scan_fb >= 3000) return -1;
    for (int g = L.ngem - 1; g >= 0; g--) if (L.gem[g].handle == T.scan_fb - 2000) return (int)(L.gem[g].off / SPACING);
    return -1;
}
static int want_scan;
static bool scanning(void) { return scanned_buf() == want_scan; }
static dframes_t *reg_f;
static bool reg_done(void) { return dframes_registered(reg_f); }
static const char *host_want;
static bool host_said(void) { return host_has(host_want); }
static bool wait_host(const char *needle, double ms) { host_want = needle; return run_until(host_said, ms); }

static void host_stop(void)
{
    if (host <= 0) return;
    kill(host, SIGTERM);
    int st;
    for (int i = 0; i < 300 && waitpid(host, &st, WNOHANG) != host; i++) g_usleep(10000);
    if (waitpid(host, &st, WNOHANG) == 0) { kill(host, SIGKILL); waitpid(host, &st, 0); }
    host = -1;
}
static void cleanup(void)
{
    host_stop();
    if (cmd_fd >= 0) close(cmd_fd);
    const char *f[] = { sock, fifo, plog, hlog, devsock };
    for (size_t i = 0; i < G_N_ELEMENTS(f); i++) unlink(f[i]);
    rmdir(dir);
}
static void on_alarm(int sig) { (void)sig; if (host > 0) kill(host, SIGKILL); _exit(3); }

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (getenv("DISP_XPROC_CHILD")) { fprintf(stderr, "disp-xproc-test: started as its own child\n"); return 2; }
    const char *qdev = argc > 1 ? argv[1] : "./qdev-host";
    const char *plugin = argc > 2 ? argv[2] : "plugins/slot-test/slot-test.so";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(sock, sizeof(sock), "%s/display1.sock", dir);
    snprintf(fifo, sizeof(fifo), "%s/cmd", dir);
    snprintf(plog, sizeof(plog), "%s/plugin.log", dir);
    snprintf(hlog, sizeof(hlog), "%s/host.log", dir);
    snprintf(devsock, sizeof(devsock), "%s/dev.sock", dir);
    if (mkfifo(fifo, 0600) < 0) { perror("mkfifo"); rmdir(dir); return 2; }
    signal(SIGALRM, on_alarm);
    alarm(90);

    /* the producer: the production qdev-host with the slot test plugin */
    g_autofree char *pargs = g_strdup_printf("fifo=%s,log=%s", fifo, plog);
    fflush(NULL);
    host = fork();
    if (host == 0) {
        setenv("DISP_XPROC_CHILD", "1", 1);
        int fd = open(hlog, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) _exit(126);
        dup2(fd, 1); dup2(fd, 2);
        execl(qdev, qdev, "--plugin", plugin, "--plugin-args", pargs, "--socket", devsock, "--display-slot-p2p", dir,
              "-v", (char *)NULL);
        _exit(127);
    }
    if (host < 0) { perror("fork"); cleanup(); return 2; }
    cmd_fd = open(fifo, O_WRONLY | O_CLOEXEC);   /* the plugin holds it open read-write */
    bool up = false;
    for (double t0 = now_ms(); !(up = access(sock, F_OK) == 0) && now_ms() - t0 < 5000;) g_usleep(10000);
    CHECK(up && cmd_fd >= 0 && host_has("plugin slot-test 0.1 (ABI 5"), "XP-00 fixture: the production qdev-host (pid "
          "%d) with the slot test plugin serves %s (%d)", (int)host, sock, up);
    if (!up) { cleanup(); printf("%d checks, %d failed\n", checks, failures); return 1; }
    kms_t *k = kl_open(true);
    CHECK(k != NULL, "XP-00 fixture: the receiver's lessee sink on the DRM double (%s)", k ? "opened" : strerror(errno));
    if (!k) { cleanup(); printf("%d checks, %d failed\n", checks, failures); return 1; }

    /* XP-01 */
    dframes_t *f = dframes_new(sock, k, "xproc");
    reg_f = f;
    bool reg = run_until(reg_done, 5000);
    want_scan = 0;
    bool a_on = run_until(scanning, 3000);
    bool custody = wait_host("slot 1 listener registered (Unix.Map: yes, SlotCustody1: yes)", 2000);
    run_for(200);                          /* A's terminal (nothing in flight): FetchReady(1) reaches the producer */
    int f0 = fetches();
    bool pb = produce_wait();              /* B: fetched (A released), its flip left pending */
    want_fetches = f0 + 1;
    bool fb = run_until(fetched, 2000);
    int bbuf = -1; unsigned long long bseq = 0;
    nth("fetch", f0, &bbuf, &bseq);
    run_for(200);                          /* B's ScanoutMap reaches the receiver: a page flip, not yet completed */
    bool b_pending = scanned_buf() == 0;
    CHECK(reg && a_on && custody && pb && fb && bbuf > 0 && b_pending, "XP-01 setup: registered with SlotCustody1 (%d, "
          "%d), slot A (buffer 0) scanned zero-copy (%d); frame B fetched (buffer %d, seq %llu), its flip pending (still "
          "scanning %d)", reg, custody, a_on, bbuf, bseq, scanned_buf());
    const int w0 = writes(), fh = fetches();
    bool pc = produce_wait(), pd = produce_wait(), pe = produce_wait();
    run_for(500);                          /* the producer had every chance to fetch */
    int fh2 = fetches();
    bool clean = true;
    for (int i = w0; i < writes(); i++) {
        int b; unsigned long long s;
        if (nth("write", i, &b, &s) && (b == 0 || b == bbuf)) clean = false;
    }
    CHECK(pc && pd && pe && fh2 == fh && clean, "XP-01 while B's flip is pending: frames C, D, E written, none fetched "
          "(fetches %d -> %d), no write into the scanned buffer 0 or the pending buffer %d (%d)", fh, fh2, bbuf, clean);
    int ewbuf = -1; unsigned long long eseq = 0;
    nth("write", writes() - 1, &ewbuf, &eseq);
    settle(k);                             /* B's flip completes: the sink's terminal -> FetchReady(2) */
    want_fetches = fh + 1;
    bool fe = run_until(fetched, 2000);
    run_for(300);
    int febuf = -1; unsigned long long feseq = 0;
    nth("fetch", fh, &febuf, &feseq);
    settle(k);
    want_scan = febuf;
    bool e_on = run_until(scanning, 2000);
    CHECK(fe && fetches() == fh + 1 && febuf == ewbuf && feseq == eseq && e_on, "XP-01 B on screen (FetchReady): "
          "exactly one fetch followed (%d -> %d), of the newest frame E (buffer %d seq %llu; E was buffer %d seq %llu), "
          "and E is scanned (%d)", fh, fetches(), febuf, feseq, ewbuf, eseq, e_on);

    /* XP-02 */
    const int gone0 = host_count("slot 1 listener gone"), orph0 = host_count("not acknowledged off");
    dframes_free(f);
    bool gone = wait_host("slot 1 listener gone", 2000) && host_count("slot 1 listener gone") == gone0 + 1;
    run_for(200);
    const int f2 = fetches();
    bool pf = produce_wait();
    want_fetches = f2 + 1;
    bool ff = run_until(fetched, 2000);
    CHECK(gone && host_count("not acknowledged off") == orph0 && pf && ff, "XP-02 dframes_free with the off acknowledged: "
          "the producer's listener gone (%d), no orphan reported (%d), and the next frame fetched (%d -> %d)", gone,
          host_count("not acknowledged off") - orph0, f2, fetches());

    /* XP-03 */
    dframes_t *g = dframes_new(sock, k, "xproc-held");
    reg_f = g;
    bool reg3 = run_until(reg_done, 5000);
    int fbuf = -1; unsigned long long fseq = 0;
    nth("fetch", fetches() - 1, &fbuf, &fseq);
    want_scan = fbuf;
    bool f_on = run_until(scanning, 3000);
    settle(k);
    run_for(200);
    T.crtc_off_errno = EACCES;
    const int orph3 = host_count("not acknowledged off");
    dframes_free(g);
    kl_done(k);                            /* the caller's kms_close: its off refused, imports and fbs removed */
    T.crtc_off_errno = 0;
    run_for(300);                          /* the receiver closes its connections from the loop after the close */
    bool orphan = wait_host("not acknowledged off", 2000) && host_count("not acknowledged off") == orph3 + 1;
    const int f3 = fetches(), w3 = writes();
    bool pg = produce_wait(), ph = produce_wait();
    run_for(1000);
    bool clean3 = true;
    for (int i = w3; i < writes(); i++) {
        int b; unsigned long long s;
        if (nth("write", i, &b, &s) && b == fbuf) clean3 = false;
    }
    CHECK(reg3 && f_on && orphan && pg && ph && fetches() == f3 && clean3, "XP-03 refused off: the second receiver showed "
          "the current frame (buffer %d, %d); after dframes_free and the caller's kms_close the producer reports the "
          "close as not acknowledged off (%d) and holds the slot: frames G, H written, none fetched in 1 s (%d -> %d), "
          "none into buffer %d (%d)", fbuf, f_on, orphan, f3, fetches(), fbuf, clean3);

    if (failures) {
        g_autofree char *hs = slurp(hlog), *ps = slurp(plog);
        printf("---- host log\n%s---- plugin log\n%s----\n", hs, ps);
    }
    cleanup();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
