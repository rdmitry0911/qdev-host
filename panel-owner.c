/* PANEL-HANDOVER-01: the display-owner file and the control-socket primitives (see panel-owner.h).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include "panel-owner.h"

const char *panel_owner_file(void)
{
    const char *e = getenv("QDEV_PANEL_OWNER_FILE");
    return e && *e ? e : PANEL_OWNER_FILE_DEFAULT;
}

const char *panel_sockets_template(void)
{
    const char *e = getenv("QDEV_PANEL_SOCKETS");
    return e && *e ? e : PANEL_SOCKETS_DEFAULT;
}

bool panel_id_valid(const char *id)
{
    size_t n = id ? strlen(id) : 0;
    if (n == 0 || n >= PANEL_ID_MAX || !strcmp(id, "none")) return false;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.' || c == '-'))
            return false;
    }
    return strcmp(id, ".") && strcmp(id, "..");
}

int panel_owner_read(const char *file, char *id, size_t n)
{
    char buf[PANEL_ID_MAX + 2];
    if (n) id[0] = 0;
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -errno;
    ssize_t got = read(fd, buf, sizeof(buf) - 1);
    int e = errno;
    close(fd);
    if (got < 0) return -e;
    buf[got] = 0;
    if (got > 0 && buf[got - 1] == '\n') buf[--got] = 0;   /* one optional final newline */
    if (!strcmp(buf, "none")) return 0;
    if (!panel_id_valid(buf) || strlen(buf) >= n) return -EINVAL;
    memcpy(id, buf, strlen(buf) + 1);
    return 0;
}

/* one line into file, atomically: "<dir>/.<name>.<pid>.tmp", mode 0644, fsync, rename */
static int replace_line(const char *file, const char *line)
{
    const char *slash = strrchr(file, '/');
    char tmp[4096];
    int len = slash ? snprintf(tmp, sizeof(tmp), "%.*s/.%s.%ld.tmp", (int)(slash - file), file, slash + 1, (long)getpid())
                    : snprintf(tmp, sizeof(tmp), ".%s.%ld.tmp", file, (long)getpid());
    if (len < 0 || (size_t)len >= sizeof(tmp)) return -ENAMETOOLONG;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return -errno;
    size_t ll = strlen(line);
    int e = 0;
    if (fchmod(fd, 0644) < 0) e = errno;           /* the umask must not narrow it: other services read it */
    if (!e && write(fd, line, ll) != (ssize_t)ll) e = errno ? errno : EIO;
    if (!e && fsync(fd) < 0) e = errno;
    if (close(fd) < 0 && !e) e = errno;
    if (!e && rename(tmp, file) < 0) e = errno;
    if (e) { unlink(tmp); return -e; }
    return 0;
}

/* "<file><suffix>" */
static int sidecar(const char *file, const char *suffix, char *path, size_t n)
{
    int len = snprintf(path, n, "%s%s", file, suffix);
    return len < 0 || (size_t)len >= n ? -ENAMETOOLONG : 0;
}

/* R2 (audit HOLD 20261206T094409Z finding 1): every writer of the record holds flock(LOCK_EX) on "<file>.lock";
 * the descriptor (>= 0) or -errno.  Closing it releases the lock (also when the process dies). */
/* R3 (audit HOLD 20261206T102321Z, the bound of the start's wait): the lock is never waited for without a bound -
 * LOCK_EX | LOCK_NB, polled every 5 ms until timeout_ms has passed (at least one attempt), then -ETIMEDOUT */
static double mono_ms(void);
static int owner_lock(const char *file, int timeout_ms)
{
    char path[4096];
    int r = sidecar(file, ".lock", path, sizeof(path));
    if (r < 0) return r;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return -errno;
    double deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : 0);
    while (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        int e = errno;
        if (e == EINTR) continue;
        if (e == EWOULDBLOCK) {
            double left = deadline - mono_ms();
            if (left > 0) { usleep((useconds_t)(left < 5 ? left : 5) * 1000 + 1); continue; }
            e = ETIMEDOUT;
        }
        close(fd);
        return -e;
    }
    return fd;
}

/* L124 PANEL-FAILOVER-01: id first in "<file>.history", the others after it in their order, at most PANEL_HISTORY_MAX */
static int history_put(const char *file, const char *id)
{
    char path[4096], ids[PANEL_HISTORY_MAX][PANEL_ID_MAX], text[PANEL_HISTORY_MAX * (PANEL_ID_MAX + 1) + 1];
    int r = sidecar(file, ".history", path, sizeof(path));
    if (r < 0) return r;
    int n = panel_owner_history(file, ids, PANEL_HISTORY_MAX);
    if (n < 0) n = 0;                              /* an unreadable history starts again */
    size_t at = (size_t)snprintf(text, sizeof(text), "%s\n", id);
    for (int i = 0, kept = 1; i < n && kept < PANEL_HISTORY_MAX; i++)
        if (strcmp(ids[i], id)) { at += (size_t)snprintf(text + at, sizeof(text) - at, "%s\n", ids[i]); kept++; }
    return replace_line(path, text);
}

