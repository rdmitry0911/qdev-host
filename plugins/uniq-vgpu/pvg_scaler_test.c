/* D-MIRROR-PANEL-FREEZE block B2 (lane L158): the uniq-vgpu plugin's scaler executor listener, scaler-sock=PATH.
 *
 * Oracle (independent of this implementation): apple-virgl design /srv/project/_l156/20261219-L156-ARM64-PARAVIRT-
 * SCALER-DESIGN.md 4.3 and 4.6, and the USC1 contract with lane L157 (the uvg-scaler client, coordinator 2026-12-19):
 *   - SOCK_SEQPACKET; request {u32 magic 'USC1' 0x31435355; u32 len 0x1c8; u64 seq; u32 src_id; u32 dst_id;
 *     u8 tsd[0x1b0]}, response {u32 magic 'USC1'; u32 len 0x14; u64 seq; i32 status}, little-endian, packed;
 *   - one outstanding request per connection; every request received is answered, in order, with its seq;
 *   - a transient executor loss answers 0xe00002d8 (kIOReturnNotReady), never a reset (4.3 (4));
 *   - the listener exists only when scaler-sock= is given (B2 gate: QMetal main E2E unaffected), and never when the
 *     transforms cannot be served (4.3 (3): the bound libmlapi lacks qmu_scaler_execute_v1).
 *   Our choices, recorded in pvg-scaler.h: a malformed request answers 0xe00002c2 (its seq if the datagram holds one,
 *   else 0) and closes its connection; one connection is served at a time.
 *
 * Production path: pvg-scaler.c (the listener) and the actual uniq-vgpu.c (compiled in, as pvg_personality_test.c
 * does: arg parsing, the binder's optional dlsym, pvg_scaler_open / pvg_scaler_close and the dispatch under
 * backing_lock and host-work admission).  Boundary doubles, explicit in scope: a stub executor (part L), the stand-in
 * libraries stub_a64v_lib.c + stub_scaler.c bound by the production binder, and host-work recorders in their vtables'
 * slots (part P).  No GPU, guest, Session, libmlapi or qdev-host.
 *   L-01 start: a socket at the path.            L-02 a request: exec gets src/dst/TSD exactly; seq echoed; status.
 *   L-03 malformed (magic, len, short, oversize): 0xe00002c2 with seq (0 when short), exec not called, connection
 *        closed, reported.
 *   L-04 one outstanding: a second request waits for the first's answer; both answered in order.
 *   L-05 reconnect: a new connection after the client closed is served.
 *   L-06 one connection at a time: a second client is served after the first closes.
 *   L-07 stop with a connected client: bounded; the socket file removed; the client sees the close.
 *   L-08 start errors: a regular file (untouched), a live listener, a stale socket (replaced), a long path, no exec.
 *   P-01 the binder: qmu_scaler_execute_v1 bound when exported, NULL (the bind succeeds) when not.
 *   P-02 off by default; scaler-sock= parsed; an empty value refused.
 *   P-03 an instance without the export: no listener, an [ERROR] line.
 *   P-04 dispatch: the Session pointer, IDs and TSD reach qmu_scaler_execute_v1 under one host work; status answered.
 *   P-05 no live Session (retired, no qmu_dev): 0xe00002d8 without a call.
 *   P-06 backing_lock held (a reload in progress): 0xe00002d8 within the bound, without a call.
 *   P-07 the instance re-bound to one without the export (a reload): 0xe00002d8.
 *   P-08 close: the listener gone, the socket file removed.
 *   P-09 (when given) a real libmlapi bound by the production binder: its qmu_scaler_execute_v1 is bound and answers
 *        without a Session (no Session 0xe00002d8, a short TSD 0xe00002c2, its own status map); an older real
 *        libmlapi (QMetal 4a7520464) binds without it.  The real library's entry, never a transform (no Session).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "uniq-vgpu.c"

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    failures += !ok;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- the client side (an independent encoder of the record table above) ---- */
typedef struct { uint32_t magic, len; uint64_t seq; int32_t status; } Rsp;

