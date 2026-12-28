/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_usc_exec: the uvg-scaler executor client (production usc_exec.c) against a BOUNDARY DOUBLE of the executor.
 * Double scope: only the USC1 socket peer (an AF_UNIX SOCK_SEQPACKET listener in a thread of this process) with a
 * scripted answer per case, to hellos and to requests.  It performs no transform and touches no GPU; nothing here is
 * GPU or E2E evidence.
 * Contract: usc_exec.h (design §4.3 (3) the handshake, (b)/(4), §4.6; T_ans 250 ms; one outstanding request,
 * SC-VZ-02).  T-HS-* are the handshake cases (rework of 20261219T110736Z finding 2).
 */
#define _GNU_SOURCE
#include "usc_exec.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int checks, failures;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("%s: ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
    checks++;
    failures += !ok;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- the double ---- */
enum mode { ANSWER, DELAY, SILENT, CLOSE, BAD_MAGIC, BAD_SEQ, BAD_LEN };
/* its answer to a hello: H_ANSWER the status hello_status (and, as the executor does, the connection closed when it
 * is not READY), after hello_not_ready NOT_READY answers first; H_SILENT none; H_BAD_SEQ a READY with seq 7; H_OLD
 * an executor that predates the handshake (the 0x18-byte datagram is malformed to it: 0xe00002c2 with seq 0, closed) */
enum hmode { H_ANSWER, H_SILENT, H_BAD_SEQ, H_OLD };
typedef struct dbl {
    char path[108];
    int lfd;
    pthread_t th;
    pthread_mutex_t m;
    enum mode mode[16];       /* per received request, in order (the last repeats) */
    int delay_ms;
    int32_t status;
    int nreq;                 /* requests received */
    int max_unanswered;       /* the most requests received while an earlier one was still unanswered */
    usc_exec_req last;
    uint64_t seqs[16];
    enum hmode hmode;
    uint32_t hello_status;
    int hello_not_ready;      /* answer this many hellos NOT_READY before hello_status */
    int nhello;               /* hellos received */
    int req_before_ready;     /* requests received on a connection whose hello was not answered READY */
    usc_exec_hello last_hello;
    int hello_bytes;          /* the last hello's datagram size */
    int stop;
} dbl;

static void *dbl_main(void *arg)
{
    dbl *d = arg;
    for (;;) {
        struct pollfd p = { d->lfd, POLLIN, 0 };
        if (poll(&p, 1, 50) <= 0) { if (__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) return NULL; continue; }
        int c = accept(d->lfd, NULL, NULL);
        if (c < 0) continue;
        int pending = 0;   /* received and not answered */
        int ready = 0;     /* this connection's hello answered READY */
        for (;;) {
            uint8_t buf[sizeof(usc_exec_req) + 16];
            usc_exec_req r;
            struct pollfd q = { c, POLLIN, 0 };
            if (poll(&q, 1, 50) <= 0) { if (__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) { close(c); return NULL; } continue; }
            ssize_t n = recv(c, buf, sizeof buf, MSG_TRUNC);
            if (n <= 0) break;
            if (n == (ssize_t)sizeof(usc_exec_hello)) {
                usc_exec_hello h;
                memcpy(&h, buf, sizeof h);
                pthread_mutex_lock(&d->m);
                d->last_hello = h;
                d->hello_bytes = (int)n;
                d->nhello++;
                enum hmode hm = d->hmode;
                uint32_t hs = d->hello_not_ready > 0 ? USC_IORET_NOT_READY : d->hello_status;
                if (d->hello_not_ready > 0) d->hello_not_ready--;
                pthread_mutex_unlock(&d->m);
                if (hm == H_SILENT) continue;
                usc_exec_rsp a = { USC_EXEC_MAGIC, sizeof a, h.seq, (int32_t)hs };
                if (hm == H_BAD_SEQ) { a.seq = h.seq + 7; a.status = 0; }
                if (hm == H_OLD) { a.seq = 0; a.status = (int32_t)USC_IORET_BAD_ARGUMENT; hs = USC_IORET_BAD_ARGUMENT; }
                send(c, &a, sizeof a, MSG_NOSIGNAL);
                if (hs != USC_EXEC_READY) { close(c); c = -1; break; }
                ready = 1;
                continue;
            }
            memcpy(&r, buf, sizeof r);
            pthread_mutex_lock(&d->m);
            if (!ready) d->req_before_ready++;
            int k = d->nreq < 16 ? d->nreq : 15;
            enum mode md = d->mode[k];
            d->last = r;
            if (d->nreq < 16) d->seqs[d->nreq] = r.seq;
            d->nreq++;
            pending++;
            if (pending > d->max_unanswered) d->max_unanswered = pending;
            int delay = d->delay_ms;
            int32_t st = d->status;
            pthread_mutex_unlock(&d->m);
            if (md == CLOSE) { close(c); c = -1; break; }
            if (md == SILENT) continue;
            if (md == DELAY) usleep((useconds_t)delay * 1000);
            usc_exec_rsp a = { USC_EXEC_MAGIC, sizeof a, r.seq, st };
            if (md == BAD_MAGIC) a.magic = 0x32435355u;
            if (md == BAD_SEQ) a.seq = r.seq + 7;
            size_t len = md == BAD_LEN ? sizeof a - 1 : sizeof a;
            if (md == BAD_LEN) a.len = (uint32_t)len;
            send(c, &a, len, MSG_NOSIGNAL);
            pending--;
        }
        if (c >= 0) close(c);
    }
}