int panel_owner_history(const char *file, char ids[][PANEL_ID_MAX], int max)
{
    char path[4096], buf[PANEL_HISTORY_MAX * (PANEL_ID_MAX + 1) + 64];
    int r = sidecar(file, ".history", path, sizeof(path));
    if (r < 0) return r;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -errno;
    ssize_t got = read(fd, buf, sizeof(buf) - 1);
    int e = errno;
    close(fd);
    if (got < 0) return -e;
    buf[got] = 0;
    int n = 0;
    for (char *save = NULL, *t = strtok_r(buf, "\n", &save); t && n < max; t = strtok_r(NULL, "\n", &save))
        if (panel_id_valid(t)) { snprintf(ids[n], PANEL_ID_MAX, "%s", t); n++; }
    return n;
}

/* under the lock: the pid sidecar first (so a reader that sees the record naming id finds its pid), then the record;
 * "none": the record first, then the sidecar goes */
static int write_locked(const char *file, const char *id)
{
    char pidf[4096], line[PANEL_ID_MAX + 32];
    int r = sidecar(file, ".pid", pidf, sizeof(pidf));
    if (r < 0) return r;
    if (id) {
        snprintf(line, sizeof(line), "%s %ld\n", id, (long)getpid());
        if ((r = replace_line(pidf, line)) < 0) return r;
        snprintf(line, sizeof(line), "%s\n", id);
        if ((r = replace_line(file, line)) < 0) return r;
        (void)history_put(file, id);               /* PANEL-FAILOVER-01: orders candidates only; the record stands */
        return 0;
    }
    if ((r = replace_line(file, "none\n")) < 0) return r;
    if (unlink(pidf) < 0 && errno != ENOENT) return -errno;
    return 0;
}

int panel_owner_write_within(const char *file, const char *id, int lock_ms)
{
    if (id && *id && !panel_id_valid(id)) return -EINVAL;
    int lk = owner_lock(file, lock_ms);
    if (lk < 0) return lk;
    int r = write_locked(file, id && *id ? id : NULL);
    close(lk);
    return r;
}
int panel_owner_write(const char *file, const char *id) { return panel_owner_write_within(file, id, PANEL_OWNER_LOCK_MS); }

int panel_owner_clear_if(const char *file, const char *id)
{
    return panel_owner_clear_if_within(file, id, PANEL_OWNER_LOCK_MS);
}
int panel_owner_clear_if_within(const char *file, const char *id, int lock_ms)
{
    int lk = owner_lock(file, lock_ms);
    if (lk < 0) return lk;
    char cur[PANEL_ID_MAX];
    int r = panel_owner_read(file, cur, sizeof(cur));
    if (r < 0 && r != -EINVAL) { close(lk); return r; }
    if (r < 0 || strcmp(cur, id)) { close(lk); return 1; }
    r = write_locked(file, NULL);
    close(lk);
    return r;
}

bool panel_owner_alive(const char *file, const char *id)
{
    char pidf[4096], buf[PANEL_ID_MAX + 32], who[PANEL_ID_MAX];
    long pid = 0;
    if (!id || sidecar(file, ".pid", pidf, sizeof(pidf)) < 0) return false;
    int fd = open(pidf, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t got = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (got <= 0) return false;
    buf[got] = 0;
    if (sscanf(buf, "%31s %ld", who, &pid) != 2 || strcmp(who, id) || pid <= 0) return false;
    return kill((pid_t)pid, 0) == 0 || errno == EPERM;
}

static double mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* wait for fd to become ready for events within the deadline; 0, -ETIMEDOUT or -errno */
static int wait_fd(int fd, short events, double deadline)
{
    for (;;) {
        double left = deadline - mono_ms();
        if (left <= 0) return -ETIMEDOUT;
        struct pollfd p = { .fd = fd, .events = events };
        int r = poll(&p, 1, (int)(left + 0.999));
        if (r > 0) return 0;
        if (r == 0) return -ETIMEDOUT;
        if (errno != EINTR) return -errno;
    }
}

/* L118 U5: one byte of the reply; with rfd, any SCM_RIGHTS descriptor that comes with it (the first kept in *rfd, the rest
 * closed; MSG_CMSG_CLOEXEC) */
static ssize_t recv_byte(int fd, char *c, int *rfd)
{
    if (!rfd) return recv(fd, c, 1, 0);
    union { struct cmsghdr h; char buf[CMSG_SPACE(4 * sizeof(int))]; } u;
    struct iovec iov = { .iov_base = c, .iov_len = 1 };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf) };
    ssize_t r = recvmsg(fd, &m, MSG_CMSG_CLOEXEC);
    if (r <= 0) return r;
    for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
        size_t nfd = (h->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < nfd; i++) {
            int got;
            memcpy(&got, CMSG_DATA(h) + i * sizeof(int), sizeof(int));
            if (*rfd < 0) *rfd = got;
            else close(got);
        }
    }
    return r;
}
static int request_ex(const char *socket_path, const char *line, char *reply, size_t n, int *rfd, int timeout_ms,
                      bool *waited);
