/* panel-owner-test - PANEL-HANDOVER-01: the display-owner file and the control-socket primitives (panel-owner.c).
 *
 * Production panel-owner.c is linked in; the peers are this test's own unix-socket servers (threads) in a temporary
 * directory.  No qdev-host instance, DRM device or guest.
 *
 * Contract (the oracle): the owner interface (coordinator brief L84, v-aux #vaux-1796547242-3359829): display-owner is
 * one line "<vmid>" or "none", written atomically (temporary file + rename); the vmid -> control socket mapping follows
 * the unit convention (pve/qdev_pve.py: /run/qdev-host/<vmid>-<devid>/control.sock) and is overridable.  POSIX
 * rename(2): the new name refers to the new file atomically; an open descriptor of the replaced file still reads it.
 *
 *   PO-01 write "102": content "102\n", mode 0644, no temporary file left; read gives "102"
 *   PO-02 replacement is atomic: a reader holding the old file still reads "102\n", a new open reads "103\n", new inode
 *   PO-03 "none" (NULL or ""): content "none\n", read gives ""
 *   PO-04 a missing file reads as none; malformed content is -EINVAL
 *   PO-05 clear_if: another owner is left alone (1); the named owner becomes "none" (0)
 *   PO-06 a write into a missing directory fails (-ENOENT) and leaves nothing
 *   PO-07 id validity
 *   PO-08 id derivation: explicit, control-socket directory, VM name, none
 *   PO-09 request: no socket file -ENOENT; a socket with no listener -ECONNREFUSED; a silent peer -ETIMEDOUT within the
 *         bound; an answering peer's line
 *   PO-10 resolve: of the sockets matching the template, the one answering "owner"/"standby"; none -ENOENT; two -EEXIST;
 *         a bad id -EINVAL
 *   PO-11 (R2) a publication by the new holder inside the old holder's clear_if (between its read and its replacement)
 *         survives: the record ends with the new holder (audit HOLD 20261206T094409Z finding 1: the compare-and-clear is
 *         one step against every other writer, not only each file image atomic)
 *   PO-12 (R3, audit HOLD 20261206T102321Z: the start's wait has one bound) a writer that finds the lock held elsewhere
 *         gives up after its bound (about 1 s, -ETIMEDOUT), the record untouched; it writes once the lock is free
 *   PO-13 (R3) resolve's timeout bounds the whole resolution: two silent sockets of one VM share it
 *   PO-14 (L124 PANEL-FAILOVER-01) the history "<file>.history": most recent owner first, each once, capped
 *   PO-15 the ring: the ids of v-aux-seat status's "guests:" line in order; none without it; a hanging command is
 *         killed at the bound (-ETIMEDOUT)
 *   PO-16 the ring command remains bounded and is reaped after it closes stdout or fills the output buffer and hangs
 *   PO-17 the immediately previous owner has priority only while it is in the ring and answers; otherwise the next
 *         ring guest wins, even when an older previous owner is in the ring and answers.
 *   PO-18 (R2, audit HOLD 20261208T062222Z finding 3) "panel take notify": taken / not sent (no listener, a full
 *         backlog) / refused (a first "err" without a possible active take) / failed clean ("accepted", "err clean:") /
 *         pending (an active take, sent and unanswered,
 *         "accepted" without a terminal in time or closed, an unproven "err", an unknown line), each within its bound;
 *         the failover asks the ring's next only after unsent, refused or failed clean; pending ends it, nobody else asked
 *   PO-19 (R2, mixed versions) an instance without the verb ("err usage") is asked once more with the legacy "panel
 *         take": taken; refused only for an "err" that shows no take began (then the next); else pending
 *   PO-18m..o and PO-18/19 failover controls: an already-running take, startup take or hand-back is pending in both
 *         protocols; failover never asks the next candidate merely because its own take was refused as busy
 *   PO-20 (take-present R7, L124 review F1) resolve: a peer that answers "panel status" only with the interim
 *         "waiting: ..." line is -ETIMEDOUT (live, in a transition); a socket nobody listens on and a silent peer stay
 *         -ENOENT (absent, PH-48); "waiting: ..." then "standby" resolves, and panel_request returns the final line.
 *         PO-20c: several interim lines, then the final: all skipped
 *   PO-21 failover: the first candidate waiting: pending, the next never asked.  PO-21b control: the first deaf:
 *         skipped, the next takes (handed)
 *   PO-22 switch: the recorded owner waiting: refused, nothing changed, the target never asked to take
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <dirent.h>
#include <ftw.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include "panel-owner.h"

static int checks, failures;
static void check(bool ok, const char *what, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *what, ...)
{
    va_list ap; va_start(ap, what);
    printf("%s ", ok ? "PASS" : "FAIL"); vprintf(what, ap); printf("\n");
    va_end(ap);
    checks++; failures += !ok;
}
static char dir[256];
static const char *slurp(const char *path)
{
    static char buf[128];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return "(missing)";
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    buf[n > 0 ? n : 0] = 0;
    return buf;
}
static void put(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0 || write(fd, s, strlen(s)) != (ssize_t)strlen(s)) { perror(path); exit(2); }
    close(fd);
}
static int tmp_files(const char *d)
{
    int n = 0;
    DIR *dd = opendir(d);
    for (struct dirent *e; dd && (e = readdir(dd));) n += strstr(e->d_name, ".tmp") != NULL;
    if (dd) closedir(dd);
    return n;
}
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

/* ------------------------------------------------------------------ PO-11: a publication inside a clear (rename wrap)
 * The test links with -Wl,--wrap=rename.  When armed, the first rename onto race_file (the clear's replacement of the
 * record) starts the competing publisher - another process, as the new holder is (its own pid, so its own temporary
 * file) - and lets it run 300 ms before the replacement goes on. */
static const char *race_file;
static bool race_armed, race_ran, race_before;
static int race_r = -1;
static pid_t race_pid = -1;
int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    if (race_armed && race_file && !strcmp(to, race_file)) {
        race_armed = false; race_ran = true;
        fflush(NULL);
        race_pid = fork();
        if (race_pid == 0) {                       /* 103 took the panel: publishes */
            closefrom(3);                          /* a separate process has none of this one's descriptors (the clear's
                                                    * lock among them: flock belongs to the open file description) */
            _exit(panel_owner_write(race_file, "103") == 0 ? 0 : 1);
        }
        usleep(300 * 1000);
        int st;
        race_before = race_pid > 0 && waitpid(race_pid, &st, WNOHANG) == race_pid;
        if (race_before) { race_r = WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1; race_pid = -1; }
    }
    return __real_rename(from, to);
}
static void race_join(void)
{
    int st;
    if (race_pid > 0 && waitpid(race_pid, &st, 0) == race_pid) race_r = WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
    race_pid = -1;
}

