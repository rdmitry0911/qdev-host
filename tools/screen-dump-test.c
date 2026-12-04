/* Native SIGUSR1 snapshot/output contract. The file-open gate is a boundary
 * double; no DRM device, GPU or guest is represented.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "screen-dump.h"
#include "ppm-format.h"
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(v, ...) do { checks++; if (!(v)) { failures++; fprintf(stderr, "FAIL "); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
static pthread_mutex_t gate_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
static bool entered, release_gate;
FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (strstr(path, "/hold.ppm.tmp")) {
        pthread_mutex_lock(&gate_mutex);
        entered = true;
        pthread_cond_signal(&gate_cond);
        while (!release_gate) pthread_cond_wait(&gate_cond, &gate_mutex);
        pthread_mutex_unlock(&gate_mutex);
    }
    return __real_fopen(path, mode);
}
static bool wait_for_gate(void)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 2;
    pthread_mutex_lock(&gate_mutex);
    while (!entered) {
        if (pthread_cond_timedwait(&gate_cond, &gate_mutex, &deadline) == ETIMEDOUT) break;
    }
    bool result = entered;
    pthread_mutex_unlock(&gate_mutex);
    return result;
}

struct results { int count; int error[8]; char path[8][256]; };
static void done(const char *path, uint32_t width, uint32_t height, int error, void *context)
{
    struct results *out = context;
    int i = out->count++;
    if (i < 8) {
        out->error[i] = width == 2 && height == 2 ? error : EINVAL;
        snprintf(out->path[i], sizeof(out->path[i]), "%s", path);
    }
}

static bool valid_image(const char *path)
{
    static const unsigned char expected[] = {
        'P','6','\n','2',' ','2','\n','2','5','5','\n',
        0x12,0x34,0x56, 0x12,0x34,0x56, 0x12,0x34,0x56, 0x12,0x34,0x56
    };
    unsigned char actual[sizeof(expected)];
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fread(actual, 1, sizeof(actual), f) == sizeof(actual) &&
              !memcmp(expected, actual, sizeof(actual)) && fgetc(f) == EOF;
    fclose(f);
    return ok;
}

int main(void)
{
    char dir[] = "/tmp/qmac-screen-dump.XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char path[8][256], tmp[260], directory[256];
    snprintf(path[0], sizeof(path[0]), "%s/hold.ppm", dir);
    for (int i = 1; i < 8; i++) snprintf(path[i], sizeof(path[i]), "%s/%d.ppm", dir, i);
    snprintf(directory, sizeof(directory), "%s/existing-directory", dir);
    CHECK(mkdir(directory, 0700) == 0, "create rename-failure fixture");
    snprintf(path[4], sizeof(path[4]), "%s", directory);
    snprintf(path[5], sizeof(path[5]), "%s/missing/out.ppm", dir);

    uint8_t source[24] = {0};
    int r, g, b;
    CHECK(!ppm_shifts(24u << 24 | 2u << 16, &r, &g, &b) && errno == ENOTSUP,
          "reject non-32-bit scanout");
    CHECK(!ppm_shifts(32u << 24 | 7u << 16, &r, &g, &b) && errno == ENOTSUP,
          "reject unsupported pixman type");
    CHECK(!screen_dump_submit(path[0], source, sizeof(source), 2, 2, 7, 0, 1, 2, NULL, NULL),
          "reject pitch smaller than a row");
    CHECK(!screen_dump_submit(path[0], source, 19, 2, 2, 12, 0, 1, 2, NULL, NULL),
          "reject a truncated last row");
    CHECK(!screen_dump_submit(path[0], source, SIZE_MAX, 2, 2, SIZE_MAX, 0, 1, 2, NULL, NULL),
          "reject source offset overflow");

    /* Each word denotes the same independently specified RGB color in one of
     * the four pixman formats. Padding is deliberately non-pixel data. */
    static const uint32_t words[4] = { 0xff123456, 0xff563412, 0x563412ff, 0x123456ff };
    static const uint32_t types[4] = { 2, 3, 8, 9 };
    struct results results = {0};
    for (int i = 0; i < 8; i++) {
        int format = i < 4 ? i : 0;
        memset(source, 0xcc, sizeof(source));
        for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++)
            memcpy(source + y * 12 + x * 4, &words[format], 4);
        bool supported = ppm_shifts(32u << 24 | types[format] << 16, &r, &g, &b);
        CHECK(supported, "supported pixman type %u", types[format]);
        bool accepted = supported && screen_dump_submit(path[i], source, sizeof(source), 2, 2, 12,
                                                        ppm_byte(r), ppm_byte(g), ppm_byte(b), done, &results);
        CHECK(accepted, "accept queued job %d", i);
        memset(source, 0, sizeof(source));
        if (i == 0) CHECK(wait_for_gate(), "worker reaches held file-open boundary");
    }
    CHECK(access(path[0], F_OK) != 0, "final image is not visible while output is held");
    errno = 0;
    CHECK(!screen_dump_submit(path[0], source, sizeof(source), 2, 2, 12, 0, 1, 2, done, &results) && errno == EBUSY,
          "a stalled filesystem cannot grow the queue without bound");
    pthread_mutex_lock(&gate_mutex);
    release_gate = true;
    pthread_cond_signal(&gate_cond);
    pthread_mutex_unlock(&gate_mutex);
    screen_dump_finish();
    CHECK(results.count == 8, "shutdown drains and reports exactly eight accepted jobs");
    for (int i = 0; i < 8 && i < results.count; i++) {
        CHECK(!strcmp(results.path[i], path[i]), "completion preserves FIFO order %d", i);
        if (i == 4 || i == 5) CHECK(results.error[i] != 0, "I/O failure %d is reported", i);
        else CHECK(results.error[i] == 0 && valid_image(path[i]), "completed image %d matches original RGB pixels", i);
    }
    struct stat st;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path[4]);
    CHECK(stat(directory, &st) == 0 && S_ISDIR(st.st_mode) && access(tmp, F_OK) != 0,
          "failed atomic rename preserves the destination and removes the temporary file");
    for (int i = 0; i < 8; i++) if (i != 4 && i != 5) unlink(path[i]);
    rmdir(directory);
    rmdir(dir);
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
