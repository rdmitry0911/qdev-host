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
        return replace_line(file, line);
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
static int request_ex(const char *socket_path, const char *line, char *reply, size_t n, int *rfd, int timeout_ms);
int panel_request(const char *socket_path, const char *line, char *reply, size_t n, int timeout_ms)
{
    return request_ex(socket_path, line, reply, n, NULL, timeout_ms);
}
int panel_request_fd(const char *socket_path, const char *line, char *reply, size_t n, int *fd, int timeout_ms)
{
    if (fd) *fd = -1;
    int r = request_ex(socket_path, line, reply, n, fd, timeout_ms);
    if (r && fd && *fd >= 0) { close(*fd); *fd = -1; }
    return r;
}
static int request_ex(const char *socket_path, const char *line, char *reply, size_t n, int *rfd, int timeout_ms)
{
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
            if (c == '\n') break;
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
    double deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : 1);   /* R3: one budget for the whole resolution */
    for (size_t i = 0; i < g.gl_pathc; i++) {
        char rep[PANEL_REPLY_MAX];
        int left = (int)(deadline - mono_ms());
        if (left <= 0) break;                      /* spent: the sockets left are not probed */
        if (panel_request(g.gl_pathv[i], "panel status", rep, sizeof(rep), left) != 0) continue;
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

/* L124 PANEL-FAILOVER-01 RED: the interface of panel-owner.h, not implemented (the tests link and fail) */
const char *panel_ring_command(void) { return PANEL_RING_CMD_DEFAULT; }
int panel_owner_history(const char *file, char ids[][PANEL_ID_MAX], int max) { (void)file; (void)ids; (void)max; return -ENOSYS; }
int panel_ring(const char *cmd, char ids[][PANEL_ID_MAX], int max, int timeout_ms)
{
    (void)cmd; (void)ids; (void)max; (void)timeout_ms;
    return -ENOSYS;
}
int panel_failover(const char *owner_file, const char *tmpl, const char *ring_cmd, const char *from, bool orphan_only,
                   int total_ms, char *msg, size_t n)
{
    (void)owner_file; (void)tmpl; (void)ring_cmd; (void)from; (void)orphan_only; (void)total_ms;
    snprintf(msg, n, "err not implemented");
    return PANEL_FAILOVER_FAILED;
}
