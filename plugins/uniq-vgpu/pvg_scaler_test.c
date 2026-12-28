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
 * Rework of audit decision 20261219T110736Z (lane L157), oracle: the handshake of uvg-scaler usc_exec.h (design 4.3
 * (3): the device is offered only while transforms can be served; finding 2) and the custody rule of the decision's
 * finding 1 (an admitted transform keeps the Session, its host work and the MAP holds until its terminal
 * completion; shutdown and reload stay bounded):
 *   L-09 the hello at the listener: READY (then requests), NOT_READY (closed, no exec), version 2 (0xe00002c7), flags
 *        (0xe00002c2), a request before the hello (0xe00002c2, closed, no exec), a second hello re-evaluated, a hello
 *        record of the wrong size, a hello with a seq other than 0 (0xe00002c2, closed, no readiness callback, no
 *        transform; audit decision 20261219T135556Z finding 4).
 *   L-10 stop with a request in execution (a slow stub executor): -ETIMEDOUT within the bound, the socket file gone at
 *        once; the request is still answered with the executor's status when it completes, then the connection closes.
 *   P-10 the hello through the plugin's readiness: READY with a live Session (one host work acquired and released,
 *        no transform); NOT_READY (closed) when retired, without qmu_dev, without the export, when the Session admits
 *        no host work, and within the bound when backing_lock is held.
 *   P-11 shutdown (pvg_scaler_close) with an admitted transform outstanding (the stand-in's slow executor): returns
 *        within PVG_SCALER_STOP_MS + slack; the host work is NOT released before the executor returns; the client then
 *        gets the executor's own answer and the close.
 *   P-12 reload with an admitted transform outstanding: refused -EBUSY within PVG_SCALER_DRAIN_MS + slack, before any
 *        teardown (the Session unchanged, last_reload_error says why, the host work still held); the transform then
 *        answers its own status; a reload with nothing outstanding proceeds past the drain (to the preload).
 *   P-13 the drain gate (pvg_scaler_drain_begin / _end, the reload's): while closed a request answers 0xe00002d8 at
 *        once (no lock wait, no executor call, no host work) and a hello NOT_READY; reopened, served again.
 * Rework of audit decision 20261219T135556Z (lane L157 r2c):
 *   P-14 (finding 1) the root host-work admission throws on the listener thread (stub_throw_acquire.cpp in the
 *        vtable's acquire slot: std::bad_alloc, as QMetal's acquire can): a hello and a transform answer 0xe00002d8,
 *        backing_lock and the gate slot released, the Session unchanged, nothing invoked or released, no executor
 *        call; then a transform and a hello are served (in a child process: a RED std::terminate ends only it).
 *   L-11 (finding 2, the answer API: the exec callback answers inside its custody) a callback that returns without
 *        answering is answered 0xe00002d8 (counted, [ERROR]); a second answer sends nothing; the connection kept.
 *   P-15 / P-16 (finding 2) the real stop orchestration -- pvg_teardown (qdev-host's host_exit, then _exit) and the
 *        lost-client route pvg_reset(VFU_RESET_LOST_CONN) -- with a transform in execution, the Work-zero barrier
 *        double in the stop phase's quiesce slot and the answer held at the send (--wrap=send): ingress closed on
 *        the route; while the answer is held the orchestration has not completed and the root host work is held;
 *        the answer (the executor's own status) is sent before the orchestration completes; the Session unchanged.
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#define _GNU_SOURCE
#include "uniq-vgpu.c"

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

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

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* ---- P-15/P-16: the deterministic pause at the executor-return-to-answer boundary ----
 * The test binary is linked with -Wl,--wrap=send (run_scaler_test.sh), so every send() of the objects linked here,
 * the listener's answer included, goes through __wrap_send.  Armed for one seq, the first 0x14-byte record (a USC1
 * answer: only the listener sends records of that size) with that seq waits (<= 10 s) for the test's release before
 * it is sent: the point after the executor has returned and before its answer leaves.  Everything else passes. */
ssize_t __real_send(int fd, const void *buf, size_t len, int flags);
static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    bool armed, paused, release;
    uint64_t seq;
    int64_t sent_us;   /* when the held answer's send returned */
} sp = { .m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER };

ssize_t __wrap_send(int fd, const void *buf, size_t len, int flags);
ssize_t __wrap_send(int fd, const void *buf, size_t len, int flags)
{
    bool held = false;

    if (len == 0x14) {
        uint64_t seq;

        memcpy(&seq, (const uint8_t *)buf + 8, 8);
        pthread_mutex_lock(&sp.m);
        if (sp.armed && seq == sp.seq) {
            struct timespec until;

            held = true;
            sp.armed = false;
            sp.paused = true;
            pthread_cond_broadcast(&sp.c);
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += 10;
            while (!sp.release && pthread_cond_timedwait(&sp.c, &sp.m, &until) == 0) {
            }
            sp.paused = false;
        }
        pthread_mutex_unlock(&sp.m);
    }
    const ssize_t r = __real_send(fd, buf, len, flags);
    if (held) {
        pthread_mutex_lock(&sp.m);
        sp.sent_us = now_us();
        pthread_mutex_unlock(&sp.m);
    }
    return r;
}

static void sp_arm(uint64_t seq)
{
    pthread_mutex_lock(&sp.m);
    sp.armed = true;
    sp.paused = sp.release = false;
    sp.seq = seq;
    sp.sent_us = 0;
    pthread_mutex_unlock(&sp.m);
}

static bool sp_wait_paused(int ms)
{
    const int64_t end = now_ms() + ms;
    bool p;

    do {
        pthread_mutex_lock(&sp.m);
        p = sp.paused;
        pthread_mutex_unlock(&sp.m);
        if (!p) usleep(1000);
    } while (!p && now_ms() < end);
    return p;
}

static void sp_release(void)
{
    pthread_mutex_lock(&sp.m);
    sp.release = true;
    pthread_cond_broadcast(&sp.c);
    pthread_mutex_unlock(&sp.m);
}

static int64_t sp_sent_us(void)
{
    pthread_mutex_lock(&sp.m);
    const int64_t t = sp.sent_us;
    pthread_mutex_unlock(&sp.m);
    return t;
}

/* ---- the client side (an independent encoder of the record table above) ---- */
typedef struct Rsp_ { uint32_t magic, len; uint64_t seq; int32_t status; } Rsp;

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

static bool send_hello_raw(int fd, uint32_t len, uint64_t seq, uint32_t version, uint32_t flags, size_t total)
{
    uint8_t q[0x20];
    const uint32_t magic = 0x31435355u;

    memset(q, 0, sizeof q);
    memcpy(q + 0, &magic, 4);
    memcpy(q + 4, &len, 4);
    memcpy(q + 8, &seq, 8);
    memcpy(q + 16, &version, 4);
    memcpy(q + 20, &flags, 4);
    return send(fd, q, total, MSG_NOSIGNAL) == (ssize_t)total;
}

static bool send_hello(int fd)
{
    return send_hello_raw(fd, 0x18u, 0, 1, 0, 0x18);
}

/* connect + the handshake: the fd of a READY connection, or < 0 */
static int client_ready(const char *path)
{
    const int fd = client(path);
    uint8_t b[64];
    struct pollfd p = { .fd = fd, .events = POLLIN };
    uint64_t seq;
    int32_t status;

    if (fd < 0) return fd;
    if (!send_hello(fd) || poll(&p, 1, 2000) <= 0 || recv(fd, b, sizeof b, MSG_DONTWAIT) != 0x14) {
        close(fd);
        return -EPROTO;
    }
    memcpy(&seq, b + 8, 8);
    memcpy(&status, b + 16, 4);
    if (seq != 0 || status != 0) {
        close(fd);
        return -EAGAIN;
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
static int recv_rsp(int fd, int ms, struct Rsp_ *r)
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
    int32_t ready_status;   /* the hello's answer (stub_ready) */
    unsigned ready_calls;
    int answer_mode;        /* L-11: 0 answers once, 1 never, 2 twice */
    bool first_sent, second_sent;
    char log[16384];
} Stub;

static void stub_exec(void *o, uint32_t src, uint32_t dst, const uint8_t *tsd, size_t tsd_size, PvgScalerAnswer *answer)
{
    Stub *x = o;

    pthread_mutex_lock(&x->m);
    x->calls++;
    x->src = src;
    x->dst = dst;
    x->tsd_size = tsd_size;
    memcpy(x->tsd, tsd, tsd_size < sizeof x->tsd ? tsd_size : sizeof x->tsd);
    pthread_cond_broadcast(&x->c);
    /* a slow executor: in execution while the gate is closed, at most 3 s (so a RED unbounded stop ends) */
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 3;
    while (x->gate_closed && pthread_cond_timedwait(&x->c, &x->m, &until) == 0) {
    }
    const int32_t st = x->status;
    const int mode = x->answer_mode;
    pthread_mutex_unlock(&x->m);
    if (mode == 1) return;                  /* L-11: returns without answering */
    const bool first = pvg_scaler_answer(answer, st);   /* the executor's own status (the callback answers) */
    if (mode == 2) {                        /* L-11: a second answer for the same request */
        const bool second = pvg_scaler_answer(answer, 0);
        pthread_mutex_lock(&x->m);
        x->first_sent = first;
        x->second_sent = second;
        pthread_mutex_unlock(&x->m);
    }
}

static int32_t stub_ready(void *o)
{
    Stub *x = o;

    pthread_mutex_lock(&x->m);
    x->ready_calls++;
    const int32_t st = x->ready_status;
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
    char path[256], what[512];
    uint8_t tsd[0x1b0];
    PvgScaler *l = NULL;
    struct stat st;
    Rsp r;

    snprintf(path, sizeof path, "%s/scaler.sock", dir);
    /* L-01 */
    check(pvg_scaler_start(path, stub_exec, stub_ready, stub_log, &x, &l) == 0 && l && lstat(path, &st) == 0 && S_ISSOCK(st.st_mode),
          "L-01 start: 0, a socket at the path");
    if (!l) return;
    /* L-02 */
    int fd = client_ready(path);
    check(fd >= 0 && x.ready_calls == 1, "L-02 the hello answered READY (the ready callback asked once)");
    /* 0xe00002ca: the executor's "submitted, then failed" (QMetal L158 r2 7c9a588c7) passes through as any status */
    const int32_t statuses[] = { 0, (int32_t)0xe00002c2u, (int32_t)0xe00002c7u, (int32_t)0xe00002d8u,
                                 (int32_t)0xe00002cau };
    for (unsigned i = 0; i < 5; i++) {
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
        fd = client_ready(path);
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
    fd = client_ready(path);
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
    fd = client_ready(path);
    sent = fd >= 0 && send_req(fd, 1, 9, 10, tsd);
    check(sent && recv_rsp(fd, 2000, &r) == 1 && rsp_is(&r, 1, 0), "L-05 a new connection after the client closed: served");
    /* L-06 */
    const int fd_b = client(path);
    const bool sent_b = fd_b >= 0 && send_hello(fd_b) && send_req(fd_b, 1, 11, 12, tsd);
    const int b_early = sent_b ? recv_rsp(fd_b, 300, &r) : 1;
    if (fd >= 0) close(fd);
    Rsp rh = { 0 };
    const int bh = sent_b ? recv_rsp(fd_b, 2000, &rh) : 0;
    check(sent_b && b_early == 0 && bh == 1 && rsp_is(&rh, 0, 0) && recv_rsp(fd_b, 2000, &r) == 1 && rsp_is(&r, 1, 0) &&
          x.src == 11, "L-06 a second client while the first is connected: its hello and request served after the "
          "first closes");
    /* L-07 */
    const int64_t t0 = now_ms();
    const int stop_r = pvg_scaler_stop(l, 500);
    const int64_t dt = now_ms() - t0;
    const int eof = recv_rsp(fd_b, 2000, &r);
    snprintf(what, sizeof what, "L-07 stop with a connected idle client: 0 (%d) in %lld ms (< 1000), the socket file "
             "is removed, the client sees the close", stop_r, (long long)dt);
    check(stop_r == 0 && dt < 1000 && lstat(path, &st) != 0 && errno == ENOENT && eof == -1, what);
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
    check(pvg_scaler_start(file, stub_exec, stub_ready, stub_log, &x, &e) == -EEXIST && !e && lstat(file, &st) == 0 &&
          S_ISREG(st.st_mode) && st.st_size == 4, "L-08 a regular file at the path: -EEXIST, the file untouched");
    PvgScaler *live = NULL;
    const int live_r = pvg_scaler_start(path, stub_exec, stub_ready, stub_log, &x, &live);
    check(live_r == 0 && pvg_scaler_start(path, stub_exec, stub_ready, stub_log, &x, &e) == -EADDRINUSE && !e,
          "L-08 a live listener at the path: -EADDRINUSE");
    pvg_scaler_stop(live, 500);
    {   /* a stale socket file: bound by a socket that has gone */
        struct sockaddr_un sa = { .sun_family = AF_UNIX };
        const int s0 = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        snprintf(sa.sun_path, sizeof sa.sun_path, "%.100s", path);
        const bool bound = s0 >= 0 && bind(s0, (struct sockaddr *)&sa, sizeof sa) == 0;
        if (s0 >= 0) close(s0);
        const int stale_r = bound ? pvg_scaler_start(path, stub_exec, stub_ready, stub_log, &x, &e) : -1;
        fd = stale_r == 0 ? client_ready(path) : -1;
        x.status = 0;
        check(bound && stale_r == 0 && fd >= 0 && send_req(fd, 3, 1, 2, tsd) && recv_rsp(fd, 2000, &r) == 1 &&
              rsp_is(&r, 3, 0), "L-08 a stale socket file (its listener gone): replaced, the new listener serves");
        if (fd >= 0) close(fd);
        pvg_scaler_stop(e, 500);
        e = NULL;
    }
    char lng[200];
    memset(lng, 'a', sizeof lng - 1);
    lng[0] = '/';
    lng[sizeof lng - 1] = 0;
    check(pvg_scaler_start(lng, stub_exec, stub_ready, NULL, NULL, &e) == -ENAMETOOLONG &&
          pvg_scaler_start(path, NULL, stub_ready, NULL, NULL, &e) == -EINVAL &&
          pvg_scaler_start(path, stub_exec, NULL, NULL, NULL, &e) == -EINVAL &&
          pvg_scaler_start("", stub_exec, stub_ready, NULL, NULL, &e) == -EINVAL && !e,
          "L-08 a path longer than sun_path: -ENAMETOOLONG; no exec, no ready or an empty path: -EINVAL");

    /* L-09 the handshake at the listener */
    PvgScaler *h = NULL;
    check(pvg_scaler_start(path, stub_exec, stub_ready, stub_log, &x, &h) == 0 && h, "L-09 a listener");
    x.status = 0;
    x.ready_status = 0;
    unsigned rc0 = x.ready_calls, c0 = stub_calls(&x);
    fd = client(path);
    Rsp a1 = { 0 }, a2 = { 0 };
    bool ok = fd >= 0 && send_hello(fd) && recv_rsp(fd, 2000, &a1) == 1 && rsp_is(&a1, 0, 0) &&
              send_req(fd, 2, 3, 4, tsd) && recv_rsp(fd, 2000, &a2) == 1 && rsp_is(&a2, 2, 0);
    check(ok && x.ready_calls == rc0 + 1 && stub_calls(&x) == c0 + 1,
          "L-09 hello {USC1, 0x18, seq 0, version 1, flags 0}: READY {seq 0, 0}; then a request is served");
    x.ready_status = PVG_SCALER_NOT_READY;
    ok = fd >= 0 && send_hello(fd) && recv_rsp(fd, 2000, &a1) == 1 && rsp_is(&a1, 0, PVG_SCALER_NOT_READY) &&
         recv_rsp(fd, 2000, &a2) == -1;
    check(ok && x.ready_calls == rc0 + 2, "L-09 a second hello on a READY connection is re-evaluated: NOT_READY, closed");
    if (fd >= 0) close(fd);
    c0 = stub_calls(&x);
    fd = client(path);
    ok = fd >= 0 && send_hello(fd) && recv_rsp(fd, 2000, &a1) == 1 && rsp_is(&a1, 0, PVG_SCALER_NOT_READY) &&
         recv_rsp(fd, 2000, &a2) == -1;
    check(ok && stub_calls(&x) == c0, "L-09 the ready callback says NOT_READY: {seq 0, 0xe00002d8}, the connection "
          "closed, no exec");
    if (fd >= 0) close(fd);
    x.ready_status = 0;
    rc0 = x.ready_calls;
    struct { const char *name; uint32_t len, version, flags; size_t total; int32_t want; } hb[] = {
        { "version 2", 0x18, 2, 0, 0x18, PVG_SCALER_UNSUPPORTED },
        { "flags 1", 0x18, 1, 1, 0x18, PVG_SCALER_BAD_ARGUMENT },
        { "len 0x1c8 in a 0x18-byte datagram", 0x1c8, 1, 0, 0x18, PVG_SCALER_BAD_ARGUMENT },
        { "len 0x18 in a 0x20-byte datagram", 0x18, 1, 0, 0x20, PVG_SCALER_BAD_ARGUMENT },
    };
    for (unsigned i = 0; i < 4; i++) {
        fd = client(path);
        ok = fd >= 0 && send_hello_raw(fd, hb[i].len, 0, hb[i].version, hb[i].flags, hb[i].total) &&
             recv_rsp(fd, 2000, &a1) == 1 && rsp_is(&a1, 0, hb[i].want) && recv_rsp(fd, 2000, &a2) == -1;
        snprintf(what, sizeof what, "L-09 a hello with %s: 0x%08x, closed, the ready callback not asked", hb[i].name,
                 (uint32_t)hb[i].want);
        check(ok && x.ready_calls == rc0, what);
        if (fd >= 0) close(fd);
    }
    /* L-09 (rework of audit decision 20261219T135556Z finding 4; oracle usc_exec.h: "the first record on every
     * connection is a hello with seq 0", a malformed record answers 0xe00002c2 and closes): a hello with seq 5, then
     * a request on the same connection.  (The request goes after the answer: one queued unread at the close would
     * make the close a reset, which hides the answer from the client.) */
    c0 = stub_calls(&x);
    fd = client(path);
    ok = fd >= 0 && send_hello_raw(fd, 0x18, 5, 1, 0, 0x18) && recv_rsp(fd, 2000, &a1) == 1 &&
         rsp_is(&a1, 5, PVG_SCALER_BAD_ARGUMENT);
    if (fd >= 0) (void)send_req(fd, 6, 1, 2, tsd);
    ok = ok && recv_rsp(fd, 2000, &a2) == -1;
    usleep(50 * 1000);
    check(ok && x.ready_calls == rc0 && stub_calls(&x) == c0,
          "L-09 a hello with seq 5: {seq 5, 0xe00002c2}, the connection closed, the ready callback not asked, a "
          "request sent after it never executed");
    if (fd >= 0) close(fd);
    c0 = stub_calls(&x);
    fd = client(path);
    ok = fd >= 0 && send_req(fd, 9, 1, 2, tsd) && recv_rsp(fd, 2000, &a1) == 1 &&
         rsp_is(&a1, 9, PVG_SCALER_BAD_ARGUMENT) && recv_rsp(fd, 2000, &a2) == -1;
    pvg_scaler_stats(h, &stats);
    check(ok && stub_calls(&x) == c0 && stats.no_hello == 1 && stats.hellos >= 3 && stats.not_ready == 2 &&
          strstr(x.log, "[uniq-vgpu-ml][scaler][ERROR] request before the hello"),
          "L-09 a request before the hello: {its seq, 0xe00002c2}, closed, no exec, counted and reported [ERROR]");
    if (fd >= 0) close(fd);

    /* L-10 stop with a request in execution (the stub blocks while gate_closed) */
    fd = client_ready(path);
    x.status = (int32_t)0xe00002c7u;
    pthread_mutex_lock(&x.m);
    x.gate_closed = true;
    pthread_mutex_unlock(&x.m);
    c0 = stub_calls(&x);
    sent = fd >= 0 && send_req(fd, 77, 1, 2, tsd);
    for (int i = 0; i < 2000 && stub_calls(&x) == c0; i++) usleep(1000);
    const int64_t s0 = now_ms();
    const int sr = pvg_scaler_stop(h, 300);
    const int64_t sdt = now_ms() - s0;
    const bool gone = lstat(path, &st) != 0 && errno == ENOENT && client(path) < 0;
    const int before_answer = fd >= 0 ? recv_rsp(fd, 0, &a1) : 1;
    snprintf(what, sizeof what, "L-10 stop with a request in execution: -ETIMEDOUT (%d) after %lld ms (300..600), the "
             "socket file removed at once, the request not answered yet", sr, (long long)sdt);
    check(sent && stub_calls(&x) == c0 + 1 && sr == -ETIMEDOUT && sdt >= 290 && sdt < 600 && gone && before_answer == 0,
          what);
    pthread_mutex_lock(&x.m);
    x.gate_closed = false;
    pthread_cond_broadcast(&x.c);
    pthread_mutex_unlock(&x.m);
    const int late = fd >= 0 ? recv_rsp(fd, 2000, &a1) : 0;
    const int late_eof = late == 1 ? recv_rsp(fd, 2000, &a2) : 0;
    check(late == 1 && rsp_is(&a1, 77, (int32_t)0xe00002c7u) && late_eof == -1,
          "L-10 the executor returns: its own status answered (seq 77, 0xe00002c7), then the connection closes (the "
          "listener ended and freed itself)");
    if (fd >= 0) close(fd);

    /* L-11 the answer API (rework of audit decision 20261219T135556Z finding 2: the exec callback answers inside
     * its custody, pvg-scaler.h): a callback that returns without answering is answered 0xe00002d8 (counted,
     * reported [ERROR]) and the connection is kept; a second answer for the same request sends nothing */
    PvgScaler *k = NULL;
    check(pvg_scaler_start(path, stub_exec, stub_ready, stub_log, &x, &k) == 0 && k, "L-11 a listener");
    x.ready_status = 0;
    x.status = 0;
    fd = client_ready(path);
    x.answer_mode = 1;
    c0 = stub_calls(&x);
    ok = fd >= 0 && send_req(fd, 5, 1, 2, tsd) && recv_rsp(fd, 2000, &a1) == 1 && rsp_is(&a1, 5, PVG_SCALER_NOT_READY);
    pvg_scaler_stats(k, &stats);
    check(ok && stub_calls(&x) == c0 + 1 && stats.unanswered == 1 &&
          strstr(x.log, "[uniq-vgpu-ml][scaler][ERROR] the executor returned without answering seq 5"),
          "L-11 a callback that returns without answering: {seq 5, 0xe00002d8}, counted and reported [ERROR]");
    x.answer_mode = 2;
    x.status = (int32_t)0xe00002c7u;
    ok = fd >= 0 && send_req(fd, 6, 1, 2, tsd) && recv_rsp(fd, 2000, &a1) == 1 &&
         rsp_is(&a1, 6, (int32_t)0xe00002c7u) && recv_rsp(fd, 300, &a2) == 0;
    check(ok && x.first_sent && !x.second_sent,
          "L-11 a second answer for the same request: refused (false), the client gets exactly the first {seq 6, "
          "0xe00002c7}; the connection kept");
    x.answer_mode = 0;
    x.status = 0;
    ok = fd >= 0 && send_req(fd, 7, 1, 2, tsd) && recv_rsp(fd, 2000, &a1) == 1 && rsp_is(&a1, 7, 0);
    check(ok, "L-11 the next request on the same connection is served (seq 7, 0)");
    if (fd >= 0) close(fd);
    check(pvg_scaler_stop(k, 500) == 0, "L-11 stop: 0");
}

/* ---- part P: the plugin (uniq-vgpu.c) ---- */
static unsigned hw_acquire, hw_invoke, hw_release;
static unsigned hw_admitted;   /* acquires that admitted a root (outstanding = hw_admitted - hw_release) */
static bool hw_refuse;   /* the Session admits no root host work (acquire returns NULL) */
static bool hw_closed;   /* root admission closed (the Work-zero barrier double below closes it) */
static int hw_token;
static pthread_mutex_t hw_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hw_c = PTHREAD_COND_INITIALIZER;
static qmu_session_work *rec_acquire(qmu_session *s)
{
    __atomic_add_fetch(&hw_acquire, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&hw_refuse, __ATOMIC_SEQ_CST) || __atomic_load_n(&hw_closed, __ATOMIC_SEQ_CST)) return NULL;
    __atomic_add_fetch(&hw_admitted, 1, __ATOMIC_SEQ_CST);
    return (qmu_session_work *)(void *)&hw_token;
}
static void rec_invoke(qmu_session_work *w, void (*fn)(void *), void *opaque)
{
    __atomic_add_fetch(&hw_invoke, w == (qmu_session_work *)(void *)&hw_token, __ATOMIC_SEQ_CST);
    fn(opaque);
}
static void rec_release(qmu_session_work *w)
{
    pthread_mutex_lock(&hw_m);
    __atomic_add_fetch(&hw_release, w == (qmu_session_work *)(void *)&hw_token, __ATOMIC_SEQ_CST);
    pthread_cond_broadcast(&hw_c);
    pthread_mutex_unlock(&hw_m);
}
static unsigned hw(unsigned *c) { return __atomic_load_n(c, __ATOMIC_SEQ_CST); }
static unsigned hw_outstanding(void) { return hw(&hw_admitted) - hw(&hw_release); }

/* P-15/P-16: the Session's Work-zero barrier, a boundary double in the vtable's
 * qmu_session_quiesce_host_callback_producers_deferred slot.  Origin of the behaviour: QMetal main 2dc06d46f
 * qmu_session.cpp qmu_session_quiesce_host_callback_producers (6279: begin_shutdown closes root admission) and
 * qmu_wait_accepted_work_roots (6249: waits until no admitted root lineage is left).  Here: root admission closed
 * (rec_acquire refuses), then a wait (<= 10 s, a timeout counted, never hidden) until no root is outstanding.
 * The rethrow and the exit retirement are no-ops returning QMU_OK. */
static unsigned q_entered, q_returned, q_timeouts;
static qmu_status rec_quiesce(qmu_session *s)
{
    struct timespec until;
    bool zero;

    (void)s;
    __atomic_store_n(&hw_closed, true, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&q_entered, 1, __ATOMIC_SEQ_CST);
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 10;
    pthread_mutex_lock(&hw_m);
    while (hw_outstanding() != 0 && pthread_cond_timedwait(&hw_c, &hw_m, &until) == 0) {
    }
    zero = hw_outstanding() == 0;
    pthread_mutex_unlock(&hw_m);
    if (!zero) __atomic_add_fetch(&q_timeouts, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&q_returned, 1, __ATOMIC_SEQ_CST);
    return QMU_OK;
}
static void rec_rethrow(qmu_session *s) { (void)s; }
static qmu_status rec_finish(qmu_session *s) { (void)s; return QMU_OK; }

typedef struct {
    void *h;
    struct pvg_qmu_vt vt;
    unsigned *calls;
    const qmu_session **session;
    uint32_t *src, *dst;
    uint8_t *tsd;
    size_t *tsd_size;
    int32_t *status;
    int *block_ms, *release, *in_call;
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
    l->block_ms = dlsym(l->h, "stub_scaler_block_ms");
    l->release = dlsym(l->h, "stub_scaler_release");
    l->in_call = dlsym(l->h, "stub_scaler_in_call");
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

/* P-14 (rework of audit decision 20261219T135556Z finding 1): the listener thread's root host-work admission throws.
 * stub_throw_acquire.cpp (in the vtable's acquire slot) throws std::bad_alloc as QMetal's acquire can; the listener
 * thread is C with no handler above it.  Run in a child process, so a RED std::terminate ends the child only; the
 * child's check counts come back through the pipe.  Wanted (the decision's fix): a refused admission answers
 * 0xe00002d8, backing_lock is released, the gate slot is released, the Session pointer is unchanged, nothing is
 * invoked or released and the executor is not called -- for a hello and for a transform; afterwards a transform and a
 * hello with the healthy acquire are served. */
extern unsigned stub_throw_acquire_calls;
qmu_session_work *stub_throw_acquire(qmu_session *s);

static bool p14_custody_free(void)
{
    const bool lock_free = pthread_mutex_trylock(&st.backing_lock) == 0;
    unsigned inflight;

    if (lock_free) pthread_mutex_unlock(&st.backing_lock);
    pthread_mutex_lock(&st.scaler_lock);
    inflight = st.scaler_inflight;
    pthread_mutex_unlock(&st.scaler_lock);
    return lock_free && inflight == 0;
}

static void __attribute__((noreturn)) p14_child(Lib *a, const char *path, int wfd)
{
    char what[512], counts[64];
    uint8_t tsd[0x1b0];
    Rsp h1, h2;

    checks = failures = 0;
    tsd_pattern(tsd, 0x14);
    *a->status = 0;
    pvg_scaler_open(&st);
    qmu_session *const dev = st.qmu_dev;
    /* a hello */
    a->vt.session_acquire_host_work = stub_throw_acquire;
    unsigned thrown = __atomic_load_n(&stub_throw_acquire_calls, __ATOMIC_SEQ_CST);
    unsigned calls = *a->calls, inv = hw(&hw_invoke), rel = hw(&hw_release);
    int fd = st.scaler ? client(path) : -1;
    bool ok = fd >= 0 && send_hello(fd) && recv_rsp(fd, 2000, &h1) == 1 && rsp_is(&h1, 0, PVG_SCALER_NOT_READY) &&
              recv_rsp(fd, 2000, &h2) == -1;
    snprintf(what, sizeof what, "P-14 the admission throws at a hello: NOT_READY (0xe00002d8), the connection closed; "
             "backing_lock and the gate slot released, the Session unchanged, nothing invoked or released, no transform "
             "(acquire threw %u time(s))", __atomic_load_n(&stub_throw_acquire_calls, __ATOMIC_SEQ_CST) - thrown);
    check(ok && __atomic_load_n(&stub_throw_acquire_calls, __ATOMIC_SEQ_CST) == thrown + 1 && p14_custody_free() &&
          st.qmu_dev == dev && *a->calls == calls && hw(&hw_invoke) == inv && hw(&hw_release) == rel, what);
    if (fd >= 0) close(fd);
    /* a transform on a READY connection (its hello admitted with the healthy acquire) */
    a->vt.session_acquire_host_work = rec_acquire;
    fd = client_ready(path);
    a->vt.session_acquire_host_work = stub_throw_acquire;
    thrown = __atomic_load_n(&stub_throw_acquire_calls, __ATOMIC_SEQ_CST);
    calls = *a->calls;
    inv = hw(&hw_invoke);
    rel = hw(&hw_release);
    ok = fd >= 0 && send_req(fd, 90, 0x91, 0x92, tsd) && recv_rsp(fd, 2000, &h1) == 1 &&
         rsp_is(&h1, 90, PVG_SCALER_NOT_READY);
    snprintf(what, sizeof what, "P-14 the admission throws at a transform: {seq 90, 0xe00002d8}; backing_lock and the "
             "gate slot released, the Session unchanged, nothing invoked or released, the executor not called (acquire "
             "threw %u time(s))", __atomic_load_n(&stub_throw_acquire_calls, __ATOMIC_SEQ_CST) - thrown);
    check(ok && __atomic_load_n(&stub_throw_acquire_calls, __ATOMIC_SEQ_CST) == thrown + 1 && p14_custody_free() &&
          st.qmu_dev == dev && *a->calls == calls && hw(&hw_invoke) == inv && hw(&hw_release) == rel, what);
    /* the healthy acquire again: the same connection's next transform is served, then a new connection's hello */
    a->vt.session_acquire_host_work = rec_acquire;
    const unsigned acq = hw(&hw_acquire);
    ok = fd >= 0 && send_req(fd, 91, 0x93, 0x94, tsd) && recv_rsp(fd, 2000, &h1) == 1 && rsp_is(&h1, 91, 0);
    check(ok && *a->calls == calls + 1 && *a->src == 0x93 && *a->dst == 0x94 && hw(&hw_acquire) == acq + 1 &&
          hw(&hw_invoke) == inv + 1 && hw(&hw_release) == rel + 1 && p14_custody_free(),
          "P-14 after the failed admissions: the next transform on the same connection is served (seq 91, 0) under one "
          "host work (acquire, invoke, release)");
    if (fd >= 0) close(fd);
    fd = client_ready(path);
    check(fd >= 0, "P-14 after the failed admissions: a new connection's hello READY");
    if (fd >= 0) close(fd);
    pvg_scaler_close(&st);
    snprintf(counts, sizeof counts, "%u %u\n", checks, failures);
    if (write(wfd, counts, strlen(counts)) < 0) _exit(3);
    _exit(0);
}

static void part_admission_fault(Lib *a, const char *path)
{
    int pfd[2];
    char buf[64] = "";
    int status = 0;
    unsigned c = 0, f = 0;

    if (pipe(pfd) != 0) {
        check(false, "P-14 harness: pipe");
        return;
    }
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        p14_child(a, path, pfd[1]);
    }
    close(pfd[1]);
    bool done = false;
    for (int i = 0; i < 2000 && pid > 0; i++) {
        if (waitpid(pid, &status, WNOHANG) == pid) {
            done = true;
            break;
        }
        usleep(10 * 1000);
    }
    if (!done && pid > 0) {
        kill(pid, SIGKILL);   /* the exact child this test forked */
        waitpid(pid, &status, 0);
    }
    const ssize_t n = read(pfd[0], buf, sizeof buf - 1);
    close(pfd[0]);
    if (n > 0) {
        buf[n] = 0;
        if (sscanf(buf, "%u %u", &c, &f) != 2) c = f = 0;
    }
    checks += c;
    failures += f;
    char what[256];
    snprintf(what, sizeof what, "P-14 the child ran its checks to the end: exit %d, signal %d (6: std::terminate, an "
             "exception crossed the C listener thread), %u checks, %u failed", WIFEXITED(status) ? WEXITSTATUS(status) : -1,
             WIFSIGNALED(status) ? WTERMSIG(status) : 0, c, f);
    check(done && WIFEXITED(status) && WEXITSTATUS(status) == 0 && c == 4, what);
}

/* P-15 / P-16 (rework of audit decision 20261219T135556Z finding 2): the real stop orchestration with a transform in
 * execution.  P-15: pvg_teardown (qdev-host's host_exit calls it, then _exit); P-16: the lost-client route,
 * pvg_reset(VFU_RESET_LOST_CONN).  The doubles: the stand-in executor blocks until released, the Work-zero barrier
 * double (rec_quiesce) is in the stop phase's quiesce slot, and the listener's answer is held at the send
 * (__wrap_send).  Wanted: ingress closed on the route (the socket file gone, nothing connectable); while the
 * executor has returned and its answer is held, the orchestration has NOT completed and the transform's root host
 * work is still held; once released, the answer reaches the client (the executor's own status) and only then does the
 * orchestration complete; the Session pointer is unchanged (custody: never destroyed); the barrier never timed out. */
typedef struct { int route; int done; int64_t done_us; int rc; } StopRun;
static void *stop_run(void *o)
{
    StopRun *r = o;

    if (r->route == 0) {
        pvg_teardown(&st);
    } else {
        r->rc = pvg_reset(&st, VFU_RESET_LOST_CONN);
    }
    __atomic_store_n(&r->done_us, now_us(), __ATOMIC_SEQ_CST);
    __atomic_store_n(&r->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void stop_route(Lib *a, const char *path, int route)
{
    const char *name = route == 0 ? "P-15 teardown (pvg_teardown)" : "P-16 lost client (pvg_reset VFU_RESET_LOST_CONN)";
    const uint64_t seq = 100 + (uint64_t)route;
    char what[640];
    uint8_t tsd[0x1b0];
    struct stat sb;
    Rsp r1, r2;

    /* a fresh device world for the route (test-owned state the previous route's stop phase set) */
    st.stop_phase_done = st.retired = st.exiting = false;
    st.present_roots_stopped = st.present_worker_stop = false;
    st.log_started = false;   /* no log thread here (pvg_teardown's pvg_log_stop joins one); lines go to stderr */
    __atomic_store_n(&hw_closed, false, __ATOMIC_SEQ_CST);
    const unsigned qe = hw(&q_entered), qr = hw(&q_returned), qt = hw(&q_timeouts);
    a->vt.session_quiesce_host_callback_producers_deferred = rec_quiesce;
    a->vt.session_rethrow_quiesce = rec_rethrow;
    a->vt.session_finish_retirement_for_exit = rec_finish;
    qmu_session *const dev = st.qmu_dev;
    pvg_scaler_open(&st);
    int fd = st.scaler ? client_ready(path) : -1;
    tsd_pattern(tsd, (uint8_t)(0x50 + route));
    *a->status = (int32_t)0xe00002c7u;
    __atomic_store_n(a->release, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(a->block_ms, 5000, __ATOMIC_SEQ_CST);
    const unsigned out0 = hw_outstanding();
    const bool sent = fd >= 0 && send_req(fd, seq, 0x51, 0x52, tsd);
    for (int i = 0; i < 2000 && !__atomic_load_n(a->in_call, __ATOMIC_SEQ_CST); i++) usleep(1000);
    const bool admitted = __atomic_load_n(a->in_call, __ATOMIC_SEQ_CST) == 1 && hw_outstanding() == out0 + 1;
    sp_arm(seq);
    StopRun run = { .route = route };
    pthread_t t;
    pthread_create(&t, NULL, stop_run, &run);
    for (int i = 0; i < 3000 && hw(&q_entered) == qe; i++) usleep(1000);
    const bool in_barrier = hw(&q_entered) == qe + 1 && hw(&q_returned) == qr;
    const bool gone = lstat(path, &sb) != 0 && errno == ENOENT;
    const int probe = client(path);
    if (probe >= 0) close(probe);
    snprintf(what, sizeof what, "%s: a transform admitted (seq %llu, root work outstanding %u -> %u); the "
             "orchestration reaches the Work-zero barrier with ingress closed: the socket file gone %d, a new client "
             "refused %d", name, (unsigned long long)seq, out0, hw_outstanding(), gone ? 1 : 0, probe < 0 ? 1 : 0);
    check(sent && admitted && out0 == 0 && in_barrier && gone && probe < 0, what);
    /* the executor returns; its answer is held at the send */
    __atomic_store_n(a->release, 1, __ATOMIC_SEQ_CST);
    const bool paused = sp_wait_paused(2000);
    usleep(300 * 1000);   /* time for an orchestration that does not wait for the answer to complete */
    const bool held_done = __atomic_load_n(&run.done, __ATOMIC_SEQ_CST) != 0;
    const unsigned held_out = hw_outstanding();
    snprintf(what, sizeof what, "%s: the executor returned, its answer held at the send: the orchestration has not "
             "completed (done %d) and the transform's root host work is still held (outstanding %u), the barrier "
             "waits (returned %u)", name, held_done ? 1 : 0, held_out, hw(&q_returned) - qr);
    check(paused && !held_done && held_out == 1 && hw(&q_returned) == qr, what);
    sp_release();
    const int got = fd >= 0 ? recv_rsp(fd, 2000, &r1) : 0;
    for (int i = 0; i < 3000 && !__atomic_load_n(&run.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
    const bool done = __atomic_load_n(&run.done, __ATOMIC_SEQ_CST) != 0;
    if (done) pthread_join(t, NULL);
    const int64_t sent_us = sp_sent_us(), done_us = __atomic_load_n(&run.done_us, __ATOMIC_SEQ_CST);
    const int eof = got == 1 ? recv_rsp(fd, 2000, &r2) : 0;
    snprintf(what, sizeof what, "%s: released, the client gets the executor's own answer {seq %llu, 0xe00002c7} "
             "(got %d, status 0x%08x) and then the close (%d); the orchestration completes after the send (send "
             "returned %lld us before the end; done %d); no root work outstanding (%u), the barrier never timed out "
             "(%u), the Session unchanged", name, (unsigned long long)seq, got, got == 1 ? (uint32_t)r1.status : 0u,
             eof, (long long)(done_us - sent_us), done ? 1 : 0, hw_outstanding(), hw(&q_timeouts) - qt);
    check(got == 1 && rsp_is(&r1, seq, (int32_t)0xe00002c7u) && eof == -1 && done && sent_us > 0 &&
          sent_us <= done_us && hw_outstanding() == 0 && hw(&q_timeouts) == qt && st.qmu_dev == dev && !st.scaler,
          what);
    if (!done) {
        pthread_detach(t);   /* still blocked: reported above; the process ends with the test */
    }
    if (st.scaler) {
        pvg_scaler_close(&st);   /* a route that left the listener open (RED): no listener for the next case */
    }
    if (fd >= 0) close(fd);
    __atomic_store_n(a->block_ms, 0, __ATOMIC_SEQ_CST);
}

static void part_p(const char *dir)
{
    Lib a, n;
    char path[256], what[512];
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
    int fd = st.scaler ? client_ready(path) : -1;
    check(st.scaler && fd >= 0 && log_has("[uniq-vgpu-ml][scaler] executor listener on "),
          "P-04 an instance with the export: the listener is open (logged), its hello READY");
    const int32_t statuses[] = { (int32_t)0xe00002c7u, (int32_t)0xe00002cau, 0 };
    for (unsigned i = 0; i < 3; i++) {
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

    /* P-10 the hello through the plugin's readiness (pvg_scaler_ready) */
    pvg_scaler_open(&st);
    Rsp h1 = { 0 }, h2 = { 0 };
    unsigned acq = hw(&hw_acquire), rel = hw(&hw_release), inv = hw(&hw_invoke);
    calls = *a.calls;
    fd = st.scaler ? client(path) : -1;
    bool ok = fd >= 0 && send_hello(fd) && recv_rsp(fd, 2000, &h1) == 1 && rsp_is(&h1, 0, 0);
    check(ok && hw(&hw_acquire) == acq + 1 && hw(&hw_release) == rel + 1 && hw(&hw_invoke) == inv && *a.calls == calls,
          "P-10 a live Session with the export: hello READY; one root host work acquired and released (admission), "
          "nothing invoked, no transform");
    if (fd >= 0) close(fd);
    struct { const char *name; int what; } nr[] = {
        { "retired", 0 }, { "no qmu_dev", 1 }, { "an instance without the export (reload)", 2 },
        { "the Session admits no host work", 3 },
    };
    for (unsigned i = 0; i < 4; i++) {
        qmu_session *keep = st.qmu_dev;
        if (nr[i].what == 0) st.retired = true;
        if (nr[i].what == 1) st.qmu_dev = NULL;
        if (nr[i].what == 2) pvg_qvt = &n.vt;
        if (nr[i].what == 3) __atomic_store_n(&hw_refuse, true, __ATOMIC_SEQ_CST);
        calls = *a.calls;
        acq = hw(&hw_acquire);
        rel = hw(&hw_release);
        fd = client(path);
        ok = fd >= 0 && send_hello(fd) && recv_rsp(fd, 2000, &h1) == 1 && rsp_is(&h1, 0, PVG_SCALER_NOT_READY) &&
             recv_rsp(fd, 2000, &h2) == -1;
        const unsigned da = hw(&hw_acquire) - acq, dl = hw(&hw_release) - rel;
        st.retired = false;
        st.qmu_dev = keep;
        pvg_qvt = &a.vt;
        __atomic_store_n(&hw_refuse, false, __ATOMIC_SEQ_CST);
        snprintf(what, sizeof what, "P-10 %s: hello NOT_READY (0xe00002d8), the connection closed, no transform, "
                 "host work balanced", nr[i].name);
        check(ok && *a.calls == calls && (nr[i].what == 3 ? da == 1 && dl == 0 : da == 0 && dl == 0), what);
        if (fd >= 0) close(fd);
    }
    check(log_has("[uniq-vgpu-ml][scaler][ERROR] hello answered 0xe00002d8"),
          "P-10 a NOT_READY hello is reported [ERROR] with its reason");
    {
        Holder hh = { &st.backing_lock, 600, false };
        pthread_t ht2;
        pthread_create(&ht2, NULL, hold_lock, &hh);
        while (!__atomic_load_n(&hh.locked, __ATOMIC_SEQ_CST)) usleep(1000);
        fd = client(path);
        const int64_t h0 = now_ms();
        ok = fd >= 0 && send_hello(fd) && recv_rsp(fd, 2000, &h1) == 1 && rsp_is(&h1, 0, PVG_SCALER_NOT_READY);
        const int64_t hdt = now_ms() - h0;
        pthread_join(ht2, NULL);
        snprintf(what, sizeof what, "P-10 backing_lock held (a reload): hello NOT_READY after %lld ms (90..400)",
                 (long long)hdt);
        check(ok && hdt >= 90 && hdt <= 400, what);
        if (fd >= 0) close(fd);
    }

    /* P-11 shutdown with an admitted transform outstanding (the stand-in's slow executor) */
    fd = client_ready(path);
    *a.status = (int32_t)0xe00002c7u;
    __atomic_store_n(a.release, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(a.block_ms, 3000, __ATOMIC_SEQ_CST);
    calls = *a.calls;
    rel = hw(&hw_release);
    sent = fd >= 0 && send_req(fd, 60, 0x61, 0x62, tsd);
    for (int i = 0; i < 2000 && !__atomic_load_n(a.in_call, __ATOMIC_SEQ_CST); i++) usleep(1000);
    const bool admitted = __atomic_load_n(a.in_call, __ATOMIC_SEQ_CST) == 1;
    int64_t c0 = now_ms();
    pvg_scaler_close(&st);
    int64_t cdt = now_ms() - c0;
    const bool held = __atomic_load_n(a.in_call, __ATOMIC_SEQ_CST) == 1 && hw(&hw_release) == rel;
    snprintf(what, sizeof what, "P-11 shutdown with a transform in execution: pvg_scaler_close returns after %lld ms "
             "(%d..%d), no listener, the socket file removed; the transform still in execution and its host work NOT "
             "released (custody)", (long long)cdt, PVG_SCALER_STOP_MS - 10, PVG_SCALER_STOP_MS + 300);
    check(sent && admitted && cdt >= PVG_SCALER_STOP_MS - 10 && cdt < PVG_SCALER_STOP_MS + 300 && held && !st.scaler &&
          lstat(path, &sb) != 0 && client(path) < 0, what);
    check(log_has("[uniq-vgpu-ml][scaler][ERROR] a transform is still in execution"),
          "P-11 reported [ERROR]: the transform keeps the Session until it ends (the stop phase's quiesce waits for it)");
    __atomic_store_n(a.release, 1, __ATOMIC_SEQ_CST);
    int gr = fd >= 0 ? recv_rsp(fd, 2000, &h1) : 0;
    int eof2 = gr == 1 ? recv_rsp(fd, 2000, &h2) : 0;
    for (int i = 0; i < 1000 && hw(&hw_release) == rel; i++) usleep(1000);
    check(gr == 1 && rsp_is(&h1, 60, (int32_t)0xe00002c7u) && eof2 == -1 && hw(&hw_release) == rel + 1 &&
          *a.calls == calls + 1, "P-11 the executor returns: its host work released then, the device gets the "
          "executor's own answer (seq 60, 0xe00002c7) and the close");
    if (fd >= 0) close(fd);
    __atomic_store_n(a.block_ms, 0, __ATOMIC_SEQ_CST);

    /* P-12 reload with an admitted transform outstanding */
    pvg_scaler_open(&st);
    fd = st.scaler ? client_ready(path) : -1;
    *a.status = 0;
    __atomic_store_n(a.release, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(a.block_ms, 3000, __ATOMIC_SEQ_CST);
    calls = *a.calls;
    rel = hw(&hw_release);
    qmu_session *const live = st.qmu_dev;
    sent = fd >= 0 && send_req(fd, 70, 0x71, 0x72, tsd);
    for (int i = 0; i < 2000 && !__atomic_load_n(a.in_call, __ATOMIC_SEQ_CST); i++) usleep(1000);
    c0 = now_ms();
    int rr = pvg_backend_reload(&st, "/nonexistent-l157-r2/libmlapi.so", 0);
    cdt = now_ms() - c0;
    snprintf(what, sizeof what, "P-12 reload with a transform in execution: %d (want -EBUSY) after %lld ms (%d..%d), "
             "refused before any teardown: the Session unchanged, the host work still held, last_reload_error '%.80s'",
             rr, (long long)cdt, PVG_SCALER_DRAIN_MS - 10, PVG_SCALER_DRAIN_MS + 400, st.last_reload_error);
    check(sent && rr == -EBUSY && cdt >= PVG_SCALER_DRAIN_MS - 10 && cdt < PVG_SCALER_DRAIN_MS + 400 &&
          st.qmu_dev == live && __atomic_load_n(a.in_call, __ATOMIC_SEQ_CST) == 1 && hw(&hw_release) == rel &&
          strstr(st.last_reload_error, "scaler transform") && log_has("refused before any teardown"), what);
    __atomic_store_n(a.release, 1, __ATOMIC_SEQ_CST);
    gr = fd >= 0 ? recv_rsp(fd, 2000, &h1) : 0;
    check(gr == 1 && rsp_is(&h1, 70, 0) && hw(&hw_release) == rel + 1 && *a.calls == calls + 1,
          "P-12 the transform then completes with its own answer (seq 70, 0), its host work released");
    __atomic_store_n(a.block_ms, 0, __ATOMIC_SEQ_CST);
    c0 = now_ms();
    rr = pvg_backend_reload(&st, "/nonexistent-l157-r2/libmlapi.so", 0);
    cdt = now_ms() - c0;
    snprintf(what, sizeof what, "P-12 reload with nothing outstanding: proceeds past the drain to the preload, which "
             "refuses the missing file (%d, want -ENOENT; %lld ms; '%.60s')", rr, (long long)cdt, st.last_reload_error);
    check(rr == -ENOENT && cdt < 300 && strstr(st.last_reload_error, "cannot copy"), what);
    calls = *a.calls;
    sent = fd >= 0 && send_req(fd, 71, 1, 2, tsd);
    check(sent && recv_rsp(fd, 2000, &h1) == 1 && rsp_is(&h1, 71, 0) && *a.calls == calls + 1,
          "P-12 after the reload returns: transforms are served again");

    /* P-13 the drain gate */
    const int dr = pvg_scaler_drain_begin(&st);
    calls = *a.calls;
    acq = hw(&hw_acquire);
    c0 = now_ms();
    sent = fd >= 0 && send_req(fd, 80, 1, 2, tsd);
    gr = sent ? recv_rsp(fd, 2000, &h1) : 0;
    cdt = now_ms() - c0;
    snprintf(what, sizeof what, "P-13 the gate closed (a reload in progress): a request answers 0xe00002d8 after %lld "
             "ms (< 60, no lock wait), no executor call, no host work", (long long)cdt);
    check(dr == 0 && gr == 1 && rsp_is(&h1, 80, PVG_SCALER_NOT_READY) && cdt < 60 && *a.calls == calls &&
          hw(&hw_acquire) == acq, what);
    ok = fd >= 0 && send_hello(fd) && recv_rsp(fd, 2000, &h1) == 1 && rsp_is(&h1, 0, PVG_SCALER_NOT_READY) &&
         recv_rsp(fd, 2000, &h2) == -1;
    check(ok, "P-13 the gate closed: a hello answers NOT_READY and closes the connection");
    if (fd >= 0) close(fd);
    pvg_scaler_drain_end(&st);
    fd = client_ready(path);
    sent = fd >= 0 && send_req(fd, 1, 1, 2, tsd);
    check(sent && recv_rsp(fd, 2000, &h1) == 1 && rsp_is(&h1, 1, 0) && *a.calls == calls + 1,
          "P-13 the gate reopened: hello READY, a transform served");
    pvg_scaler_close(&st);
    check(fd >= 0 && recv_rsp(fd, 2000, &h1) == -1 && !st.scaler, "P-13 close: the connection closed, no listener");
    if (fd >= 0) close(fd);

    /* P-14 the admission throws (a child process; see part_admission_fault) */
    part_admission_fault(&a, path);

    /* P-15 / P-16 the real stop orchestration with a transform in execution (see stop_route) */
    stop_route(&a, path, 0);
    stop_route(&a, path, 1);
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