static int dbl_start(dbl *d, const char *dir, int n)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    memset(d, 0, sizeof *d);
    pthread_mutex_init(&d->m, NULL);
    snprintf(d->path, sizeof d->path, "%s/usc-exec-%d-%d.sock", dir, (int)getpid(), n);
    unlink(d->path);
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", d->path);
    d->lfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (d->lfd < 0 || bind(d->lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(d->lfd, 4) < 0) return -1;
    d->status = 0;
    return pthread_create(&d->th, NULL, dbl_main, d);
}
static void dbl_stop(dbl *d)
{
    __atomic_store_n(&d->stop, 1, __ATOMIC_RELEASE);
    pthread_join(d->th, NULL);
    close(d->lfd);
    unlink(d->path);
}
static void dbl_set(dbl *d, enum mode m0, enum mode m1, int delay_ms, int32_t st)
{
    pthread_mutex_lock(&d->m);
    for (int i = 0; i < 16; i++) d->mode[i] = i == 0 ? m0 : m1;
    d->delay_ms = delay_ms;
    d->status = st;
    pthread_mutex_unlock(&d->m);
}
static int dbl_nreq(dbl *d) { pthread_mutex_lock(&d->m); int n = d->nreq; pthread_mutex_unlock(&d->m); return n; }
static void dbl_hello(dbl *d, enum hmode hm, uint32_t status, int not_ready_first)
{
    pthread_mutex_lock(&d->m);
    d->hmode = hm;
    d->hello_status = status;
    d->hello_not_ready = not_ready_first;
    pthread_mutex_unlock(&d->m);
}
static int dbl_nhello(dbl *d) { pthread_mutex_lock(&d->m); int n = d->nhello; pthread_mutex_unlock(&d->m); return n; }

static usc_transform tr(uint32_t s, uint32_t dd)
{
    usc_transform t;
    t.src_id = s; t.dst_id = dd;
    for (unsigned i = 0; i < USC_TSD_LEN; i++) t.tsd[i] = (uint8_t)(i ^ 0x5a);
    return t;
}