int panel_request(const char *socket_path, const char *line, char *reply, size_t n, int timeout_ms)
{
    return request_ex(socket_path, line, reply, n, NULL, timeout_ms, NULL);
}
int panel_request_fd(const char *socket_path, const char *line, char *reply, size_t n, int *fd, int timeout_ms)
{
    if (fd) *fd = -1;
    int r = request_ex(socket_path, line, reply, n, fd, timeout_ms, NULL);
    if (r && fd && *fd >= 0) { close(*fd); *fd = -1; }
    return r;
}
/* waited (may be NULL): set when "panel status" got an interim PANEL_STATUS_WAITING line (skipped; panel-owner.h) */
static int request_ex(const char *socket_path, const char *line, char *reply, size_t n, int *rfd, int timeout_ms,
                      bool *waited)
{
    const bool status = !strcmp(line, "panel status");
    const size_t wl = strlen(PANEL_STATUS_WAITING);
    if (waited) *waited = false;
    double deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : 1);
    if (n) reply[0] = 0;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(socket_path) >= sizeof(a.sun_path)) return -ENAMETOOLONG;
    strcpy(a.sun_path, socket_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -errno;
    int r = 0;
    /* a blocking connect waits while the listener's backlog is full: bounded by SO_SNDTIMEO (unix(7)) */
    int ms = timeout_ms > 0 ? timeout_ms : 1;
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0)
        r = errno == EAGAIN || errno == EINPROGRESS ? -ETIMEDOUT : -errno;
    if (!r && fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) < 0) r = -errno;
    /* L118 U4 R4 (QMAC 20261207T173754Z finding 2): the one monotonic deadline is checked at every loop iteration, a
     * write or a read that made progress included, not only where the socket would block: a peer that keeps a reply
     * coming without its newline cannot hold the request past its bound */
    size_t len = strlen(line), sent = 0;
    while (!r && sent <= len) {                    /* the line and its newline */
        if (mono_ms() >= deadline) { r = -ETIMEDOUT; break; }
        const char *p = sent < len ? line + sent : "\n";
        size_t want = sent < len ? len - sent : 1;
        ssize_t w = send(fd, p, want, MSG_NOSIGNAL);
        if (w > 0) { sent += (size_t)w; continue; }
        if (w < 0 && (errno == EAGAIN || errno == EINTR)) { r = wait_fd(fd, POLLOUT, deadline); continue; }
        r = w < 0 ? -errno : -EIO;
    }
    size_t got = 0;
    while (!r) {
        if (mono_ms() >= deadline) { r = -ETIMEDOUT; break; }
        char c;
        ssize_t rd = recv_byte(fd, &c, rfd);
        if (rd == 1) {
            if (c == '\n') {
                /* take-present R7 (L124 review F1): the status's interim line: read on to the final line */
                if (status && got >= wl && n > wl && !strncmp(reply, PANEL_STATUS_WAITING, wl)) {
                    if (waited) *waited = true;
                    got = 0;
                    continue;
                }
                break;
            }
            if (got + 1 < n) reply[got++] = c;
            continue;
        }
        if (rd == 0) { r = -ECONNRESET; break; }   /* closed before a whole reply line */
        if (errno == EAGAIN || errno == EINTR) { r = wait_fd(fd, POLLIN, deadline); continue; }
        r = -errno;
    }
    if (n) reply[got < n ? got : n - 1] = 0;
    close(fd);
    return r;
}

/* the template with every %v replaced by id (%% is a %); false when it does not fit */
static bool expand(const char *tmpl, const char *id, char *out, size_t n)
{
    size_t o = 0;
    for (const char *p = tmpl; *p; p++) {
        const char *s = NULL; size_t sl = 1;
        if (p[0] == '%' && p[1] == 'v') { s = id; sl = strlen(id); p++; }
        else if (p[0] == '%' && p[1] == '%') { s = "%"; p++; }
        else s = p;
        if (o + sl >= n) return false;
        memcpy(out + o, s, sl);
        o += sl;
    }
    out[o] = 0;
    return true;
}

int panel_resolve(const char *tmpl, const char *id, char *path, size_t n, int timeout_ms)
{
    if (!panel_id_valid(id) || !tmpl || !*tmpl) return -EINVAL;
    char pattern[4096];
    if (!expand(tmpl, id, pattern, sizeof(pattern))) return -ENAMETOOLONG;
    glob_t g;
    int gr = glob(pattern, 0, NULL, &g);
    if (gr == GLOB_NOMATCH) return -ENOENT;
    if (gr != 0) return gr == GLOB_NOSPACE ? -ENOMEM : -EIO;
    int found = 0, r = -ENOENT;
    bool waiting = false;                          /* take-present R7 (L124 review F1): a live instance in a transition */
    double deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : 1);   /* R3: one budget for the whole resolution */
    for (size_t i = 0; i < g.gl_pathc; i++) {
        char rep[PANEL_REPLY_MAX];
        int left = (int)(deadline - mono_ms());
        if (left <= 0) break;                      /* spent: the sockets left are not probed */
        bool w = false;
        int q = request_ex(g.gl_pathv[i], "panel status", rep, sizeof(rep), NULL, left, &w);
        if (q == -ETIMEDOUT && w) waiting = true;  /* it said "waiting: ", then no final line in time */
        if (q != 0) continue;
        if (strcmp(rep, "owner") && strcmp(rep, "standby")) continue;   /* not a panel instance */
        if (found++ == 0) {
            if (strlen(g.gl_pathv[i]) >= n) { r = -ENAMETOOLONG; break; }
            strcpy(path, g.gl_pathv[i]);
            r = 0;
        } else {
            r = -EEXIST;
        }
    }
    globfree(&g);
    /* take-present R7 (L124 review F1): no panel instance answered, but one said its status waits for a panel transition
     * (PANEL_STATUS_WAITING: its master may be going, qdev-host kx.owner_changing) and gave no final line in time: live
     * and possibly holding the panel, so not -ENOENT (no caller may treat its record as stale or skip it as absent).  A
     * socket that sends nothing at all stays absent (-ENOENT; PH-48: a deaf candidate is skipped) */
    if (r == -ENOENT && waiting) r = -ETIMEDOUT;
    return r;
}