/* ------------------------------------------------------------------ peers */
/* no answer: read the line, never reply (an answer that is only a "waiting: " interim line: that line, then nothing
 * more for 1.5 s, as no answer).  takes: a panel instance ("standby"; its takes counted); notify: its lines to
 * "panel take notify" (default "accepted", "ok taken ..."); hold_ms: the connection kept open that long after the
 * answer; fill: after its first answer the peer stops accepting and fills its own backlog (a connect then waits) */
typedef struct {
    int fd; const char *answer; int *takes; const char *notify; int hold_ms; bool fill; char path[300];
    const char *legacy; int *ltakes;               /* PO-19: its answer to the legacy "panel take" ("": none), counted */
} peer_t;
static void fill_backlog(const char *path)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    memcpy(a.sun_path, path, strlen(path) + 1);
    for (int i = 0; i < 64; i++) {                 /* listen(8): 9 pending fill it; the descriptors stay open */
        int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (s < 0) return;
        if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0 && errno == EAGAIN) { close(s); return; }
    }
}
static void *peer_main(void *arg)
{
    peer_t *p = arg;
    for (;;) {
        int c = accept(p->fd, NULL, NULL);
        if (c < 0) return NULL;
        char buf[256]; size_t n = 0;
        while (n < sizeof(buf) - 1) {
            ssize_t r = read(c, buf + n, 1);
            if (r <= 0 || buf[n] == '\n') break;
            n++;
        }
        buf[n] = 0;
        const char *answer = p->answer;
        if (p->takes && !strcmp(buf, "panel status")) answer = "standby";
        if (p->takes && !strcmp(buf, "panel take")) {
            __atomic_add_fetch(p->ltakes ? p->ltakes : p->takes, 1, __ATOMIC_SEQ_CST);
            answer = p->legacy ? (*p->legacy ? p->legacy : NULL) : "ok taken 64x48@60";
        }
        bool take = p->takes && !strcmp(buf, "panel take notify");
        if (take) {                                /* R2: the failover's verb (qdev-host's answer) */
            __atomic_add_fetch(p->takes, 1, __ATOMIC_SEQ_CST);
            answer = p->notify ? p->notify : "accepted\nok taken 64x48@60";
        }
        if (p->fill) fill_backlog(p->path);        /* before its answer: the next connect finds the backlog full */
        if (answer) { char line[300]; int len = snprintf(line, sizeof(line), "%s\n", answer); (void)!write(c, line, (size_t)len); }
        if (!answer || (!strncmp(answer, "waiting: ", 9) && !strchr(answer, '\n')))
            usleep(1500 * 1000);                   /* silent, or the interim line only: no final line in time */
        if (take && p->hold_ms) usleep((useconds_t)p->hold_ms * 1000);   /* the take's connection held open */
        close(c);
        if (p->fill) for (;;) pause();             /* never accepts again */
    }
}
static const char *peer_legacy;                    /* PO-19: the next peer_start2's legacy answer and counter */
static int *peer_ltakes;
static void peer_start2(const char *path, const char *answer, int *takes, const char *notify, int hold_ms, bool fill);
static void peer_start(const char *path, const char *answer, int *takes) { peer_start2(path, answer, takes, NULL, 0, false); }
static void peer_start2(const char *path, const char *answer, int *takes, const char *notify, int hold_ms, bool fill)
{
    char d[300];
    snprintf(d, sizeof(d), "%s", path);
    *strrchr(d, '/') = 0;
    mkdir(d, 0750);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(a.sun_path)) { fprintf(stderr, "%s: too long\n", path); exit(2); }
    memcpy(a.sun_path, path, strlen(path) + 1);
    peer_t *p = calloc(1, sizeof(*p));
    p->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    unlink(path);
    if (p->fd < 0 || bind(p->fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(p->fd, 8) < 0) { perror(path); exit(2); }
    p->answer = answer; p->takes = takes; p->notify = notify; p->hold_ms = hold_ms; p->fill = fill;
    snprintf(p->path, sizeof(p->path), "%s", path);
    p->legacy = peer_legacy; p->ltakes = peer_ltakes;
    peer_legacy = NULL; peer_ltakes = NULL;
    pthread_t t;
    pthread_create(&t, NULL, peer_main, p);
    pthread_detach(t);
}
static void peer(const char *path, const char *answer) { peer_start(path, answer, NULL); }
static void dead_socket(const char *path)        /* a socket file nobody listens on (a killed instance's) */
{
    char d[300];
    snprintf(d, sizeof(d), "%s", path);
    *strrchr(d, '/') = 0;
    mkdir(d, 0750);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(a.sun_path)) { fprintf(stderr, "%s: too long\n", path); exit(2); }
    memcpy(a.sun_path, path, strlen(path) + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { perror(path); exit(2); }
    close(fd);
}

/* the test's mkdtemp directory (tmpfs: RAM) is removed at the end, failed runs included; QDEV_TEST_KEEP_DIR=1 keeps it
 * for a post-mortem.  Only a /tmp/panel-owner-test-XXXXXX path is ever removed (the peers' threads only hold sockets) */