static int client(const char *path)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);

    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    if (fd < 0) return -errno;
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        const int e = errno;
        close(fd);
        return -e;
    }
    return fd;
}

static void tsd_pattern(uint8_t *tsd, uint8_t salt)
{
    for (unsigned i = 0; i < 0x1b0; i++) tsd[i] = (uint8_t)(i * 7u + salt);
}

/* a datagram of `total` bytes: the fields at their offsets, the TSD after them (truncated or padded) */
static bool send_raw(int fd, uint32_t magic, uint32_t len, uint64_t seq, uint32_t src, uint32_t dst, const uint8_t *tsd,
                     size_t total)
{
    uint8_t q[0x1c8 + 64];

    memset(q, 0xa5, sizeof q);
    memcpy(q + 0, &magic, 4);
    memcpy(q + 4, &len, 4);
    memcpy(q + 8, &seq, 8);
    memcpy(q + 16, &src, 4);
    memcpy(q + 20, &dst, 4);
    if (tsd) memcpy(q + 24, tsd, 0x1b0);
    return send(fd, q, total, MSG_NOSIGNAL) == (ssize_t)total;
}

static bool send_req(int fd, uint64_t seq, uint32_t src, uint32_t dst, const uint8_t *tsd)
{
    return send_raw(fd, 0x31435355u, 0x1c8u, seq, src, dst, tsd, 0x1c8);
}

/* 1: an answer (exactly 0x14 bytes, decoded), 0: none within ms, -1: the connection closed, -2: a wrong-size answer */
static int recv_rsp(int fd, int ms, Rsp *r)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };
    uint8_t b[64];

    if (poll(&p, 1, ms) <= 0) return 0;
    const ssize_t n = recv(fd, b, sizeof b, MSG_DONTWAIT);
    if (n <= 0) return -1;
    if (n != 0x14) return -2;
    memcpy(&r->magic, b, 4);
    memcpy(&r->len, b + 4, 4);
    memcpy(&r->seq, b + 8, 8);
    memcpy(&r->status, b + 16, 4);
    return 1;
}

static bool rsp_is(const Rsp *r, uint64_t seq, int32_t status)
{
    return r->magic == 0x31435355u && r->len == 0x14u && r->seq == seq && r->status == status;
}

/* ---- part L: the listener with a stub executor ---- */
typedef struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    bool gate_closed;
    unsigned calls;
    uint32_t src, dst;
    uint8_t tsd[0x1b0];
    size_t tsd_size;
    int32_t status;
    char log[4096];
} Stub;

static int32_t stub_exec(void *o, uint32_t src, uint32_t dst, const uint8_t *tsd, size_t tsd_size)
{
    Stub *x = o;

    pthread_mutex_lock(&x->m);
    x->calls++;
    x->src = src;
    x->dst = dst;
    x->tsd_size = tsd_size;
    memcpy(x->tsd, tsd, tsd_size < sizeof x->tsd ? tsd_size : sizeof x->tsd);
    pthread_cond_broadcast(&x->c);
    while (x->gate_closed) pthread_cond_wait(&x->c, &x->m);
    const int32_t st = x->status;
    pthread_mutex_unlock(&x->m);
    return st;
}

static void stub_log(void *o, const char *line)
{
    Stub *x = o;

    pthread_mutex_lock(&x->m);
    strncat(x->log, line, sizeof x->log - strlen(x->log) - 2);
    strcat(x->log, "\n");
    pthread_mutex_unlock(&x->m);
}

static unsigned stub_calls(Stub *x)
{
    pthread_mutex_lock(&x->m);
    const unsigned n = x->calls;
    pthread_mutex_unlock(&x->m);
    return n;
}

