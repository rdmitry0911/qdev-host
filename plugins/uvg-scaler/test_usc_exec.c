/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_usc_exec: the uvg-scaler executor client (production usc_exec.c) against a BOUNDARY DOUBLE of the executor.
 * Double scope: only the USC1 socket peer (an AF_UNIX SOCK_SEQPACKET listener in a thread of this process) with a
 * scripted answer per case.  It performs no transform and touches no GPU; nothing here is GPU or E2E evidence.
 * Contract: usc_exec.h (design §4.3 (b)/(4), §4.6; T_ans 250 ms; one outstanding request, SC-VZ-02).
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
        for (;;) {
            usc_exec_req r;
            struct pollfd q = { c, POLLIN, 0 };
            if (poll(&q, 1, 50) <= 0) { if (__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) { close(c); return NULL; } continue; }
            ssize_t n = recv(c, &r, sizeof r, 0);
            if (n <= 0) break;
            pthread_mutex_lock(&d->m);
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
    dbl_set(&d, ANSWER, ANSWER, 0, (int32_t)0xe00002c2u);
    st = usc_exec_call(&x, &t, A);
    check(st == 0xe00002c2u, "T-TX-1 an executor status is passed through (0xe00002c2)");
    dbl_set(&d, ANSWER, ANSWER, 0, (int32_t)0xe00002c7u);
    st = usc_exec_call(&x, &t, A);
    pthread_mutex_lock(&d.m);
    bool seq_ok = d.seqs[0] == 1 && d.seqs[1] == 2 && d.seqs[2] == 3;
    pthread_mutex_unlock(&d.m);
    check(st == 0xe00002c7u && seq_ok, "T-TX-1 seq 1, 2, 3 on one connection");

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
    printf("test_usc_exec: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