/* a listener that appears only after a while (the bounded connect wait) */
typedef struct { const char *dir; int after_ms; dbl *d; } late_arg;
static void *late_main(void *a)
{
    late_arg *l = a;
    usleep((useconds_t)l->after_ms * 1000);
    dbl_start(l->d, l->dir, 99);
    return NULL;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    usc_exec x;
    dbl d;
    usc_transform t = tr(5, 6);
    uint32_t st;
    int64_t t0, el;
    const int A = USC_EXEC_ANSWER_MS, SLACK = 120;

    /* init */
    check(usc_exec_init(&x, "") < 0, "init: an empty path is refused");
    {
        char longp[200];
        memset(longp, 'a', sizeof longp - 1); longp[sizeof longp - 1] = 0;
        check(usc_exec_init(&x, longp) < 0, "init: a path longer than sun_path is refused");
    }

    /* T-TX safety input: an executor that is not there */
    {
        char p[128];
        snprintf(p, sizeof p, "%s/usc-none-%d.sock", dir, (int)getpid());
        unlink(p);
        usc_exec_init(&x, p);
        t0 = now_ms();
        int rc = usc_exec_connect(&x, 0);
        check(rc < 0 && !usc_exec_connected(&x), "connect: no listener, one attempt: refused (%d)", rc);
        t0 = now_ms();
        rc = usc_exec_connect(&x, 300);
        el = now_ms() - t0;
        check(rc < 0 && el >= 280 && el < 300 + SLACK, "connect: no listener, bounded wait 300 ms: refused after %lld ms", (long long)el);
        st = usc_exec_call(&x, &t, A);
        check(st == USC_IORET_NOT_READY, "call while not connected and no listener: 0xe00002d8 (got %#x)", st);
    }
    /* the listener appears within the wait */
    {
        dbl late;
        late_arg la = { dir, 150, &late };
        pthread_t th;
        char p[128];
        snprintf(p, sizeof p, "%s/usc-exec-%d-99.sock", dir, (int)getpid());
        unlink(p);
        usc_exec_init(&x, p);
        pthread_create(&th, NULL, late_main, &la);
        t0 = now_ms();
        int rc = usc_exec_connect(&x, 2000);
        el = now_ms() - t0;
        pthread_join(th, NULL);
        check(rc == 0 && usc_exec_connected(&x) && el >= 140 && el < 1000, "connect: a listener that appears after 150 ms is connected (%lld ms)", (long long)el);
        usc_exec_close(&x);
        dbl_stop(&late);
    }

    /* T-TX-1: normal round trips, exact records, seq 1,2,3 */
    if (dbl_start(&d, dir, 1) != 0) { check(false, "double start"); return 1; }
    usc_exec_init(&x, d.path);
    check(usc_exec_connect(&x, 0) == 0, "connect to the double");
    dbl_set(&d, ANSWER, ANSWER, 0, 0);
    st = usc_exec_call(&x, &t, A);
    check(st == 0, "T-TX-1 call 1: status 0");
    pthread_mutex_lock(&d.m);
    usc_exec_req last = d.last;
    pthread_mutex_unlock(&d.m);
    check(last.magic == USC_EXEC_MAGIC && last.len == 0x1c8 && last.seq == 1 && last.src_id == 5 && last.dst_id == 6 &&
          !memcmp(last.tsd, t.tsd, USC_TSD_LEN), "T-TX-1 the request record: magic 'USC1', len 0x1c8, seq 1, ids 5/6, the TSD bytes");
    check(!memcmp(&last, "USC1", 4), "T-TX-1 magic bytes on the wire are \"USC1\"");
    pthread_mutex_lock(&d.m);
    usc_exec_hello h1 = d.last_hello;
    int hb1 = d.hello_bytes, nh1 = d.nhello, early1 = d.req_before_ready;
    pthread_mutex_unlock(&d.m);
    check(nh1 == 1 && hb1 == 0x18 && h1.magic == USC_EXEC_MAGIC && h1.len == 0x18 && h1.seq == 0 && h1.version == 1 &&
          h1.flags == 0 && early1 == 0 && x.hello_status == USC_EXEC_READY,
          "T-HS-1 connect sent one hello first: 0x18 bytes {USC1, 0x18, seq 0, version 1, flags 0}, answered READY; no "
          "request before it (%d hellos, %d early requests)", nh1, early1);
    dbl_set(&d, ANSWER, ANSWER, 0, (int32_t)0xe00002c2u);
    st = usc_exec_call(&x, &t, A);
    check(st == 0xe00002c2u, "T-TX-1 an executor status is passed through (0xe00002c2)");
    dbl_set(&d, ANSWER, ANSWER, 0, (int32_t)0xe00002c7u);
    st = usc_exec_call(&x, &t, A);
    pthread_mutex_lock(&d.m);
    bool seq_ok = d.seqs[0] == 1 && d.seqs[1] == 2 && d.seqs[2] == 3;
    pthread_mutex_unlock(&d.m);
    check(st == 0xe00002c7u && seq_ok, "T-TX-1 seq 1, 2, 3 on one connection");
    dbl_set(&d, ANSWER, ANSWER, 0, (int32_t)0xe00002cau);   /* QMetal L158 r2: submitted, then failed */
    st = usc_exec_call(&x, &t, A);
    check(st == 0xe00002cau && usc_exec_connected(&x), "T-TX-1 0xe00002ca (kIOReturnIOError) is passed through, the "
          "connection kept");

    /* T-TX-2: no answer within T_ans -> 0xe00002d6; the late answer is drained by the next call; one outstanding */
    pthread_mutex_lock(&d.m); d.nreq = 0; d.max_unanswered = 0; pthread_mutex_unlock(&d.m);
    dbl_set(&d, DELAY, ANSWER, 400, 0);
    t0 = now_ms();
    st = usc_exec_call(&x, &t, A);
    el = now_ms() - t0;
    check(st == USC_IORET_TIMEOUT && el >= A - 5 && el < A + SLACK, "T-TX-2 a 400 ms executor: 0xe00002d6 after %lld ms (T_ans %d)", (long long)el, A);
    dbl_set(&d, ANSWER, ANSWER, 0, 0x0);
    t0 = now_ms();
    st = usc_exec_call(&x, &t, A);
    el = now_ms() - t0;
    check(st == 0 && el < A + SLACK && x.drained == 1, "T-TX-2 the next call drains the late answer, then gets its own (status 0, %lld ms)", (long long)el);
    pthread_mutex_lock(&d.m);
    int mu = d.max_unanswered, nr = d.nreq;
    pthread_mutex_unlock(&d.m);
    check(mu == 1 && nr == 2, "T-TX-1 never two outstanding: the double saw %d requests, at most %d unanswered", nr, mu);

    /* an executor that never answers: the next call also times out and sends nothing */
    pthread_mutex_lock(&d.m); d.nreq = 0; pthread_mutex_unlock(&d.m);
    dbl_set(&d, SILENT, SILENT, 0, 0);
    st = usc_exec_call(&x, &t, A);
    check(st == USC_IORET_TIMEOUT, "T-TX-2 a silent executor: 0xe00002d6");
    t0 = now_ms();
    st = usc_exec_call(&x, &t, A);
    el = now_ms() - t0;
    check(st == USC_IORET_TIMEOUT && dbl_nreq(&d) == 1 && el < A + SLACK,
          "T-TX-2 still unanswered: the next call times out too (%lld ms) and sends nothing (the double has %d request)", (long long)el, dbl_nreq(&d));
    usc_exec_close(&x);
    dbl_stop(&d);

    /* T-TX-3 disconnect: 0xe00002d8 at once; the next call reconnects */
    if (dbl_start(&d, dir, 2) != 0) { check(false, "double start 2"); return 1; }
    usc_exec_init(&x, d.path);
    usc_exec_connect(&x, 0);
    dbl_set(&d, CLOSE, ANSWER, 0, 0);
    t0 = now_ms();
    st = usc_exec_call(&x, &t, A);
    el = now_ms() - t0;
    check(st == USC_IORET_NOT_READY && el < A && !usc_exec_connected(&x),
          "T-TX-3 the executor closes the connection: 0xe00002d8 after %lld ms (before T_ans), connection closed", (long long)el);
    st = usc_exec_call(&x, &t, A);
    check(st == 0 && usc_exec_connected(&x) && x.connects >= 2, "T-TX-3 the next call reconnects and is served (seq restarts)");
    pthread_mutex_lock(&d.m);
    uint64_t s2 = d.last.seq;
    pthread_mutex_unlock(&d.m);
    check(s2 == 1, "T-TX-3 seq starts at 1 on the new connection (%llu)", (unsigned long long)s2);
    check(dbl_nhello(&d) == 2 && d.req_before_ready == 0,
          "T-HS-7 the reconnect sent a hello before its request (%d hellos on 2 connections)", dbl_nhello(&d));
    dbl_stop(&d);
    st = usc_exec_call(&x, &t, A);
    check(st == USC_IORET_NOT_READY, "T-TX-3 the listener is gone: 0xe00002d8");
    t0 = now_ms();
    st = usc_exec_call(&x, &t, A);
    el = now_ms() - t0;
    check(st == USC_IORET_NOT_READY && el < 50, "T-TX-3 still gone: one non-blocking connect attempt, 0xe00002d8 at once (%lld ms)", (long long)el);

    /* malformed answers: protocol error -> 0xe00002d8, connection closed */
    const enum mode bad[] = { BAD_MAGIC, BAD_SEQ, BAD_LEN };
    const char *bn[] = { "a wrong magic", "a wrong seq", "a short record" };
    for (int i = 0; i < 3; i++) {
        if (dbl_start(&d, dir, 3 + i) != 0) { check(false, "double start"); return 1; }
        usc_exec_init(&x, d.path);
        usc_exec_connect(&x, 0);
        dbl_set(&d, bad[i], ANSWER, 0, 0);
        st = usc_exec_call(&x, &t, A);
        check(st == USC_IORET_NOT_READY && !usc_exec_connected(&x) && x.protocol_errors == 1,
              "malformed answer (%s): 0xe00002d8, connection closed", bn[i]);
        st = usc_exec_call(&x, &t, A);
        check(st == 0, "after %s: the next call reconnects and is served", bn[i]);
        usc_exec_close(&x);
        dbl_stop(&d);
    }

    /* ---- T-HS: the handshake (design §4.3 (3)): connect succeeds only on READY ---- */
    /* T-HS-2 reachable but NOT_READY (the Session retired / the entry missing): refused after the bounded wait */
    if (dbl_start(&d, dir, 10) != 0) { check(false, "double start 10"); return 1; }
    dbl_hello(&d, H_ANSWER, USC_IORET_NOT_READY, 0);
    usc_exec_init(&x, d.path);
    t0 = now_ms();
    int rc = usc_exec_connect(&x, 300);
    el = now_ms() - t0;
    check(rc == -EAGAIN && !usc_exec_connected(&x) && x.hello_status == USC_IORET_NOT_READY && dbl_nhello(&d) >= 2 &&
          dbl_nreq(&d) == 0 && el >= 280 && el < 300 + A + SLACK,
          "T-HS-2 hello answered NOT_READY: connect refused (%d, want -EAGAIN) after %lld ms, retried (%d hellos), "
          "nothing else sent", rc, (long long)el, dbl_nhello(&d));
    rc = usc_exec_connect(&x, 0);
    check(rc == -EAGAIN && !usc_exec_connected(&x), "T-HS-2 one attempt (wait 0): refused (%d)", rc);
    st = usc_exec_call(&x, &t, A);
    check(st == USC_IORET_NOT_READY && dbl_nreq(&d) == 0 && !usc_exec_connected(&x),
          "T-HS-2 a call meanwhile: its reconnect's hello is NOT_READY -> 0xe00002d8, nothing sent");
    dbl_stop(&d);
    /* T-HS-3 NOT_READY three times, then READY within the wait */
    if (dbl_start(&d, dir, 11) != 0) { check(false, "double start 11"); return 1; }
    dbl_hello(&d, H_ANSWER, USC_EXEC_READY, 3);
    usc_exec_init(&x, d.path);
    rc = usc_exec_connect(&x, 2000);
    check(rc == 0 && usc_exec_connected(&x) && dbl_nhello(&d) == 4 && x.hello_status == USC_EXEC_READY,
          "T-HS-3 NOT_READY x3 then READY within the wait: connected (%d, %d hellos)", rc, dbl_nhello(&d));
    st = usc_exec_call(&x, &t, A);
    check(st == 0 && dbl_nreq(&d) == 1, "T-HS-3 then served");
    usc_exec_close(&x);
    dbl_stop(&d);
    /* T-HS-4 an executor that predates the handshake: fail closed */
    if (dbl_start(&d, dir, 12) != 0) { check(false, "double start 12"); return 1; }
    dbl_hello(&d, H_OLD, 0, 0);
    usc_exec_init(&x, d.path);
    rc = usc_exec_connect(&x, 0);
    check(rc == -EPROTO && !usc_exec_connected(&x) && x.hello_status == USC_IORET_BAD_ARGUMENT && dbl_nreq(&d) == 0,
          "T-HS-4 a pre-handshake executor (answers the hello 0xe00002c2): refused (%d, want -EPROTO)", rc);
    dbl_stop(&d);
    /* T-HS-8 another status (UNSUPPORTED: a version the executor does not speak) */
    if (dbl_start(&d, dir, 13) != 0) { check(false, "double start 13"); return 1; }
    dbl_hello(&d, H_ANSWER, USC_IORET_UNSUPPORTED, 0);
    usc_exec_init(&x, d.path);
    rc = usc_exec_connect(&x, 0);
    check(rc == -EPROTO && !usc_exec_connected(&x) && x.hello_status == USC_IORET_UNSUPPORTED,
          "T-HS-8 hello answered 0xe00002c7: refused (%d, want -EPROTO), status kept", rc);
    dbl_stop(&d);
    /* T-HS-5 a silent hello: bounded by T_ans */
    if (dbl_start(&d, dir, 14) != 0) { check(false, "double start 14"); return 1; }
    dbl_hello(&d, H_SILENT, 0, 0);
    usc_exec_init(&x, d.path);
    t0 = now_ms();
    rc = usc_exec_connect(&x, 0);
    el = now_ms() - t0;
    check(rc == -ETIMEDOUT && !usc_exec_connected(&x) && el >= A - 5 && el < A + SLACK && x.hello_status == USC_EXEC_HELLO_NONE,
          "T-HS-5 hello unanswered: refused (%d, want -ETIMEDOUT) after %lld ms (T_ans %d)", rc, (long long)el, A);
    t0 = now_ms();
    st = usc_exec_call(&x, &t, A);
    el = now_ms() - t0;
    check(st == USC_IORET_NOT_READY && dbl_nreq(&d) == 0 && el < A + SLACK,
          "T-HS-5 a call: its reconnect's hello unanswered within the call's bound -> 0xe00002d8 (%lld ms), nothing sent",
          (long long)el);
    dbl_stop(&d);
    /* T-HS-6 a malformed hello answer (a wrong seq) */
    if (dbl_start(&d, dir, 15) != 0) { check(false, "double start 15"); return 1; }
    dbl_hello(&d, H_BAD_SEQ, 0, 0);
    usc_exec_init(&x, d.path);
    rc = usc_exec_connect(&x, 0);
    check(rc == -EPROTO && !usc_exec_connected(&x) && x.protocol_errors >= 1 && x.hello_status == USC_EXEC_HELLO_NONE,
          "T-HS-6 hello answered with a wrong seq: refused (%d, want -EPROTO), a protocol error", rc);
    dbl_stop(&d);
    /* T-HS-7 the call-time reconnect: NOT_READY -> 0xe00002d8 and nothing sent, READY -> served */
    if (dbl_start(&d, dir, 16) != 0) { check(false, "double start 16"); return 1; }
    usc_exec_init(&x, d.path);
    rc = usc_exec_connect(&x, 0);
    dbl_set(&d, CLOSE, ANSWER, 0, 0);
    st = usc_exec_call(&x, &t, A);
    check(rc == 0 && st == USC_IORET_NOT_READY && !usc_exec_connected(&x), "T-HS-7 connected, then the executor closes: 0xe00002d8");
    dbl_hello(&d, H_ANSWER, USC_IORET_NOT_READY, 0);
    int nr0 = dbl_nreq(&d), nh0 = dbl_nhello(&d);
    t0 = now_ms();
    st = usc_exec_call(&x, &t, A);
    el = now_ms() - t0;
    check(st == USC_IORET_NOT_READY && dbl_nreq(&d) == nr0 && dbl_nhello(&d) == nh0 + 1 && !usc_exec_connected(&x) && el < A,
          "T-HS-7 the reconnect's hello answered NOT_READY: 0xe00002d8 (%lld ms), the request not sent", (long long)el);
    dbl_hello(&d, H_ANSWER, USC_EXEC_READY, 0);
    st = usc_exec_call(&x, &t, A);
    pthread_mutex_lock(&d.m);
    int early = d.req_before_ready;
    uint64_t sq = d.last.seq;
    pthread_mutex_unlock(&d.m);
    check(st == 0 && dbl_nreq(&d) == nr0 + 1 && early == 0 && sq == 1,
          "T-HS-7 READY again: the next call's reconnect + hello, then its request (seq %llu) served", (unsigned long long)sq);
    usc_exec_close(&x);
    dbl_stop(&d);
    printf("test_usc_exec: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