static void part_l(const char *dir)
{
    Stub x = { .m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER };
    char path[256], what[256];
    uint8_t tsd[0x1b0];
    PvgScaler *l = NULL;
    struct stat st;
    Rsp r;

    snprintf(path, sizeof path, "%s/scaler.sock", dir);
    /* L-01 */
    check(pvg_scaler_start(path, stub_exec, stub_log, &x, &l) == 0 && l && lstat(path, &st) == 0 && S_ISSOCK(st.st_mode),
          "L-01 start: 0, a socket at the path");
    if (!l) return;
    /* L-02 */
    int fd = client(path);
    const int32_t statuses[] = { 0, (int32_t)0xe00002c2u, (int32_t)0xe00002c7u, (int32_t)0xe00002d8u };
    for (unsigned i = 0; i < 4; i++) {
        tsd_pattern(tsd, (uint8_t)i);
        x.status = statuses[i];
        const unsigned before = stub_calls(&x);
        const bool sent = fd >= 0 && send_req(fd, 7 + i, 41 + i, 0x80000000u + i, tsd);
        const int got = sent ? recv_rsp(fd, 2000, &r) : 0;
        snprintf(what, sizeof what, "L-02 request seq %u: exec once with src %u dst 0x%x and the 0x1b0 TSD bytes; answer "
                 "{USC1, 0x14, seq %u, 0x%08x}", 7 + i, 41 + i, 0x80000000u + i, 7 + i, (uint32_t)statuses[i]);
        check(got == 1 && rsp_is(&r, 7 + i, statuses[i]) && stub_calls(&x) == before + 1 && x.src == 41 + i &&
              x.dst == 0x80000000u + i && x.tsd_size == 0x1b0 && !memcmp(x.tsd, tsd, 0x1b0), what);
    }
    if (fd >= 0) close(fd);
    /* L-03 */
    struct { const char *name; uint32_t magic, len; uint64_t seq; size_t total; uint64_t want_seq; } bad[] = {
        { "magic 'USC0'", 0x30435355u, 0x1c8u, 11, 0x1c8, 11 },
        { "len field 0x1c4", 0x31435355u, 0x1c4u, 12, 0x1c8, 12 },
        { "an 8-byte datagram", 0x31435355u, 0x1c8u, 13, 8, 0 },
        { "a 0x1d0-byte datagram", 0x31435355u, 0x1d0u, 14, 0x1d0, 14 },
    };
    for (unsigned i = 0; i < 4; i++) {
        const unsigned before = stub_calls(&x);
        fd = client(path);
        const bool sent = fd >= 0 && send_raw(fd, bad[i].magic, bad[i].len, bad[i].seq, 1, 2, tsd, bad[i].total);
        const int got = sent ? recv_rsp(fd, 2000, &r) : 0;
        const int after = got == 1 ? recv_rsp(fd, 2000, &(Rsp){ 0 }) : 0;
        snprintf(what, sizeof what, "L-03 malformed (%s): answer 0xe00002c2 seq %llu, exec not called, connection closed",
                 bad[i].name, (unsigned long long)bad[i].want_seq);
        check(got == 1 && rsp_is(&r, bad[i].want_seq, (int32_t)0xe00002c2u) && after == -1 && stub_calls(&x) == before,
              what);
        if (fd >= 0) close(fd);
    }
    PvgScalerStats stats;
    pvg_scaler_stats(l, &stats);
    check(stats.malformed == 4 && strstr(x.log, "[uniq-vgpu-ml][scaler][ERROR] malformed USC1 request"),
          "L-03 the malformed requests are counted (4) and reported as [ERROR]");
    /* L-04 */
    fd = client(path);
    x.status = 0;
    pthread_mutex_lock(&x.m);
    x.gate_closed = true;
    pthread_mutex_unlock(&x.m);
    const unsigned before = stub_calls(&x);
    tsd_pattern(tsd, 0x40);
    bool sent = fd >= 0 && send_req(fd, 1, 5, 6, tsd) && send_req(fd, 2, 7, 8, tsd);
    const int early = sent ? recv_rsp(fd, 300, &r) : 1;
    const unsigned during = stub_calls(&x);
    pthread_mutex_lock(&x.m);
    x.gate_closed = false;
    pthread_cond_broadcast(&x.c);
    pthread_mutex_unlock(&x.m);
    Rsp r1 = { 0 }, r2 = { 0 };
    const int g1 = sent ? recv_rsp(fd, 2000, &r1) : 0, g2 = sent ? recv_rsp(fd, 2000, &r2) : 0;
    check(sent && early == 0 && during == before + 1,
          "L-04 two requests sent back to back: the second is not executed while the first runs, nothing answered yet");
    check(g1 == 1 && g2 == 1 && rsp_is(&r1, 1, 0) && rsp_is(&r2, 2, 0) && stub_calls(&x) == before + 2 && x.src == 7,
          "L-04 after the first completes: both answered in order (seq 1, seq 2), each executed once");
    /* L-05 */
    if (fd >= 0) close(fd);
    fd = client(path);
    sent = fd >= 0 && send_req(fd, 1, 9, 10, tsd);
    check(sent && recv_rsp(fd, 2000, &r) == 1 && rsp_is(&r, 1, 0), "L-05 a new connection after the client closed: served");
    /* L-06 */
    const int fd_b = client(path);
    const bool sent_b = fd_b >= 0 && send_req(fd_b, 1, 11, 12, tsd);
    const int b_early = sent_b ? recv_rsp(fd_b, 300, &r) : 1;
    if (fd >= 0) close(fd);
    check(sent_b && b_early == 0 && recv_rsp(fd_b, 2000, &r) == 1 && rsp_is(&r, 1, 0) && x.src == 11,
          "L-06 a second client while the first is connected: served after the first closes");
    /* L-07 */
    const int64_t t0 = now_ms();
    pvg_scaler_stop(l);
    const int64_t dt = now_ms() - t0;
    const int eof = recv_rsp(fd_b, 2000, &r);
    snprintf(what, sizeof what, "L-07 stop with a connected client: returns in %lld ms (< 1000), the socket file is "
             "removed, the client sees the close", (long long)dt);
    check(dt < 1000 && lstat(path, &st) != 0 && errno == ENOENT && eof == -1, what);
    if (fd_b >= 0) close(fd_b);
    /* L-08 */
    char file[256];
    snprintf(file, sizeof file, "%s/regular", dir);
    FILE *f = fopen(file, "w");
    if (f) {
        fputs("keep", f);
        fclose(f);
    }
    PvgScaler *e = NULL;
    check(pvg_scaler_start(file, stub_exec, stub_log, &x, &e) == -EEXIST && !e && lstat(file, &st) == 0 &&
          S_ISREG(st.st_mode) && st.st_size == 4, "L-08 a regular file at the path: -EEXIST, the file untouched");
    PvgScaler *live = NULL;
    const int live_r = pvg_scaler_start(path, stub_exec, stub_log, &x, &live);
    check(live_r == 0 && pvg_scaler_start(path, stub_exec, stub_log, &x, &e) == -EADDRINUSE && !e,
          "L-08 a live listener at the path: -EADDRINUSE");
    pvg_scaler_stop(live);
    {   /* a stale socket file: bound by a socket that has gone */
        struct sockaddr_un sa = { .sun_family = AF_UNIX };
        const int s0 = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        snprintf(sa.sun_path, sizeof sa.sun_path, "%.100s", path);
        const bool bound = s0 >= 0 && bind(s0, (struct sockaddr *)&sa, sizeof sa) == 0;
        if (s0 >= 0) close(s0);
        const int stale_r = bound ? pvg_scaler_start(path, stub_exec, stub_log, &x, &e) : -1;
        fd = stale_r == 0 ? client(path) : -1;
        x.status = 0;
        check(bound && stale_r == 0 && fd >= 0 && send_req(fd, 3, 1, 2, tsd) && recv_rsp(fd, 2000, &r) == 1 &&
              rsp_is(&r, 3, 0), "L-08 a stale socket file (its listener gone): replaced, the new listener serves");
        if (fd >= 0) close(fd);
        pvg_scaler_stop(e);
        e = NULL;
    }
    char lng[200];
    memset(lng, 'a', sizeof lng - 1);
    lng[0] = '/';
    lng[sizeof lng - 1] = 0;
    check(pvg_scaler_start(lng, stub_exec, NULL, NULL, &e) == -ENAMETOOLONG &&
          pvg_scaler_start(path, NULL, NULL, NULL, &e) == -EINVAL && pvg_scaler_start("", stub_exec, NULL, NULL, &e) ==
          -EINVAL && !e, "L-08 a path longer than sun_path: -ENAMETOOLONG; no exec or an empty path: -EINVAL");
}