/* the leading run of digits of s (at least one, followed by '-' or the end), into id */
static bool lead_digits(const char *s, char *id, size_t n)
{
    size_t d = 0;
    while (s[d] >= '0' && s[d] <= '9') d++;
    if (!d || (s[d] && s[d] != '-') || d >= n || d >= PANEL_ID_MAX) return false;
    memcpy(id, s, d);
    id[d] = 0;
    return true;
}

int panel_id_derive(const char *explicit_id, const char *control_path, const char *vm_name, char *id, size_t n)
{
    if (explicit_id) {
        if (!panel_id_valid(explicit_id) || strlen(explicit_id) >= n) return -EINVAL;
        strcpy(id, explicit_id);
        return 0;
    }
    if (control_path) {                            /* .../<vmid>-<devid>/control.sock */
        const char *end = strrchr(control_path, '/');
        if (end) {
            const char *start = end;
            while (start > control_path && start[-1] != '/') start--;
            char base[256];
            size_t bl = (size_t)(end - start);
            if (bl < sizeof(base)) {
                memcpy(base, start, bl);
                base[bl] = 0;
                if (lead_digits(base, id, n)) return 0;
            }
        }
    }
    if (vm_name && !strncmp(vm_name, "VM", 2) && lead_digits(vm_name + 2, id, n)) return 0;
    return -ENOENT;
}

static const char *ask(const char *sock, const char *line, char *rep, size_t n, int timeout_ms)
{
    int r = panel_request(sock, line, rep, n, timeout_ms);
    if (r) snprintf(rep, n, "no reply: %s", strerror(-r));
    return rep;
}

int panel_switch(const char *owner_file, const char *tmpl, const char *target, int timeout_ms, int transition_ms,
                 char *msg, size_t n)
{
    char tsock[4096], osock[4096], cur[PANEL_ID_MAX], rep[PANEL_REPLY_MAX], rep2[PANEL_REPLY_MAX];
    int probe = timeout_ms < 1000 ? timeout_ms : 1000;
    if (!panel_id_valid(target)) { snprintf(msg, n, "err invalid VMID '%s'", target); return PANEL_SWITCH_FAILED; }
    int r = panel_resolve(tmpl, target, tsock, sizeof(tsock), probe);
    if (r) {
        snprintf(msg, n, "err %s: %s (template %s); nothing changed", target,
                 r == -ENOENT ? "no qdev-host instance with a --kms panel answers" :
                 r == -EEXIST ? "more than one panel instance answers" : strerror(-r), tmpl);
        return PANEL_SWITCH_FAILED;
    }
    int rr = panel_owner_read(owner_file, cur, sizeof(cur));
    if (rr < 0) cur[0] = 0;                        /* unreadable or malformed: no recorded owner to ask */
    if (cur[0] && !strcmp(cur, target)) {
        if (!strcmp(ask(tsock, "panel status", rep, sizeof(rep), timeout_ms), "owner")) {
            snprintf(msg, n, "ok %s already has the panel", target);
            return PANEL_SWITCH_OK;
        }
        cur[0] = 0;                                /* the record names it, but it does not hold the panel */
    }
    bool released = false;
    const char *prev = cur[0] ? cur : "none";
    if (cur[0]) {
        r = panel_resolve(tmpl, cur, osock, sizeof(osock), probe);
        if (r == 0) {
            if (strcmp(ask(osock, "panel release", rep, sizeof(rep), transition_ms), "ok released")) {
                /* a refused or lost release: the owner is asked to show its picture again */
                const char *back = ask(osock, "panel take", rep2, sizeof(rep2), transition_ms);
                bool ok = !strncmp(back, "ok taken", 8);
                snprintf(msg, n, "err %s did not release the panel: %s; %s", cur, rep,
                         ok ? "it keeps it" : back);
                return ok ? PANEL_SWITCH_FAILED : PANEL_SWITCH_ROLLBACK_FAILED;
            }
            released = true;
        } else if (r != -ENOENT) {
            snprintf(msg, n, "err the owner %s: %s; nothing changed", cur, r == -EEXIST ? "more than one panel instance "
                     "answers" : strerror(-r));
            return PANEL_SWITCH_FAILED;
        }                                          /* -ENOENT: a stale record, no live owner: take directly */
    }
    const char *got = ask(tsock, "panel take", rep, sizeof(rep), transition_ms);
    if (!strncmp(got, "ok taken", 8)) {
        snprintf(msg, n, "ok %s has the panel (%s; previous %s%s)", target, got + 3, prev,
                 cur[0] && !released ? ", no live instance" : "");
        return PANEL_SWITCH_OK;
    }
    if (!released) {
        snprintf(msg, n, "err %s did not take the panel: %s; previous %s%s", target, got, prev,
                 cur[0] ? " had no live instance" : "");
        return PANEL_SWITCH_FAILED;
    }
    const char *back = ask(osock, "panel take", rep2, sizeof(rep2), transition_ms);
    if (!strncmp(back, "ok taken", 8)) {
        snprintf(msg, n, "err %s did not take the panel: %s; returned to %s", target, got, cur);
        return PANEL_SWITCH_FAILED;
    }
    snprintf(msg, n, "err %s did not take the panel: %s; %s did not take it back: %s", target, got, cur, back);
    return PANEL_SWITCH_ROLLBACK_FAILED;
}