static int rm_entry(const char *p, const struct stat *s, int t, struct FTW *f)
{
    (void)s; (void)t; (void)f;
    remove(p);
    return 0;
}
static void rm_test_dir(void)
{
    const char *keep = getenv("QDEV_TEST_KEEP_DIR");
    if (keep && *keep && strcmp(keep, "0")) { printf("test directory kept: %s\n", dir); return; }
    if (strncmp(dir, "/tmp/panel-owner-test-", 22) || strlen(dir) != 28) return;
    nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    snprintf(dir, sizeof(dir), "/tmp/panel-owner-test-XXXXXX");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    char f[300], id[PANEL_ID_MAX];
    snprintf(f, sizeof(f), "%s/display-owner", dir);
    struct stat st;

    /* PO-01 */
    int r = panel_owner_write(f, "102");
    int rr = panel_owner_read(f, id, sizeof(id));
    char content[64]; snprintf(content, sizeof(content), "%s", slurp(f));
    int sr = stat(f, &st), tmps = tmp_files(dir);
    check(r == 0 && !strcmp(content, "102\n") && sr == 0 && (st.st_mode & 0777) == 0644 && tmps == 0 && rr == 0 &&
          !strcmp(id, "102"), "PO-01 write 102: %d, content '102\\n' %s, mode %o, %d temporary files, read %d '%s'", r,
          !strcmp(content, "102\n") ? "yes" : "NO", st.st_mode & 0777, tmps, rr, id);
    /* PO-02 */
    int old = open(f, O_RDONLY | O_CLOEXEC);
    ino_t ino = st.st_ino;
    r = panel_owner_write(f, "103");
    char obuf[16] = { 0 };
    ssize_t on = pread(old, obuf, sizeof(obuf) - 1, 0);
    close(old);
    stat(f, &st);
    snprintf(content, sizeof(content), "%s", slurp(f));
    tmps = tmp_files(dir);
    check(r == 0 && on == 4 && !strcmp(obuf, "102\n") && !strcmp(content, "103\n") && st.st_ino != ino && tmps == 0,
          "PO-02 replacement by rename: the old reader still sees 102 (%s), a new open 103 (%s), inode %s",
          !strcmp(obuf, "102\n") ? "yes" : "NO", !strcmp(content, "103\n") ? "yes" : "NO", st.st_ino != ino ? "new" : "SAME");
    /* PO-03 */
    r = panel_owner_write(f, NULL);
    rr = panel_owner_read(f, id, sizeof(id));
    int r2 = panel_owner_write(f, "");
    snprintf(content, sizeof(content), "%s", slurp(f));
    check(r == 0 && r2 == 0 && !strcmp(content, "none\n") && rr == 0 && id[0] == 0, "PO-03 none: content 'none\\n' %s, "
          "read '%s'", !strcmp(content, "none\n") ? "yes" : "NO", id);
    /* PO-04 */
    char miss[300]; snprintf(miss, sizeof(miss), "%s/absent", dir);
    rr = panel_owner_read(miss, id, sizeof(id));
    check(rr == 0 && id[0] == 0, "PO-04 a missing file reads as none (%d)", rr);
    const char *bad[] = { "1 02\n", "", "\n", "1*2\n", "102\n103\n", "0123456789012345678901234567890123\n", "a/b\n" };
    int nbad = 0;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) { put(miss, bad[i]); nbad += panel_owner_read(miss, id, sizeof(id)) == -EINVAL; }
    put(miss, "104");
    rr = panel_owner_read(miss, id, sizeof(id));
    check(nbad == 7 && rr == 0 && !strcmp(id, "104"), "PO-04 malformed content is -EINVAL (%d of 7); no final newline is "
          "accepted ('%s')", nbad, id);
    unlink(miss);
    /* PO-05 */
    panel_owner_write(f, "103");
    r = panel_owner_clear_if(f, "102");
    snprintf(content, sizeof(content), "%s", slurp(f));
    check(r == 1 && !strcmp(content, "103\n"), "PO-05 clear_if 102 while 103 owns: %d, 103 kept %s", r,
          !strcmp(content, "103\n") ? "yes" : "NO");
    r = panel_owner_clear_if(f, "103");
    snprintf(content, sizeof(content), "%s", slurp(f));
    check(r == 0 && !strcmp(content, "none\n"), "PO-05 clear_if 103: %d, none written %s", r,
          !strcmp(content, "none\n") ? "yes" : "NO");
    /* PO-06 */
    char nodir[300]; snprintf(nodir, sizeof(nodir), "%s/nodir/display-owner", dir);
    r = panel_owner_write(nodir, "102");
    check(r == -ENOENT && tmp_files(dir) == 0, "PO-06 a missing directory: %d", r);
    /* PO-07 */
    check(panel_id_valid("102") && panel_id_valid("vm-1_a.b") && !panel_id_valid("none") && !panel_id_valid("") &&
          !panel_id_valid("a/b") && !panel_id_valid("1 2") && !panel_id_valid("0123456789012345678901234567890123") &&
          panel_id_valid("0123456789012345678901234567890"), "PO-07 id validity");
    /* PO-08 */
    int d1 = panel_id_derive(NULL, "/run/qdev-host/102-gpu0r/control.sock", "VM999-gpu0r", id, sizeof(id));
    char id1[PANEL_ID_MAX]; snprintf(id1, sizeof(id1), "%s", id);
    int d2 = panel_id_derive(NULL, "/tmp/ctl.sock", "VM103-gpu0r", id, sizeof(id));
    char id2[PANEL_ID_MAX]; snprintf(id2, sizeof(id2), "%s", id);
    int d3 = panel_id_derive("201", "/run/qdev-host/102-gpu0r/control.sock", NULL, id, sizeof(id));
    char id3[PANEL_ID_MAX]; snprintf(id3, sizeof(id3), "%s", id);
    int d4 = panel_id_derive(NULL, NULL, "qdev-host", id, sizeof(id));
    int d5 = panel_id_derive("none", NULL, NULL, id, sizeof(id));
    check(d1 == 0 && !strcmp(id1, "102") && d2 == 0 && !strcmp(id2, "103") && d3 == 0 && !strcmp(id3, "201") &&
          d4 == -ENOENT && d5 == -EINVAL, "PO-08 derive: control dir '%s', VM name '%s', explicit '%s', none %d, invalid %d",
          id1, id2, id3, d4, d5);
    /* PO-09 */
    char s1[300], s2[300], s3[300], s4[300], s5[300], s6[300], s7[300], s8[300], rep[PANEL_REPLY_MAX];
    snprintf(s1, sizeof(s1), "%s/300-gpu0r/control.sock", dir);
    r = panel_request(s1, "panel status", rep, sizeof(rep), 500);
    check(r == -ENOENT, "PO-09 no socket file: %d", r);
    dead_socket(s1);
    r = panel_request(s1, "panel status", rep, sizeof(rep), 500);
    check(r == -ECONNREFUSED, "PO-09 a socket with no listener: %d", r);
    snprintf(s2, sizeof(s2), "%s/301-gpu0r/control.sock", dir);
    peer(s2, NULL);
    double t0 = now_ms();
    r = panel_request(s2, "panel status", rep, sizeof(rep), 300);
    double dt = now_ms() - t0;
    check(r == -ETIMEDOUT && dt >= 250 && dt < 900, "PO-09 a silent peer: %d after %.0f ms (bound 300 ms)", r, dt);
    snprintf(s3, sizeof(s3), "%s/302-gpu0r/control.sock", dir);
    peer(s3, "ok taken 2880x1800@60");
    r = panel_request(s3, "panel take", rep, sizeof(rep), 500);
    check(r == 0 && !strcmp(rep, "ok taken 2880x1800@60"), "PO-09 an answering peer: %d '%s'", r, rep);
    /* PO-10 */
    char tmpl[300], path[400];
    snprintf(tmpl, sizeof(tmpl), "%s/%%v-*/control.sock", dir);
    snprintf(s4, sizeof(s4), "%s/310-kb0/control.sock", dir);
    snprintf(s5, sizeof(s5), "%s/310-gpu0r/control.sock", dir);
    snprintf(s6, sizeof(s6), "%s/3100-gpu0r/control.sock", dir);
    peer(s4, "err unknown command (screendump FILE | frame | stats)");
    peer(s5, "standby");
    peer(s6, "owner");                             /* another VM whose id starts with 310 */
    r = panel_resolve(tmpl, "310", path, sizeof(path), 500);
    check(r == 0 && !strcmp(path, s5), "PO-10 resolve 310: %d '%s' (the panel instance, not kb0 or VM 3100)", r, path);
    snprintf(s7, sizeof(s7), "%s/311-kb0/control.sock", dir);
    peer(s7, "err no kms output");
    r = panel_resolve(tmpl, "311", path, sizeof(path), 500);
    int r9 = panel_resolve(tmpl, "312", path, sizeof(path), 500);
    check(r == -ENOENT && r9 == -ENOENT, "PO-10 no panel instance: %d; no socket at all: %d", r, r9);
    snprintf(s8, sizeof(s8), "%s/310-gpu1/control.sock", dir);
    peer(s8, "owner");
    r = panel_resolve(tmpl, "310", path, sizeof(path), 500);
    check(r == -EEXIST, "PO-10 two panel instances of one VM: %d", r);
    r = panel_resolve(tmpl, "../x", path, sizeof(path), 500);
    check(r == -EINVAL, "PO-10 a bad id: %d", r);
    snprintf(tmpl, sizeof(tmpl), "%s/%%v-gpu0r/control.sock", dir);
    r = panel_resolve(tmpl, "310", path, sizeof(path), 500);
    check(r == 0 && !strcmp(path, s5), "PO-10 an explicit template (%%v-gpu0r): %d '%s'", r, path);

    /* PO-11 (R2, audit finding 1): the old holder's clear_if and the new holder's publication interleave.  The clear has
     * read "102" and is about to replace the record with "none" (its rename, held 300 ms by the wrap below) while 103,
     * which holds the panel now, publishes.  The record must end "103": a clear never erases a later owner. */
    panel_owner_write(f, "102");
    race_file = f; race_armed = true;
    r = panel_owner_clear_if(f, "102");
    race_join();
    snprintf(content, sizeof(content), "%s", slurp(f));
    rr = panel_owner_read(f, id, sizeof(id));
    tmps = tmp_files(dir);
    check(race_ran && race_r == 0 && rr == 0 && !strcmp(id, "103") && tmps == 0, "PO-11 clear_if(102) racing 103's "
          "publication: the record ends '%s' (103 expected; publication %s the clear's replacement, its result %d), "
          "clear_if %d, %d temporary files", id, race_before ? "finished before" : "waited for", race_r, r, tmps);

    /* PO-12 (R3, audit R2 qualification: the bound of the start's wait): a writer that finds the sidecar lock held by
     * another process gives up after its bound (about 1 s) with -ETIMEDOUT and leaves the record alone */
    char lockf[320];
    snprintf(lockf, sizeof(lockf), "%s.lock", f);
    panel_owner_write(f, "105");
    int pp[2];
    if (pipe(pp) < 0) { perror("pipe"); return 2; }
    fflush(NULL);
    pid_t holder = fork();
    if (holder == 0) {                             /* another process holds the lock for 2.5 s */
        int lf = open(lockf, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (lf < 0 || flock(lf, LOCK_EX) < 0) _exit(1);
        (void)!write(pp[1], "L", 1);
        usleep(2500 * 1000);
        _exit(0);
    }
    char ch = 0;
    (void)!read(pp[0], &ch, 1);
    close(pp[0]); close(pp[1]);
    t0 = now_ms();
    r = panel_owner_write(f, "106");
    dt = now_ms() - t0;
    rr = panel_owner_read(f, id, sizeof(id));
    check(ch == 'L' && r == -ETIMEDOUT && dt >= 900 && dt < 2000 && rr == 0 && !strcmp(id, "105"), "PO-12 the lock held "
          "elsewhere for 2.5 s: the write gives up after %.0f ms (%d, -ETIMEDOUT expected), the record still '%s'", dt, r,
          id);
    waitpid(holder, NULL, 0);
    r = panel_owner_write(f, "106");
    rr = panel_owner_read(f, id, sizeof(id));
    check(r == 0 && rr == 0 && !strcmp(id, "106"), "PO-12 once the lock is free the write succeeds (%d, '%s')", r, id);

    /* PO-13 (R3, same qualification): resolve's timeout bounds the whole resolution - two silent sockets of one VM share
     * it, each probe gets what is left */
    char s9[300], s10[300];
    snprintf(s9, sizeof(s9), "%s/320-gpu0r/control.sock", dir);
    snprintf(s10, sizeof(s10), "%s/320-gpu1/control.sock", dir);
    peer(s9, NULL);
    peer(s10, NULL);
    snprintf(tmpl, sizeof(tmpl), "%s/%%v-*/control.sock", dir);
    t0 = now_ms();
    r = panel_resolve(tmpl, "320", path, sizeof(path), 500);
    dt = now_ms() - t0;
    check(r < 0 && dt >= 450 && dt < 800, "PO-13 two silent sockets: resolve gives up after %.0f ms (%d; bound 500 ms for "
          "the whole resolution)", dt, r);

    /* PO-14 (L124 PANEL-FAILOVER-01) the history: every write naming an id puts it first, once; "none" adds nothing;
     * at most PANEL_HISTORY_MAX, the oldest dropped */
    char hf[300], hist[PANEL_HISTORY_MAX][PANEL_ID_MAX];
    snprintf(hf, sizeof(hf), "%s/hist-owner", dir);
    int hn0 = panel_owner_history(hf, hist, PANEL_HISTORY_MAX);
    panel_owner_write(hf, "201"); panel_owner_write(hf, "202"); panel_owner_write(hf, NULL);
    panel_owner_write(hf, "201"); panel_owner_write(hf, "203");
    int hn = panel_owner_history(hf, hist, PANEL_HISTORY_MAX);
    check(hn0 == 0 && hn == 3 && !strcmp(hist[0], "203") && !strcmp(hist[1], "201") && !strcmp(hist[2], "202") &&
          tmp_files(dir) == 0, "PO-14 history after 201 202 none 201 203: %d ids '%s %s %s' (none before: %d)", hn,
          hn > 0 ? hist[0] : "", hn > 1 ? hist[1] : "", hn > 2 ? hist[2] : "", hn0);
    for (int i = 0; i < PANEL_HISTORY_MAX + 4; i++) {
        char idn[16];
        snprintf(idn, sizeof(idn), "%d", 300 + i);
        panel_owner_write(hf, idn);
    }
    hn = panel_owner_history(hf, hist, PANEL_HISTORY_MAX);
    check(hn == PANEL_HISTORY_MAX && !strcmp(hist[0], "319") && !strcmp(hist[PANEL_HISTORY_MAX - 1], "304"),
          "PO-14 history capped at %d: %d ids, first '%s', last '%s'", PANEL_HISTORY_MAX, hn, hn ? hist[0] : "",
          hn ? hist[hn - 1] : "");

    /* PO-15 the ring: v-aux-seat status's "guests:" line, in its order (its trailing space included); no such line or
     * no command: 0; a command that does not end within the bound: -ETIMEDOUT at the bound (killed) */
    char ring[8][PANEL_ID_MAX];
    int rn = panel_ring("printf 'active guest: 102\\nmode: auto\\nguests: 102 104 \\nswitch command: x\\n'", ring, 8, 2000);
    check(rn == 2 && !strcmp(ring[0], "102") && !strcmp(ring[1], "104"), "PO-15 ring of v-aux-seat status: %d '%s %s'", rn,
          rn > 0 ? ring[0] : "", rn > 1 ? ring[1] : "");
    int rn2 = panel_ring("printf 'mode: auto\\n'", ring, 8, 2000), rn3 = panel_ring("", ring, 8, 2000),
        rn4 = panel_ring("exit 3", ring, 8, 2000), rn5 = panel_ring("printf 'guests: \\n'", ring, 8, 2000);
    check(rn2 == 0 && rn3 == 0 && rn4 == 0 && rn5 == 0, "PO-15 no guests line %d, no command %d, a failing command %d, "
          "an empty line %d", rn2, rn3, rn4, rn5);
    t0 = now_ms();
    int rn6 = panel_ring("sleep 5; echo 'guests: 1'", ring, 8, 300);
    dt = now_ms() - t0;
    check(rn6 == -ETIMEDOUT && dt >= 290 && dt < 800, "PO-15 a ring command that hangs: %d after %.0f ms (bound 300)", rn6, dt);

    /* PO-16: EOF and a full output buffer are not proof that the child has exited.  Each command records its PID and
     * execs sleep so the test can assert that panel_ring both returns at the deadline and reaps the actual child. */
    char pidpath[300], command[1024];
    snprintf(pidpath, sizeof(pidpath), "%s/ring-child", dir);
    snprintf(command, sizeof(command), "printf '%%s\\n' \"$$\" > '%s'; exec 1>&-; exec sleep 1.5", pidpath);
    t0 = now_ms();
    int rn7 = panel_ring(command, ring, 8, 300);
    dt = now_ms() - t0;
    pid_t pid7 = (pid_t)strtol(slurp(pidpath), NULL, 10);
    errno = 0;
    bool gone7 = pid7 > 1 && kill(pid7, 0) < 0 && errno == ESRCH;
    check(rn7 == -ETIMEDOUT && dt >= 290 && dt < 1000 && gone7,
          "PO-16 closed stdout then hung: %d after %.0f ms, child %ld reaped %d", rn7, dt, (long)pid7, gone7);

    snprintf(command, sizeof(command), "printf '%%s\\n' \"$$\" > '%s'; printf '%%04095d' 0; exec sleep 1.5", pidpath);
    t0 = now_ms();
    int rn8 = panel_ring(command, ring, 8, 300);
    dt = now_ms() - t0;
    pid_t pid8 = (pid_t)strtol(slurp(pidpath), NULL, 10);
    errno = 0;
    bool gone8 = pid8 > 1 && kill(pid8, 0) < 0 && errno == ESRCH;
    check(rn8 == -ETIMEDOUT && dt >= 290 && dt < 1000 && gone8,
          "PO-16 filled output then hung: %d after %.0f ms, child %ld reaped %d", rn8, dt, (long)pid8, gone8);

    /* PO-17: the owner decision specifies the immediate predecessor, not the most recent eligible history entry.
     * The peers answer real control sockets; their take counts observe the selected guest. */
    char f16[3][300], sock16[300], msg16[1024];
    int take104 = 0, take105 = 0, take120 = 0;
    snprintf(sock16, sizeof(sock16), "%s/104-gpu0r/control.sock", dir); peer_start(sock16, NULL, &take104);
    snprintf(sock16, sizeof(sock16), "%s/105-gpu0r/control.sock", dir); peer_start(sock16, NULL, &take105);
    snprintf(sock16, sizeof(sock16), "%s/120-gpu0r/control.sock", dir); peer_start(sock16, NULL, &take120);
    for (int i = 0; i < 3; i++) snprintf(f16[i], sizeof(f16[i]), "%s/failover-%d", dir, i);
    snprintf(tmpl, sizeof(tmpl), "%s/%%v-*/control.sock", dir);
    int setup = panel_owner_write(f16[0], "105");
    setup |= panel_owner_write(f16[0], "120");
    setup |= panel_owner_write(f16[0], "103");
    setup |= panel_owner_clear_if(f16[0], "103");
    int online120 = panel_resolve(tmpl, "120", path, sizeof(path), 500);
    r = panel_failover(f16[0], tmpl, "printf 'guests: 104 105\\n'", "103", false, 4000, msg16, sizeof(msg16));
    check(setup == 0 && online120 == 0 && r == PANEL_FAILOVER_HANDED && strstr(msg16, "ok 104 has the panel") &&
          __atomic_load_n(&take104, __ATOMIC_SEQ_CST) == 1 && __atomic_load_n(&take105, __ATOMIC_SEQ_CST) == 0 &&
          __atomic_load_n(&take120, __ATOMIC_SEQ_CST) == 0, "PO-17 immediate predecessor 120 is outside the ring: 104, "
          "not older owner 105, takes (setup %d, 120 online %d, result %d '%s')", setup, online120, r, msg16);

    int before104 = __atomic_load_n(&take104, __ATOMIC_SEQ_CST), before105 = __atomic_load_n(&take105, __ATOMIC_SEQ_CST);
    setup = panel_owner_write(f16[1], "105");
    setup |= panel_owner_write(f16[1], "121");
    setup |= panel_owner_write(f16[1], "103");
    setup |= panel_owner_clear_if(f16[1], "103");
    r = panel_failover(f16[1], tmpl, "printf 'guests: 104 105 121\\n'", "103", false, 4000, msg16, sizeof(msg16));
    check(setup == 0 && r == PANEL_FAILOVER_HANDED && strstr(msg16, "ok 104 has the panel") &&
          __atomic_load_n(&take104, __ATOMIC_SEQ_CST) == before104 + 1 &&
          __atomic_load_n(&take105, __ATOMIC_SEQ_CST) == before105, "PO-17 immediate predecessor 121 is in the ring but "
          "offline: 104, not older owner 105, takes (setup %d, result %d '%s')", setup, r, msg16);

    before104 = __atomic_load_n(&take104, __ATOMIC_SEQ_CST); before105 = __atomic_load_n(&take105, __ATOMIC_SEQ_CST);
    setup = panel_owner_write(f16[2], "105");
    setup |= panel_owner_write(f16[2], "103");
    setup |= panel_owner_clear_if(f16[2], "103");
    r = panel_failover(f16[2], tmpl, "printf 'guests: 104 105\\n'", "103", false, 4000, msg16, sizeof(msg16));
    check(setup == 0 && r == PANEL_FAILOVER_HANDED && strstr(msg16, "ok 105 has the panel") &&
          __atomic_load_n(&take104, __ATOMIC_SEQ_CST) == before104 &&
          __atomic_load_n(&take105, __ATOMIC_SEQ_CST) == before105 + 1, "PO-17 eligible immediate predecessor 105 "
          "takes before ring successor 104 (setup %d, result %d '%s')", setup, r, msg16);

    /* PO-18 (L124 PANEL-FAILOVER-01 R2, audit HOLD 20261208T062222Z finding 3): panel_take_notify tells a take that
     * was not sent, refused, taken, failed clean, or that may still go on; the failover asks the next candidate only
     * after a proven terminal outcome.  The peers are socket servers that answer as qdev-host's control socket does. */
    {
        char s18[300], rep18[PANEL_REPLY_MAX], m18[1024];
        bool acc = false;
        double t18;
        static const struct { const char *name, *lines; int hold, want; bool acc; } cases[] = {
            { "a", "accepted\nok taken 64x48@60", 0, PANEL_TAKE_TAKEN, true },
            { "b", "ok taken 64x48@60", 0, PANEL_TAKE_TAKEN, false },          /* the owner already: no transition */
            { "c", "err usage: panel take | panel release | panel status | panel lease CONNECTOR", 0, PANEL_TAKE_REFUSED,
              false },                                                         /* an instance without the verb */
            { "d", "err busy: a panel release is under way", 0, PANEL_TAKE_REFUSED, false },
            { "e", "accepted\nerr clean: mode set refused on eDP-1 (see the kms log); the panel is released", 0,
              PANEL_TAKE_FAILED, true },
            { "f", "accepted\nerr mode set refused on eDP-1 (see the kms log); releasing it again failed: crtc-off", 0,
              PANEL_TAKE_PENDING, true },                                      /* not proven clean */
            { "g", "accepted", 0, PANEL_TAKE_PENDING, true },                  /* closed before its terminal */
            { "h", "accepted", 1500, PANEL_TAKE_PENDING, true },               /* no terminal in time */
            { "i", "standby", 0, PANEL_TAKE_PENDING, false },                  /* not a take's answer */
            { "m", "err busy: a panel take is under way", 0, PANEL_TAKE_PENDING, false },
            { "n", "err busy: a panel take at start is under way", 0, PANEL_TAKE_PENDING, false },
            { "o", "err busy: a panel hand-back is under way", 0, PANEL_TAKE_PENDING, false },
            { "p", "err busy: a panel lease is under way", 0, PANEL_TAKE_REFUSED, false },
        };
        int takes18[sizeof(cases) / sizeof(cases[0])] = { 0 };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            snprintf(s18, sizeof(s18), "%s/n18%s/control.sock", dir, cases[i].name);
            peer_start2(s18, NULL, &takes18[i], cases[i].lines, cases[i].hold, false);
            t18 = now_ms();
            r = panel_take_notify(s18, 300, 600, rep18, sizeof(rep18), &acc);
            t18 = now_ms() - t18;
            check(r == cases[i].want && acc == cases[i].acc && t18 < 700 && takes18[i] == 1,
                  "PO-18%s take notify answered '%s': %d (want %d), accepted %d, reply '%s', %.0f ms (bound 600)",
                  cases[i].name, cases[i].lines, r, cases[i].want, acc, rep18, t18);
        }
        snprintf(s18, sizeof(s18), "%s/n18j/control.sock", dir);
        peer(s18, NULL);                               /* reads the request, never answers */
        t18 = now_ms();
        r = panel_take_notify(s18, 300, 600, rep18, sizeof(rep18), &acc);
        t18 = now_ms() - t18;
        check(r == PANEL_TAKE_PENDING && !acc && t18 >= 290 && t18 < 700, "PO-18j a request sent and not answered: %d "
              "(want pending), '%s', %.0f ms", r, rep18, t18);
        snprintf(s18, sizeof(s18), "%s/n18k/control.sock", dir);
        dead_socket(s18);
        r = panel_take_notify(s18, 300, 600, rep18, sizeof(rep18), &acc);
        int r2 = panel_take_notify("/nonexistent-l124/control.sock", 300, 600, rep18, sizeof(rep18), &acc);
        check(r == PANEL_TAKE_UNSENT && r2 == PANEL_TAKE_UNSENT, "PO-18k no listener %d, no socket %d (want unsent)", r,
              r2);
        snprintf(s18, sizeof(s18), "%s/n18l/control.sock", dir);
        {
            char d18[300];
            snprintf(d18, sizeof(d18), "%s/n18l", dir);
            mkdir(d18, 0750);
            struct sockaddr_un a18 = { .sun_family = AF_UNIX };
            memcpy(a18.sun_path, s18, strlen(s18) + 1);
            int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (lfd < 0 || bind(lfd, (struct sockaddr *)&a18, sizeof(a18)) < 0 || listen(lfd, 8) < 0) { perror(s18); exit(2); }
            fill_backlog(s18);                         /* never accepted: a connect waits */
        }
        t18 = now_ms();
        r = panel_take_notify(s18, 300, 600, rep18, sizeof(rep18), &acc);
        t18 = now_ms() - t18;
        check(r == PANEL_TAKE_UNSENT && t18 >= 290 && t18 < 700, "PO-18l a full backlog: %d (want unsent) '%s', %.0f ms",
              r, rep18, t18);

        /* the failover's decisions: ring "guests: A B", the first candidate's outcome, the second's takes */
        static const struct { const char *a, *b, *lines; bool fill; int hold, total, want; const char *msg; int btakes; }
        fo[] = {
            { "130", "131", NULL, true, 0, 4000, PANEL_FAILOVER_HANDED, "ok 131 has the panel", 1 },   /* unsent */
            { "132", "133", "err busy: a panel release is under way", false, 0, 4000, PANEL_FAILOVER_HANDED,
              "ok 133 has the panel", 1 },   /* refused (a usage line instead is PO-19's: one legacy take follows) */
            { "134", "135", "accepted\nerr clean: mode set refused on eDP-1; the panel is released", false, 0, 4000,
              PANEL_FAILOVER_HANDED, "ok 135 has the panel", 1 },                                  /* failed clean */
            { "136", "137", "accepted\nerr mode set refused on eDP-1; releasing it again failed: crtc-off", false, 0,
              4000, PANEL_FAILOVER_PENDING, "pending: ", 0 },                                      /* not clean */
            { "138", "139", "accepted", false, 3000, 2000, PANEL_FAILOVER_PENDING, "pending: 138 accepted the take",
              0 },                                                                                 /* no terminal */
            { "180", "181", "err busy: a panel take is under way", false, 0, 4000, PANEL_FAILOVER_PENDING, "pending:", 0 },
            { "182", "183", "err busy: a panel take at start is under way", false, 0, 4000, PANEL_FAILOVER_PENDING,
              "pending:", 0 },
            { "184", "185", "err busy: a panel hand-back is under way", false, 0, 4000, PANEL_FAILOVER_PENDING,
              "pending:", 0 },
        };
        for (size_t i = 0; i < sizeof(fo) / sizeof(fo[0]); i++) {
            int ta = 0, tb = 0;
            char fa[300], ring18[100], from18[8];
            snprintf(s18, sizeof(s18), "%s/%s-gpu0r/control.sock", dir, fo[i].a);
            peer_start2(s18, NULL, &ta, fo[i].lines, fo[i].hold, fo[i].fill);
            snprintf(s18, sizeof(s18), "%s/%s-gpu0r/control.sock", dir, fo[i].b);
            peer_start(s18, NULL, &tb);
            snprintf(fa, sizeof(fa), "%s/failover-18-%zu", dir, i);
            snprintf(from18, sizeof(from18), "%d", atoi(fo[i].a) - 1);   /* not in the ring: A is its next */
            int su = panel_owner_write(fa, from18) | panel_owner_clear_if(fa, from18);
            snprintf(ring18, sizeof(ring18), "printf 'guests: %s %s\\n'", fo[i].a, fo[i].b);
            t18 = now_ms();
            r = panel_failover(fa, tmpl, ring18, from18, false, fo[i].total, m18, sizeof(m18));
            t18 = now_ms() - t18;
            char rec[PANEL_ID_MAX] = "?";
            panel_owner_read(fa, rec, sizeof(rec));
            check(su == 0 && r == fo[i].want && strstr(m18, fo[i].msg) && __atomic_load_n(&tb, __ATOMIC_SEQ_CST) ==
                  fo[i].btakes && __atomic_load_n(&ta, __ATOMIC_SEQ_CST) == (fo[i].fill ? 0 : 1) &&
                  t18 < fo[i].total + 100 && !rec[0],
                  "PO-18 failover, %s %s: %d (want %d) '%s' in %.0f ms; takes by %s %d, by %s %d (want %d); the record "
                  "'%s' (none: the takers' own)", fo[i].a, fo[i].lines ? fo[i].lines : "(full backlog after its status)",
                  r, fo[i].want, m18, t18, fo[i].a, ta, fo[i].b, tb, fo[i].btakes, rec);
        }
    }

    /* PO-19 (coordinator 2026-12-08, mixed versions: the owner's VM moves to a new package only when the owner allows):
     * an instance without "panel take notify" answers it "err usage"; the same instance is then asked once with the
     * legacy "panel take" within the budget.  Legacy outcomes: "ok taken" taken; an "err" that shows no take began
     * (busy with a release or lease, no --kms, no thread, usage) refused - the next candidate; a busy take/hand-back,
     * any other "err" (the take began: it may hold the panel), or no answer in time: pending - nobody else asked */
    {
        static const char *usage = "err usage: panel take | panel release | panel status | panel lease CONNECTOR";
        static const struct { const char *a, *b, *legacy; int total, want; const char *msg; int btakes; } lg[] = {
            { "170", "171", "ok taken 64x48@60", 4000, PANEL_FAILOVER_HANDED, "ok 170 has the panel", 0 },
            { "172", "173", "err busy: a panel release is under way", 4000, PANEL_FAILOVER_HANDED, "ok 173 has the panel",
              1 },
            { "174", "175", "err mode set refused on eDP-1 (see the kms log); the panel is released", 4000,
              PANEL_FAILOVER_PENDING, "pending: ", 0 },
            { "176", "177", "err drmSetMaster: Permission denied", 4000, PANEL_FAILOVER_PENDING, "pending: ", 0 },
            { "178", "179", "", 1500, PANEL_FAILOVER_PENDING, "pending: ", 0 },   /* no answer in time */
            { "186", "187", "err busy: a panel take is under way", 4000, PANEL_FAILOVER_PENDING, "pending: ", 0 },
            { "188", "189", "err busy: a panel take at start is under way", 4000, PANEL_FAILOVER_PENDING, "pending: ", 0 },
            { "190", "191", "err busy: a panel hand-back is under way", 4000, PANEL_FAILOVER_PENDING, "pending: ", 0 },
        };
        for (size_t i = 0; i < sizeof(lg) / sizeof(lg[0]); i++) {
            int na = 0, la = 0, tb = 0;
            char s19[300], fa[300], ring19[100], from19[8], m19[1024], rec[PANEL_ID_MAX] = "?";
            snprintf(s19, sizeof(s19), "%s/%s-gpu0r/control.sock", dir, lg[i].a);
            peer_legacy = lg[i].legacy; peer_ltakes = &la;
            peer_start2(s19, NULL, &na, usage, 0, false);
            snprintf(s19, sizeof(s19), "%s/%s-gpu0r/control.sock", dir, lg[i].b);
            peer_start(s19, NULL, &tb);
            snprintf(fa, sizeof(fa), "%s/failover-19-%zu", dir, i);
            snprintf(from19, sizeof(from19), "%d", atoi(lg[i].a) - 1);
            int su = panel_owner_write(fa, from19) | panel_owner_clear_if(fa, from19);
            snprintf(ring19, sizeof(ring19), "printf 'guests: %s %s\\n'", lg[i].a, lg[i].b);
            double t19 = now_ms();
            int r19 = panel_failover(fa, tmpl, ring19, from19, false, lg[i].total, m19, sizeof(m19));
            t19 = now_ms() - t19;
            panel_owner_read(fa, rec, sizeof(rec));
            check(su == 0 && r19 == lg[i].want && strstr(m19, lg[i].msg) && na == 1 && la == 1 &&
                  __atomic_load_n(&tb, __ATOMIC_SEQ_CST) == lg[i].btakes && t19 < lg[i].total + 100 && !rec[0],
                  "PO-19 an instance without \"take notify\" (%s), its legacy take answered '%s': %d (want %d) '%s' in "
                  "%.0f ms; notify %d, legacy takes %d (want 1 each); takes by %s %d (want %d)", lg[i].a,
                  *lg[i].legacy ? lg[i].legacy : "(nothing)", r19, lg[i].want, m19, t19, na, la, lg[i].b, tb,
                  lg[i].btakes);
        }
    }

    /* PO-20..22 (take-present R7, L124 review F1; coordinator 2026-12-08: the deferral is signalled, not inferred).
     * qdev-host defers "panel status" while the owner's master may be going and says so at once with the interim line
     * "waiting: ..." (panel-owner.h PANEL_STATUS_WAITING, the exact prefix), then the final owner|standby.  WAITING is a
     * peer that sends that line and nothing more in time: a live instance in a transition.  A deaf or silent socket
     * (no line at all) stays absent, as PH-48 requires */
    {
        char a[300], ft[300], fmsg[1024], rid[PANEL_ID_MAX] = "", rep20[PANEL_REPLY_MAX] = "";
        const char *WAITING = "waiting: a panel take is under way: the panel's master may be going";
        snprintf(tmpl, sizeof(tmpl), "%s/%%v-*/control.sock", dir);
        snprintf(a, sizeof(a), "%s/350-gpu0r/control.sock", dir);
        peer(a, WAITING);                          /* the interim line, then no final line within 1.5 s */
        char b[300], c20[300], d20[300];
        snprintf(b, sizeof(b), "%s/351-gpu0r/control.sock", dir);
        dead_socket(b);
        snprintf(c20, sizeof(c20), "%s/356-gpu0r/control.sock", dir);
        peer(c20, NULL);                           /* silent: reads the line, never answers */
        snprintf(d20, sizeof(d20), "%s/357-gpu0r/control.sock", dir);
        peer(d20, "waiting: a panel release is under way: the panel's master may be going\nstandby");
        double t20 = now_ms();
        int ra = panel_resolve(tmpl, "350", path, sizeof(path), 500);
        double dt20 = now_ms() - t20;
        int rb = panel_resolve(tmpl, "351", path, sizeof(path), 500);
        int rc = panel_resolve(tmpl, "356", path, sizeof(path), 500);
        int rd = panel_resolve(tmpl, "357", path, sizeof(path), 500);
        bool pd = rd == 0 && !strcmp(path, d20);
        int qd = panel_request(d20, "panel status", rep20, sizeof(rep20), 500);
        check(ra == -ETIMEDOUT && dt20 < 900 && rb == -ENOENT && rc == -ENOENT && pd && qd == 0 &&
              !strcmp(rep20, "standby"),
              "PO-20 resolve: a peer that answers only 'waiting: ...' %d after %.0f ms (expected -ETIMEDOUT, %d: live, in a "
              "transition); a socket file nobody listens on %d and a silent peer %d (expected -ENOENT, %d each: absent, "
              "as PH-48); 'waiting: ...' then 'standby' %d (expected 0, its socket) and panel_request '%s' %d (the final "
              "line)", ra, dt20, -ETIMEDOUT, rb, rc, -ENOENT, rd, rep20, qd);
        /* PO-20c (L124 delta review disclosure 1, coordinator 2026-12-08): qdev-host may send more than one interim
         * line (a queued status re-queued across a new owner transition); a status reader skips every one of them and
         * returns the final line - panel_request and panel_resolve.  The server's repeat itself is not reproduced in
         * panel-handover: kx_resume_waiters re-processes the status on the loop before a new transition's thread can
         * publish owner_changing, so the repeat needs a thread/loop interleaving the model cannot pin */
        char e20[300], rep20c[PANEL_REPLY_MAX] = "";
        snprintf(e20, sizeof(e20), "%s/360-gpu0r/control.sock", dir);
        peer(e20, "waiting: a panel take is under way\nwaiting: a panel release is under way\n"
                  "waiting: a panel release is under way\nowner");
        int qe = panel_request(e20, "panel status", rep20c, sizeof(rep20c), 500);
        int re = panel_resolve(tmpl, "360", path, sizeof(path), 500);
        check(qe == 0 && !strcmp(rep20c, "owner") && re == 0 && !strcmp(path, e20),
              "PO-20c three interim 'waiting: ' lines, then 'owner': panel_request %d '%s' (expected 0, 'owner'); "
              "panel_resolve %d (expected 0, its socket)", qe, rep20c, re);
        /* PO-21 failover (record none, from 349): the first candidate 352 answers only 'waiting: ...', the second 353
         * a live standby that would take: pending, 353 never asked */
        int take353 = 0;
        snprintf(a, sizeof(a), "%s/352-gpu0r/control.sock", dir);
        peer(a, WAITING);
        snprintf(a, sizeof(a), "%s/353-gpu0r/control.sock", dir);
        peer_start(a, NULL, &take353);
        snprintf(ft, sizeof(ft), "%s/failover-r7", dir);
        int setup = panel_owner_write(ft, NULL);
        int fr = panel_failover(ft, tmpl, "printf 'guests: 352 353\\n'", "349", false, 4000, fmsg, sizeof(fmsg));
        check(setup == 0 && fr == PANEL_FAILOVER_PENDING && strstr(fmsg, "pending: 352") && !strstr(fmsg, "353") &&
              __atomic_load_n(&take353, __ATOMIC_SEQ_CST) == 0, "PO-21 failover, the first candidate waiting: %d (pending "
              "is %d) '%s'; takes by 353 %d (expected 0)", fr, PANEL_FAILOVER_PENDING, fmsg,
              __atomic_load_n(&take353, __ATOMIC_SEQ_CST));
        /* PO-21b control (PH-48's contract kept): the first candidate 358 deaf (listens, never accepts), the second 359
         * a live standby: 358 skipped, 359 takes - handed */
        int take359 = 0, deaf358 = -1;
        snprintf(a, sizeof(a), "%s/358-gpu0r/control.sock", dir);
        {
            struct sockaddr_un da = { .sun_family = AF_UNIX };
            memcpy(da.sun_path, a, strlen(a) + 1);
            deaf358 = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            char dd[300];
            snprintf(dd, sizeof(dd), "%s/358-gpu0r", dir);
            mkdir(dd, 0750);
            if (deaf358 < 0 || bind(deaf358, (struct sockaddr *)&da, sizeof(da)) < 0 || listen(deaf358, 8) < 0) {
                perror(a); exit(2);
            }
        }
        snprintf(a, sizeof(a), "%s/359-gpu0r/control.sock", dir);
        peer_start(a, NULL, &take359);
        snprintf(ft, sizeof(ft), "%s/failover-r7b", dir);
        setup = panel_owner_write(ft, NULL);
        fr = panel_failover(ft, tmpl, "printf 'guests: 358 359\\n'", "349", false, 4000, fmsg, sizeof(fmsg));
        struct pollfd dp = { .fd = deaf358, .events = POLLIN };
        bool probed358 = poll(&dp, 1, 0) > 0;
        check(setup == 0 && fr == PANEL_FAILOVER_HANDED && strstr(fmsg, "359") && probed358 &&
              __atomic_load_n(&take359, __ATOMIC_SEQ_CST) == 1, "PO-21b failover, the first candidate deaf (probed %d): %d "
              "(handed is %d) '%s'; takes by 359 %d (expected 1)", probed358, fr, PANEL_FAILOVER_HANDED, fmsg,
              __atomic_load_n(&take359, __ATOMIC_SEQ_CST));
        close(deaf358);
        /* PO-22 switch to 355 while the recorded owner 354 answers only 'waiting: ...': refused, nothing changed, 355
         * never asked to take */
        int take355 = 0;
        snprintf(a, sizeof(a), "%s/354-gpu0r/control.sock", dir);
        peer(a, WAITING);
        snprintf(a, sizeof(a), "%s/355-gpu0r/control.sock", dir);
        peer_start(a, NULL, &take355);
        snprintf(ft, sizeof(ft), "%s/switch-r7", dir);
        setup = panel_owner_write(ft, "354");
        int sr = panel_switch(ft, tmpl, "355", 500, 2000, fmsg, sizeof(fmsg));
        int rr22 = panel_owner_read(ft, rid, sizeof(rid));
        check(setup == 0 && sr == PANEL_SWITCH_FAILED && strstr(fmsg, "nothing changed") && strstr(fmsg, "354") &&
              __atomic_load_n(&take355, __ATOMIC_SEQ_CST) == 0 && rr22 == 0 && !strcmp(rid, "354"),
              "PO-22 switch 355, the recorded owner 354 waiting: %d (failed is %d) '%s'; takes by 355 %d (expected 0); "
              "record '%s'", sr, PANEL_SWITCH_FAILED, fmsg, __atomic_load_n(&take355, __ATOMIC_SEQ_CST), rid);
    }

    printf("%d checks, %d failed\n", checks, failures);
    rm_test_dir();
    return failures ? 1 : 0;
}