/* ---- part P: the plugin (uniq-vgpu.c) ---- */
static unsigned hw_acquire, hw_invoke, hw_release;
static int hw_token;
static qmu_session_work *rec_acquire(qmu_session *s)
{
    hw_acquire++;
    return (qmu_session_work *)(void *)&hw_token;
}
static void rec_invoke(qmu_session_work *w, void (*fn)(void *), void *opaque)
{
    hw_invoke += w == (qmu_session_work *)(void *)&hw_token;
    fn(opaque);
}
static void rec_release(qmu_session_work *w)
{
    hw_release += w == (qmu_session_work *)(void *)&hw_token;
}

typedef struct {
    void *h;
    struct pvg_qmu_vt vt;
    unsigned *calls;
    const qmu_session **session;
    uint32_t *src, *dst;
    uint8_t *tsd;
    size_t *tsd_size;
    int32_t *status;
} Lib;

static const char *fixture;
static bool lib_bind(Lib *l, const char *name)
{
    char *p = g_strdup_printf("%s/%s", fixture, name);
    const char *miss = NULL;

    memset(l, 0, sizeof(*l));
    l->h = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!l->h || !pvg_qmu_vt_bind(&l->vt, l->h, LM_ID_BASE, &miss)) {
        printf("FAIL setup: %s: %s %s\n", p, l->h ? "missing" : dlerror(), miss ? miss : "");
        g_free(p);
        return false;
    }
    g_free(p);
    l->calls = dlsym(l->h, "stub_scaler_calls");
    l->session = dlsym(l->h, "stub_scaler_session");
    l->src = dlsym(l->h, "stub_scaler_src");
    l->dst = dlsym(l->h, "stub_scaler_dst");
    l->tsd = dlsym(l->h, "stub_scaler_tsd");
    l->tsd_size = dlsym(l->h, "stub_scaler_tsd_size");
    l->status = dlsym(l->h, "stub_scaler_status");
    l->vt.session_acquire_host_work = rec_acquire;   /* the stand-in's own are no-ops */
    l->vt.session_invoke_host_work = rec_invoke;
    l->vt.session_release_host_work = rec_release;
    return true;
}