/* ------------------------------------------------------------------ L124 PANEL-FAILOVER-01 (panel-owner.h) */
const char *panel_ring_command(void)
{
    const char *e = getenv("QDEV_PANEL_RING_CMD");
    return e ? e : PANEL_RING_CMD_DEFAULT;
}

int panel_ring(const char *cmd, char ids[][PANEL_ID_MAX], int max, int timeout_ms)
{
    char out[4096];
    size_t got = 0;
    if (!cmd || !*cmd) return 0;
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) return -errno;
    pid_t c = fork();
    if (c < 0) { int e = errno; close(p[0]); close(p[1]); return -e; }
    if (c == 0) {                                  /* async-signal-safe calls only, then exec */
        setpgid(0, 0);                             /* its own group: a timeout kills the command with its children */
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 2); }
        dup2(p[1], 1);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    setpgid(c, c);                                 /* both sides set it: no window before the child's own call */
    close(p[1]);
    double deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : 0);
    int r = 0;
    for (;;) {
        if ((r = wait_fd(p[0], POLLIN, deadline)) < 0) break;
        ssize_t k = read(p[0], out + got, sizeof(out) - 1 - got);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;                         /* EOF (or an error: what was read is used) */
        got += (size_t)k;
        if (got + 1 >= sizeof(out)) break;
    }
    close(p[0]);
    int st;
    /* EOF or a full output buffer does not mean the command has exited.  Reap it only within the same deadline as
     * the read; otherwise a command that closes stdout and keeps running can hold the entire failover indefinitely. */
    if (r != -ETIMEDOUT) {
        for (;;) {
            pid_t w = waitpid(c, &st, WNOHANG);
            if (w == c || (w < 0 && errno != EINTR)) break;
            double left = deadline - mono_ms();
            if (left <= 0) { r = -ETIMEDOUT; break; }
            useconds_t pause_us = left >= 5 ? 5000 : (useconds_t)(left * 1000);
            usleep(pause_us ? pause_us : 1);
        }
    }
    if (r == -ETIMEDOUT) {
        kill(-c, SIGKILL); kill(c, SIGKILL);        /* our own child's group, by its pid */
        while (waitpid(c, &st, 0) < 0 && errno == EINTR) {}
    }
    if (r == -ETIMEDOUT) return r;
    out[got] = 0;
    int n = 0;
    for (char *save = NULL, *line = strtok_r(out, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (strncmp(line, "guests:", 7)) continue;
        char *s2 = NULL;
        for (char *t = strtok_r(line + 7, " \t", &s2); t && n < max; t = strtok_r(NULL, " \t", &s2))
            if (panel_id_valid(t)) { snprintf(ids[n], PANEL_ID_MAX, "%s", t); n++; }
        break;
    }
    return n;
}

/* L124 PANEL-FAILOVER-01 R2: one reply line (without its newline) within the deadline: 0, -ETIMEDOUT, -ECONNRESET
 * (closed before a whole line), -errno */
static int read_line(int fd, char *buf, size_t n, double deadline)
{
    size_t got = 0;
    int r = 0;
    for (;;) {
        if (mono_ms() >= deadline) { r = -ETIMEDOUT; break; }
        char c;
        ssize_t rd = recv(fd, &c, 1, 0);
        if (rd == 1) {
            if (c == '\n') break;
            if (got + 1 < n) buf[got++] = c;
            continue;
        }
        if (rd == 0) { r = -ECONNRESET; break; }
        if (errno == EAGAIN || errno == EINTR) { if ((r = wait_fd(fd, POLLIN, deadline)) != 0) break; continue; }
        r = -errno;
        break;
    }
    buf[got] = 0;
    return r;
}
static const char *line_err(int r) { return r == -ETIMEDOUT ? "no answer in time" : r == -ECONNRESET ? "closed" : strerror(-r); }

/* A busy reply refuses this request, but an existing take, startup take or hand-back can still take the panel.
 * Only the known release and lease transitions are not takes; an unknown named panel transition is not a terminal. */
static bool busy_may_take(const char *rep)
{
    static const char prefix[] = "err busy: a panel ";
    if (strncmp(rep, prefix, sizeof(prefix) - 1)) return false;
    const char *kind = rep + sizeof(prefix) - 1;
    return strcmp(kind, "release is under way") && strcmp(kind, "lease is under way");
}

/* the previous protocol's "err" replies to "panel take" that show no take began: a release or lease under way, no
 * --kms, no thread for the transition, no such verb.  Every other "err" came from a take that began (drmSetMaster
 * refused, a mode set or record refused and released again, held): not proven, so pending */
static bool legacy_not_begun(const char *rep)
{
    static const char *const pre[] = { "err busy: a panel ", "err no kms output", "err panel take: cannot start thread",
                                       "err usage:" };
    for (size_t i = 0; i < sizeof(pre) / sizeof(pre[0]); i++) if (!strncmp(rep, pre[i], strlen(pre[i]))) return true;
    return false;
}
static int take_ex(const char *socket_path, bool legacy, int accept_ms, int timeout_ms, char *reply, size_t n,
                   bool *accepted);
