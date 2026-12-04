/* Exercise real qdev-host + test-v2 with a test-only held file-open boundary.
 * No VM, DRM device or GPU is represented.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(v, ...) do { checks++; if (!(v)) { failures++; fprintf(stderr, "FAIL "); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
static int64_t millis(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void short_wait(void) { struct timespec t = { 0, 10000000 }; nanosleep(&t, NULL); }
static bool wait_file(const char *path, int ms)
{
    int64_t end = millis() + ms;
    do { if (access(path, F_OK) == 0) return true; short_wait(); } while (millis() < end);
    return false;
}
static int connect_control(const char *path, int ms)
{
    int64_t end = millis() + ms;
    do {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
        if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) return fd;
        if (fd >= 0) close(fd);
        short_wait();
    } while (millis() < end);
    return -1;
}
static bool send_text(int fd, const char *text)
{
    size_t n = strlen(text), sent = 0;
    while (sent < n) {
        ssize_t r = send(fd, text + sent, n - sent, MSG_NOSIGNAL);
        if (r <= 0) return false;
        sent += (size_t)r;
    }
    return true;
}
static bool read_line(int fd, char *out, size_t cap, int ms)
{
    size_t n = 0; int64_t end = millis() + ms;
    while (n + 1 < cap) {
        int64_t remain = end - millis();
        if (remain <= 0) return false;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int r = poll(&p, 1, (int)remain);
        if (r <= 0 || !(p.revents & POLLIN)) return false;
        if (read(fd, out + n, 1) != 1) return false;
        if (out[n++] == '\n') { out[n] = 0; return true; }
    }
    return false;
}
static bool release(const char *fifo)
{
    int64_t end = millis() + 2000;
    do {
        int fd = open(fifo, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) { bool ok = write(fd, "x", 1) == 1; close(fd); return ok; }
        short_wait();
    } while (millis() < end);
    return false;
}
static bool image_matches(const char *path, uint64_t seq)
{
    static const char header[] = "P6\n640 480\n255\n";
    struct stat st; char got[sizeof(header) - 1]; unsigned char px[3];
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fstat(fileno(f), &st) == 0 && st.st_size == (off_t)(sizeof(header) - 1 + 640 * 480 * 3) &&
              fread(got, 1, sizeof(got), f) == sizeof(got) && !memcmp(got, header, sizeof(got)) &&
              fread(px, 1, 3, f) == 3 && (((unsigned)px[0] << 16 | (unsigned)px[1] << 8 | px[2]) >= (seq & 0xffffff));
    fclose(f); return ok;
}
static bool wait_closed(int fd, int ms)
{
    int64_t end = millis() + ms;
    while (millis() < end) {
        struct pollfd p = { .fd = fd, .events = POLLIN | POLLHUP };
        if (poll(&p, 1, (int)(end - millis())) <= 0) return false;
        char ch;
        ssize_t n = recv(fd, &ch, 1, MSG_PEEK | MSG_DONTWAIT);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) return true;
        if (n > 0) return false;
    }
    return false;
}

int main(int argc, char **argv)
{
    bool by_signal = argc > 1 && !strcmp(argv[1], "signal");
    const char *host_env = getenv("QMAC_TEST_HOST");
    const char *host = host_env ? host_env : "./qdev-host";
    char host_abs[1024], plugin_abs[1024], hold_abs[1024];
    if (!realpath(host, host_abs) || !realpath("plugins/test-v2/test-v2.so", plugin_abs) ||
        !realpath("tools/control-dump-hold.so", hold_abs)) { perror("test inputs"); return 1; }
    char dir[] = "/tmp/qmac-ctl.XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char dev[108], ctl[108], fifo[108], marker[108], image[108], hold[112], log[108], command[256];
    snprintf(dev, sizeof(dev), "%s/dev.sock", dir); snprintf(ctl, sizeof(ctl), "%s/ctl.sock", dir);
    snprintf(fifo, sizeof(fifo), "%s/gate", dir); snprintf(marker, sizeof(marker), "%s/entered", dir);
    snprintf(image, sizeof(image), "%s/%s", dir, by_signal ? "qdev-fb-0.ppm" : "capture.ppm");
    snprintf(hold, sizeof(hold), "%s.tmp", image); snprintf(log, sizeof(log), "%s/host.log", dir);
    if (mkfifo(fifo, 0600) != 0) { perror("mkfifo"); return 1; }
    pid_t pid = fork();
    if (pid == 0) {
        int f = open(log, O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (f >= 0) { dup2(f, STDOUT_FILENO); dup2(f, STDERR_FILENO); close(f); }
        setenv("LD_PRELOAD", hold_abs, 1); setenv("QMAC_HOLD_FILE", hold, 1);
        setenv("QMAC_HOLD_MARKER", marker, 1); setenv("QMAC_HOLD_FIFO", fifo, 1);
        execl(host_abs, host_abs, "--plugin", plugin_abs, "--plugin-args", "fps=30", "--socket", dev,
              "--control", ctl, "--dump-dir", dir, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) { perror("fork"); return 1; }
    int client = connect_control(ctl, 5000), probe = connect_control(ctl, 2000);
    CHECK(client >= 0 && probe >= 0, "host control clients connect");
    char line[512];
    bool ready = probe >= 0 && send_text(probe, "frame\n") && read_line(probe, line, sizeof(line), 2000) &&
                 !strncmp(line, "ok ", 3);
    CHECK(ready, "host event loop is serving control requests");
    bool issued = false;
    if (ready && client >= 0) {
        if (by_signal) issued = kill(pid, SIGUSR1) == 0;
        else { snprintf(command, sizeof(command), "screendump %s\nframe\n", image); issued = send_text(client, command); }
    }
    CHECK(issued && wait_file(marker, 3000), "capture reaches held output boundary");
    bool probe_ok = issued && send_text(probe, "frame\n") && read_line(probe, line, sizeof(line), 900) && !strncmp(line, "ok ", 3);
    CHECK(probe_ok, "event loop answers another client while file output is held");
    if (!by_signal && client >= 0) {
        struct pollfd p = { .fd = client, .events = POLLIN };
        CHECK(poll(&p, 1, 0) == 0 && access(image, F_OK) != 0,
              "capture reply and final file wait for completed publication");
    }
    bool released = release(fifo);
    CHECK(released, "release held output");
    uint64_t seq = 0; unsigned w = 0, h = 0;
    if (!by_signal && client >= 0) {
        bool reply = read_line(client, line, sizeof(line), 4000) &&
                     sscanf(line, "ok %" SCNu64 " %ux%u", &seq, &w, &h) == 3 && w == 640 && h == 480;
        CHECK(reply, "capture replies with captured frame and dimensions");
        CHECK(read_line(client, line, sizeof(line), 2000) && strstr(line, "stride"),
              "later client command is answered after the capture");
        CHECK(reply && image_matches(image, seq), "published PPM matches captured frame sequence");
        snprintf(command, sizeof(command), "screendump %s/missing/out.ppm\nframe\n", dir);
        CHECK(send_text(client, command) && read_line(client, line, sizeof(line), 4000) && !strncmp(line, "err ", 4),
              "output failure is reported to the requesting client");
        CHECK(read_line(client, line, sizeof(line), 2000) && strstr(line, "stride"),
              "a failed capture also releases the next command");

        char half_image[108];
        snprintf(half_image, sizeof(half_image), "%s/half.ppm", dir);
        int half = connect_control(ctl, 2000);
        snprintf(command, sizeof(command), "screendump %s\nframe\n", half_image);
        bool half_sent = half >= 0 && send_text(half, command) && shutdown(half, SHUT_WR) == 0;
        bool half_reply = half_sent && read_line(half, line, sizeof(line), 4000) &&
                          sscanf(line, "ok %" SCNu64 " %ux%u", &seq, &w, &h) == 3 && w == 640 && h == 480;
        CHECK(half_reply && image_matches(half_image, seq), "half-closed client receives completed capture");
        CHECK(half_reply && read_line(half, line, sizeof(line), 2000) && strstr(line, "stride"),
              "half-closed client's queued command receives its ordered reply");
        if (half >= 0) close(half);
        unlink(half_image);

        /* Force the main loop to free a client with output still held: its
         * queued input exceeds the control protocol's 64 KiB limit. */
        unlink(marker); unlink(image);
        int gone = connect_control(ctl, 2000);
        snprintf(command, sizeof(command), "screendump %s\n", image);
        bool gone_started = gone >= 0 && send_text(gone, command) && wait_file(marker, 3000);
        char *extra = malloc(70001);
        if (extra) { memset(extra, 'x', 70000); extra[70000] = 0; }
        bool overflow = gone_started && extra && send_text(gone, extra) && wait_closed(gone, 2500);
        CHECK(overflow, "client can be released while its output job remains held");
        free(extra);
        CHECK(release(fifo), "release disconnected client's output");
        CHECK(wait_file(image, 4000) && send_text(probe, "frame\n") &&
              read_line(probe, line, sizeof(line), 2000) && !strncmp(line, "ok ", 3),
              "host stays responsive after a disconnected client's output completes");
        if (gone >= 0) close(gone);
    } else if (by_signal) {
        CHECK(wait_file(image, 4000) && image_matches(image, 0), "SIGUSR1 publishes a complete PPM");
    }
    if (client >= 0) close(client);
    if (probe >= 0) close(probe);
    kill(pid, SIGTERM);
    int status = 0; bool reaped = false; int64_t end = millis() + 4000;
    do { if (waitpid(pid, &status, WNOHANG) == pid) { reaped = true; break; } short_wait(); } while (millis() < end);
    if (!reaped) { kill(pid, SIGKILL); waitpid(pid, &status, 0); }
    CHECK(reaped && WIFEXITED(status) && WEXITSTATUS(status) == 0, "host shuts down cleanly");
    if (failures) fprintf(stderr, "host log: %s\n", log);
    else unlink(log);
    unlink(image); unlink(hold); unlink(marker); unlink(fifo); unlink(ctl); unlink(dev); rmdir(dir);
    printf("%s: %d checks, %d failed\n", by_signal ? "SIGUSR1" : "control", checks, failures);
    return failures ? 1 : 0;
}