static PvgState st;

static bool log_has(const char *needle)
{
    bool found = false;

    pthread_mutex_lock(&st.log_lock);
    for (PvgLogEntry *e = st.log_head; e && !found; e = e->next) found = strstr(e->text, needle) != NULL;
    pthread_mutex_unlock(&st.log_lock);
    return found;
}

typedef struct { pthread_mutex_t *m; int64_t hold_ms; bool locked; } Holder;
static void *hold_lock(void *o)
{
    Holder *h = o;

    pthread_mutex_lock(h->m);
    __atomic_store_n(&h->locked, true, __ATOMIC_SEQ_CST);
    usleep((useconds_t)h->hold_ms * 1000);
    pthread_mutex_unlock(h->m);
    return NULL;
}

static void part_p(const char *dir)
{
    Lib a, n;
    char path[256], what[256];
    uint8_t tsd[0x1b0];
    struct stat sb;
    int qmu_token;
    Rsp r;

    if (!lib_bind(&a, "sc_new.so") || !lib_bind(&n, "sc_old.so")) {
        failures++;
        return;
    }
    /* P-01 */
    check(a.vt.scaler_execute_v1 && a.calls && !n.vt.scaler_execute_v1,
          "P-01 binder: qmu_scaler_execute_v1 bound when exported, NULL when not (the bind succeeds)");
    /* P-02 */
    snprintf(path, sizeof path, "%s/plugin.sock", dir);
    st.display_width = 1920;
    st.display_height = 1080;
    st.vram_size_mb = 256;
    pthread_mutex_init(&st.backing_lock, NULL);
    pthread_mutex_init(&st.log_lock, NULL);
    pthread_cond_init(&st.log_cond, NULL);
    st.log_started = true;   /* the device log queue keeps the lines (no log thread drains it here) */
    pvg_qvt = &a.vt;
    st.qmu_dev = (qmu_session *)(void *)&qmu_token;
    check(pvg_parse_args(&st, "xres=1920,yres=1080,debug=0") == 0 && !st.scaler_sock,
          "P-02 without scaler-sock=: no listener path");
    pvg_scaler_open(&st);
    check(!st.scaler && client(path) < 0, "P-02 off by default: setup opens no listener");
    check(pvg_parse_args(&st, "xres=1920,scaler-sock=") == -EINVAL, "P-02 scaler-sock= with an empty value: refused");
    char *args = g_strdup_printf("xres=1920,yres=1080,scaler-sock=%s", path);
    check(pvg_parse_args(&st, args) == 0 && st.scaler_sock && !strcmp(st.scaler_sock, path),
          "P-02 scaler-sock=PATH parsed");
    g_free(args);
    /* P-03 */
    pvg_qvt = &n.vt;
    pvg_scaler_open(&st);
    check(!st.scaler && client(path) < 0 && log_has("[uniq-vgpu-ml][scaler][ERROR] scaler-sock=") &&
          log_has("no qmu_scaler_execute_v1"),
          "P-03 an instance without qmu_scaler_execute_v1: no listener, an [ERROR] line");
    /* P-04 */
    pvg_qvt = &a.vt;
    pvg_scaler_open(&st);
    int fd = st.scaler ? client(path) : -1;
    check(st.scaler && fd >= 0 && log_has("[uniq-vgpu-ml][scaler] executor listener on "),
          "P-04 an instance with the export: the listener is open (logged)");
    const int32_t statuses[] = { (int32_t)0xe00002c7u, 0 };
    for (unsigned i = 0; i < 2; i++) {
        tsd_pattern(tsd, (uint8_t)(0x10 + i));
        *a.status = statuses[i];
        const unsigned calls = *a.calls, acq = hw_acquire, inv = hw_invoke, rel = hw_release;
        const bool sent = fd >= 0 && send_req(fd, 20 + i, 0x101 + i, 0x202 + i, tsd);
        const int got = sent ? recv_rsp(fd, 2000, &r) : 0;
        snprintf(what, sizeof what, "P-04 request seq %u: qmu_scaler_execute_v1(the Session, 0x%x, 0x%x, the TSD, 0x1b0) "
                 "once under one host work (acquire, invoke, release); 0x%08x answered", 20 + i, 0x101 + i, 0x202 + i,
                 (uint32_t)statuses[i]);
        check(got == 1 && rsp_is(&r, 20 + i, statuses[i]) && *a.calls == calls + 1 &&
              *a.session == st.qmu_dev && *a.src == 0x101 + i && *a.dst == 0x202 + i && *a.tsd_size == 0x1b0 &&
              !memcmp(a.tsd, tsd, 0x1b0) && hw_acquire == acq + 1 && hw_invoke == inv + 1 && hw_release == rel + 1,
              what);
    }
    /* P-05 */
    unsigned calls = *a.calls;
    st.retired = true;
    bool sent = fd >= 0 && send_req(fd, 30, 1, 2, tsd);
    const bool retired_nr = sent && recv_rsp(fd, 2000, &r) == 1 && rsp_is(&r, 30, (int32_t)0xe00002d8u);
    st.retired = false;
    qmu_session *dev = st.qmu_dev;
    st.qmu_dev = NULL;
    sent = fd >= 0 && send_req(fd, 31, 1, 2, tsd);
    const bool nodev_nr = sent && recv_rsp(fd, 2000, &r) == 1 && rsp_is(&r, 31, (int32_t)0xe00002d8u);
    st.qmu_dev = dev;
    check(retired_nr && nodev_nr && *a.calls == calls && log_has("transform answered 0xe00002d8: no live Session"),
          "P-05 retired / no qmu_dev: 0xe00002d8, qmu_scaler_execute_v1 not called, [ERROR] reported");
    /* P-06 */
    Holder h = { &st.backing_lock, 600, false };
    pthread_t ht;
    pthread_create(&ht, NULL, hold_lock, &h);
    while (!__atomic_load_n(&h.locked, __ATOMIC_SEQ_CST)) usleep(1000);
    const int64_t t0 = now_ms();
    sent = fd >= 0 && send_req(fd, 40, 1, 2, tsd);
    const int got = sent ? recv_rsp(fd, 2000, &r) : 0;
    const int64_t dt = now_ms() - t0;
    snprintf(what, sizeof what, "P-06 backing_lock held (a reload): 0xe00002d8 after %lld ms (90..400), no call",
             (long long)dt);
    check(got == 1 && rsp_is(&r, 40, (int32_t)0xe00002d8u) && dt >= 90 && dt <= 400 && *a.calls == calls, what);
    pthread_join(ht, NULL);
    sent = fd >= 0 && send_req(fd, 41, 3, 4, tsd);
    check(sent && recv_rsp(fd, 2000, &r) == 1 && rsp_is(&r, 41, *a.status) && *a.calls == calls + 1,
          "P-06 after the lock is released: served");
    /* P-07 */
    calls = *a.calls;
    pvg_qvt = &n.vt;
    sent = fd >= 0 && send_req(fd, 50, 1, 2, tsd);
    check(sent && recv_rsp(fd, 2000, &r) == 1 && rsp_is(&r, 50, (int32_t)0xe00002d8u) && *a.calls == calls,
          "P-07 the instance re-bound to one without the export (reload): 0xe00002d8");
    pvg_qvt = &a.vt;
    /* P-08 */
    pvg_scaler_close(&st);
    const int eof = fd >= 0 ? recv_rsp(fd, 2000, &r) : 0;
    check(!st.scaler && eof == -1 && lstat(path, &sb) != 0 && client(path) < 0,
          "P-08 close: the connection closed, the socket file removed, no listener");
    if (fd >= 0) close(fd);
}