int panel_take_notify(const char *socket_path, int accept_ms, int timeout_ms, char *reply, size_t n, bool *accepted)
{
    return take_ex(socket_path, false, accept_ms, timeout_ms, reply, n, accepted);
}
int panel_take_legacy(const char *socket_path, int timeout_ms, char *reply, size_t n)
{
    return take_ex(socket_path, true, timeout_ms, timeout_ms, reply, n, NULL);
}
/* legacy: "panel take", whose one reply comes when the take ended (accept_ms is timeout_ms) */
static int take_ex(const char *socket_path, bool legacy, int accept_ms, int timeout_ms, char *reply, size_t n,
                   bool *accepted)
{
    if (accepted) *accepted = false;
    if (!socket_path || !reply || n < 2) return -EINVAL;
    reply[0] = 0;
    const double t0 = mono_ms(), end = t0 + (timeout_ms > 0 ? timeout_ms : 1);
    const double first = t0 + (accept_ms > 0 && accept_ms < timeout_ms ? accept_ms : timeout_ms > 0 ? timeout_ms : 1);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(socket_path) >= sizeof(a.sun_path)) return -ENAMETOOLONG;
    strcpy(a.sun_path, socket_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { int e = errno; snprintf(reply, n, "not sent: socket: %s", strerror(e)); return PANEL_TAKE_UNSENT; }
    /* a blocking connect waits while the listener's backlog is full: bounded by SO_SNDTIMEO (unix(7)); nothing is sent
     * before it succeeded */
    int ms = (int)(first - mono_ms());
    if (ms < 1) ms = 1;
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        int e = errno;
        close(fd);
        snprintf(reply, n, "not sent: connect: %s", e == EAGAIN || e == EINPROGRESS ?
                 "not accepted in time (its listener's backlog is full)" : strerror(e));
        return PANEL_TAKE_UNSENT;
    }
    const char *line = legacy ? "panel take\n" : "panel take notify\n";
    const size_t len = strlen(line);
    size_t sent = 0;
    int e = 0;
    if (fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) < 0) e = errno;
    while (!e && sent < len) {
        if (mono_ms() >= first) { e = ETIMEDOUT; break; }
        ssize_t w = send(fd, line + sent, len - sent, MSG_NOSIGNAL);
        if (w > 0) { sent += (size_t)w; continue; }
        if (w < 0 && (errno == EAGAIN || errno == EINTR)) { int wr = wait_fd(fd, POLLOUT, first); if (wr) e = -wr; continue; }
        e = w < 0 ? errno : EIO;
    }
    if (sent == 0) {
        close(fd);
        snprintf(reply, n, "not sent: %s", strerror(e ? e : EIO));
        return PANEL_TAKE_UNSENT;
    }
    if (sent < len) {                              /* whether the instance drops a partial line is not relied on */
        close(fd);
        snprintf(reply, n, "sent in part (%zu of %zu bytes: %s): it may have reached the instance", sent, len,
                 strerror(e ? e : EIO));
        return PANEL_TAKE_PENDING;
    }
    char got[PANEL_REPLY_MAX];
    int r = read_line(fd, got, sizeof(got), first);
    if (r) {
        close(fd);
        snprintf(reply, n, "sent; %s before its first answer (%.0f ms)", line_err(r), mono_ms() - t0);
        return PANEL_TAKE_PENDING;
    }
    if (legacy) {
        close(fd);
        snprintf(reply, n, "%s", got);
        if (!strncmp(got, "ok taken", 8)) return PANEL_TAKE_TAKEN;
        return !busy_may_take(got) && legacy_not_begun(got) ? PANEL_TAKE_REFUSED : PANEL_TAKE_PENDING;
    }
    if (strcmp(got, "accepted")) {
        close(fd);
        snprintf(reply, n, "%s", got);
        return !strncmp(got, "ok taken", 8) ? PANEL_TAKE_TAKEN
             : !strncmp(got, "err", 3) && !busy_may_take(got) ? PANEL_TAKE_REFUSED : PANEL_TAKE_PENDING;
    }
    if (accepted) *accepted = true;
    r = read_line(fd, got, sizeof(got), end);
    close(fd);
    if (r) {
        snprintf(reply, n, "accepted; %s before its outcome (%.0f ms)", line_err(r), mono_ms() - t0);
        return PANEL_TAKE_PENDING;
    }
    snprintf(reply, n, "%s", got);
    return !strncmp(got, "ok taken", 8) ? PANEL_TAKE_TAKEN : !strncmp(got, "err clean:", 10) ? PANEL_TAKE_FAILED
                                                                                         : PANEL_TAKE_PENDING;
}

/* what is left of the budget, in whole ms (0: spent) */
static int budget_left(double deadline)
{
    double left = deadline - mono_ms();
    return left >= 1 ? (int)left : 0;
}
static int at_most(int a, int b) { return a < b ? a : b; }
/* v-aux-seat's order (sort -n): numerically when both are digits only, else by bytes */
static int id_order(const char *a, const char *b)
{
    bool da = a[0] && a[strspn(a, "0123456789")] == 0, db = b[0] && b[strspn(b, "0123456789")] == 0;
    if (da && db) {
        size_t la = strlen(a), lb = strlen(b);   /* panel ids are short: compare lengths, then digits */
        while (la > 1 && *a == '0') { a++; la--; }
        while (lb > 1 && *b == '0') { b++; lb--; }
        if (la != lb) return la < lb ? -1 : 1;
    }
    return strcmp(a, b);
}