/* P-09: real libraries (paths may be empty: the case is then not run, and says so) */
static void part_real(const char *with, const char *without)
{
    char what[512];

    if (with && *with) {
        struct pvg_qmu_vt vt;
        const char *miss = NULL;
        void *h = dlopen(with, RTLD_NOW | RTLD_LOCAL);
        const bool bound = h && pvg_qmu_vt_bind(&vt, h, LM_ID_BASE, &miss) && vt.scaler_execute_v1;
        uint8_t tsd[0x1b0] = { 0 };
        const int32_t no_session = bound ? vt.scaler_execute_v1(NULL, 1, 2, tsd, sizeof tsd) : 0;
        const int32_t short_tsd = bound ? vt.scaler_execute_v1(NULL, 1, 2, tsd, sizeof tsd - 1) : 0;
        snprintf(what, sizeof what, "P-09 real libmlapi %s: qmu_scaler_execute_v1 bound by the production binder; no "
                 "Session -> 0x%08x (want 0xe00002d8), a 0x1af-byte TSD -> 0x%08x (want 0xe00002c2)%s%s", with,
                 (uint32_t)no_session, (uint32_t)short_tsd, h ? "" : " dlopen: ", h ? "" : dlerror());
        check(bound && no_session == (int32_t)0xe00002d8u && short_tsd == (int32_t)0xe00002c2u, what);
    } else {
        printf("NOTE P-09 not run: no real libmlapi with qmu_scaler_execute_v1 given\n");
    }
    if (without && *without) {
        struct pvg_qmu_vt vt;
        const char *miss = NULL;
        void *h = dlopen(without, RTLD_NOW | RTLD_LOCAL);
        const bool bound = h && pvg_qmu_vt_bind(&vt, h, LM_ID_BASE, &miss);
        snprintf(what, sizeof what, "P-09 older real libmlapi %s: binds, scaler_execute_v1 NULL%s%s", without,
                 h ? "" : " dlopen: ", h ? "" : dlerror());
        check(bound && !vt.scaler_execute_v1, what);
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <fixture dir> <scratch dir> [real libmlapi [older real libmlapi]]\n", argv[0]);
        return 2;
    }
    fixture = argv[1];
    part_l(argv[2]);
    part_p(argv[2]);
    part_real(argc > 3 ? argv[3] : NULL, argc > 4 ? argv[4] : NULL);
    printf("pvg_scaler_test: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