int panel_failover(const char *owner_file, const char *tmpl, const char *ring_cmd, const char *from, bool orphan_only,
                   int total_ms, char *msg, size_t n)
{
    char cur[PANEL_ID_MAX], ring[PANEL_HISTORY_MAX * 4][PANEL_ID_MAX], hist[PANEL_HISTORY_MAX][PANEL_ID_MAX];
    char cand[PANEL_HISTORY_MAX * 5][PANEL_ID_MAX], sock[4096], rep[PANEL_REPLY_MAX];
    const double deadline = mono_ms() + (total_ms > 0 ? total_ms : 0);
    if (!panel_id_valid(from)) { snprintf(msg, n, "err invalid id '%s'", from ? from : ""); return PANEL_FAILOVER_FAILED; }
    /* the first step, and on the no-op path the only one: one read of the record, no lock, no socket */
    int r = panel_owner_read(owner_file, cur, sizeof(cur));
    if (r < 0) { snprintf(msg, n, "err display-owner %s: %s", owner_file, strerror(-r)); return PANEL_FAILOVER_FAILED; }
    if (orphan_only) {
        if (strcmp(cur, from)) {
            snprintf(msg, n, "skipped: display-owner names %s, not %s", cur[0] ? cur : "none", from);
            return PANEL_FAILOVER_SKIPPED;
        }
        if (panel_owner_alive(owner_file, from)) {   /* a signal 0 to the sidecar's pid: no socket */
            snprintf(msg, n, "skipped: %s's panel instance is alive (its pid)", from);
            return PANEL_FAILOVER_SKIPPED;
        }
        if (panel_resolve(tmpl, from, sock, sizeof(sock), at_most(PANEL_FAILOVER_PROBE_MS, budget_left(deadline))) == 0) {
            snprintf(msg, n, "skipped: %s's panel instance answers (%s)", from, sock);
            return PANEL_FAILOVER_SKIPPED;
        }
        /* PH-46: the serialisation point of concurrent callers (every unit of a stopping VM runs this): only the one
         * whose clear under the record's lock finds `from` goes on; the others find "none" (1) and do nothing */
        if ((r = panel_owner_clear_if_within(owner_file, from, at_most(PANEL_OWNER_LOCK_MS, budget_left(deadline)))) != 0) {
            snprintf(msg, n, r == 1 ? "skipped: display-owner changed meanwhile (another caller cleared it)"
                                    : "err display-owner %s: %s", owner_file, strerror(-r));
            return r == 1 ? PANEL_FAILOVER_SKIPPED : PANEL_FAILOVER_FAILED;
        }
    } else if (cur[0]) {
        snprintf(msg, n, "skipped: display-owner already names %s", cur);
        return PANEL_FAILOVER_SKIPPED;
    }
    const int nr = panel_ring(ring_cmd, ring, (int)(sizeof(ring) / sizeof(ring[0])),
                              at_most(PANEL_RING_MS, budget_left(deadline)));
    if (nr <= 0) {
        snprintf(msg, n, "none: no seat ring (%s: %s); display-owner none", ring_cmd && *ring_cmd ? ring_cmd : "(none)",
                 nr < 0 ? strerror(-nr) : "no guests");
        return PANEL_FAILOVER_NONE;
    }
    /* (a) the immediately previous owner, if in the ring; (b) the ring after `from`, cyclically */
    int nc = 0, nh = panel_owner_history(owner_file, hist, PANEL_HISTORY_MAX);
    const int cmax = (int)(sizeof(cand) / sizeof(cand[0]));
    for (int i = 0; i < nh && nc < cmax; i++) {
        if (!strcmp(hist[i], from)) continue;
        for (int j = 0; j < nr; j++) if (!strcmp(hist[i], ring[j])) { memcpy(cand[nc++], hist[i], PANEL_ID_MAX); break; }
        break;                                     /* an ineligible immediate predecessor does not promote older owners */
    }
    const int from_history = nc;
    /* from's place in the ring; a crashed owner has already left it (v-aux-seat lists running --kms instances): then
     * the place it would have in v-aux-seat's ascending order - after the last member that sorts before it */
    int at = -1;
    for (int j = 0; j < nr; j++) if (!strcmp(ring[j], from)) at = j;
    if (at < 0)
        for (int j = 0; j < nr; j++) if (id_order(ring[j], from) < 0) at = j;
    for (int k = 1; k <= nr && nc < cmax; k++) {
        const char *c = ring[(at + k + nr) % nr];
        bool dup = !strcmp(c, from);
        for (int i = 0; i < nc && !dup; i++) dup = !strcmp(cand[i], c);
        if (!dup) memcpy(cand[nc++], c, PANEL_ID_MAX);
    }
    /* R2 (audit HOLD 20261208T062222Z finding 3; coordinator 2026-12-08): the next candidate is asked only after this
     * one's take has a proven terminal outcome that leaves the panel free - not sent, refused before it began, or
     * failed clean (its instance proved no master and no record naming it).  Any take that may still go on ends the
     * search (pending): no competing take is started. */
    char tried[1024] = "";
    size_t tu = 0;
    const char *spent = "";
    for (int i = 0; i < nc; i++) {
        /* a probe is started only while a take could still be sent after it */
        if (budget_left(deadline) < PANEL_FAILOVER_TAKE_MIN_MS) { spent = "; the budget is spent"; break; }
        const int pr = panel_resolve(tmpl, cand[i], sock, sizeof(sock),
                                     at_most(PANEL_FAILOVER_PROBE_MS, budget_left(deadline) - PANEL_FAILOVER_TAKE_MIN_MS));
        if (pr == -ETIMEDOUT) {
            /* take-present R7 (L124 review F1): a live candidate whose status waits for its panel transition (it said
             * PANEL_STATUS_WAITING) may hold the panel (its master going, or kept after a refused drop): not a
             * proven-free terminal (R2), so nobody else is asked.  A deaf or hung socket (nothing sent) is -ENOENT:
             * skipped as before (PH-48) */
            snprintf(msg, n, "pending: %s's panel transition is under way (its status waits for the outcome; it may hold "
                     "the panel); nobody else is asked%s", cand[i], tried);
            return PANEL_FAILOVER_PENDING;
        }
        if (pr != 0) continue;
        const int take_ms = budget_left(deadline);
        if (take_ms <= 0) break;
        bool acc = false;
        const double ts = mono_ms();
        int q = panel_take_notify(sock, at_most(PANEL_FAILOVER_ACCEPT_MS, take_ms), take_ms, rep, sizeof(rep), &acc);
        /* R2, mixed versions (coordinator 2026-12-08): an instance of the previous protocol does not know the verb
         * (its usage line: no take began); it is asked once with "panel take" in what is left of the budget */
        bool legacy = false;
        if (q == PANEL_TAKE_REFUSED && !strncmp(rep, "err usage:", 10) && budget_left(deadline) > 0) {
            legacy = true;
            q = panel_take_legacy(sock, budget_left(deadline), rep, sizeof(rep));
        }
        const char *why = i < from_history ? "the previous owner" : "the ring's next guest";
        if (q == PANEL_TAKE_TAKEN) {
            snprintf(msg, n, "ok %s has the panel (%s; %s%s)%s%s", cand[i], rep + 3, why,
                     legacy ? "; legacy take: an instance without \"take notify\"" : "", tu ? "; before it" : "", tried);
            return PANEL_FAILOVER_HANDED;
        }
        if (q == PANEL_TAKE_PENDING && legacy) {
            snprintf(msg, n, "pending: the legacy take of %s (an instance without \"take notify\") did not prove it "
                     "free: %s; nobody else is asked%s", cand[i], rep, tried);
            return PANEL_FAILOVER_PENDING;
        }
        if (q == PANEL_TAKE_PENDING) {             /* its take may go on, on its own thread (PH-43/48) */
            if (acc && !strncmp(rep, "err", 3))
                snprintf(msg, n, "pending: %s accepted the take and answered '%s' (not proven clean: it may hold the "
                         "panel); nobody else is asked%s", cand[i], rep, tried);
            else if (acc)
                snprintf(msg, n, "pending: %s accepted the take; not finished within %.0f ms (its take goes on; %s)%s",
                         cand[i], mono_ms() - ts, rep, tried);
            else if (busy_may_take(rep))
                snprintf(msg, n, "pending: %s has a panel transition that may take the panel (%s); nobody else is asked%s",
                         cand[i], rep, tried);
            else
                snprintf(msg, n, "pending: the take request reached %s unacknowledged (%s); nobody else is asked%s",
                         cand[i], rep, tried);
            return PANEL_FAILOVER_PENDING;
        }
        /* UNSENT, REFUSED, FAILED (clean), or an argument error (nothing sent): the panel is not with cand[i] */
        if (tu < sizeof(tried))
            tu += (size_t)snprintf(tried + tu, sizeof(tried) - tu, "; %s: %s%s", cand[i], legacy ? "legacy take: " : "",
                                   q < 0 ? strerror(-q) : rep);
    }
    snprintf(msg, n, "none: no ring guest took the panel%s%s", tried, spent);
    return PANEL_FAILOVER_NONE;
}

/* take-present R8 RED scaffold: the R8 API (panel-owner.h) declared so its tests build at the R7 head; NOT
 * implemented here (replaced by the R8 fix commit) */
panel_probe_t panel_probe(const char *tmpl, const char *id, int timeout_ms)
{
    (void)tmpl; (void)id; (void)timeout_ms;
    panel_probe_t p;
    memset(&p, 0, sizeof(p));
    p.seen = PANEL_SEEN_ERROR;
    p.err = -ENOSYS;
    return p;
}
panel_decision_t panel_decide(const panel_probe_t *p) { (void)p; return PANEL_ERROR; }
const char *panel_probe_text(const panel_probe_t *p, char *buf, size_t n) { (void)p; snprintf(buf, n, "not implemented"); return buf; }
panel_start_action_t panel_start_step(panel_start_state_t *s, const panel_probe_t *p, bool sidecar_live, int left_ms)
{
    (void)s; (void)p; (void)sidecar_live; (void)left_ms;
    return PANEL_START_TAKE;
}
