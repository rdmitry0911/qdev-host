/* Screenshot snapshot and PPM worker.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "screen-dump.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct dump_job {
    struct dump_job *next;
    char *path;
    uint8_t *pixels;
    uint32_t width, height;
    unsigned r, g, b;
    screen_dump_done_fn done;
    void *context;
};

/* A single FIFO keeps successive captures in order and bounds memory if the
 * output filesystem stalls. The counter includes the job being written. */
#define DUMP_MAX_OUTSTANDING 8
static pthread_mutex_t dump_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t dump_cond = PTHREAD_COND_INITIALIZER;
static pthread_t dump_thread;
static struct dump_job *dump_head, *dump_tail;
static unsigned dump_outstanding;
static bool dump_running, dump_stopping;

static int io_error(void) { return errno ? errno : EIO; }

/* Publish only complete P6 files. Input pixels are packed cached memory and
 * all dimensions, channel positions and path belong to the job. */
static int write_job(const struct dump_job *job)
{
    size_t plen = strlen(job->path);
    if (plen > SIZE_MAX - 5) return ENAMETOOLONG;
    char *tmp = malloc(plen + 5);
    if (!tmp) return ENOMEM;
    memcpy(tmp, job->path, plen);
    memcpy(tmp + plen, ".tmp", 5);
    FILE *f = fopen(tmp, "wb");
    if (!f) { int error = io_error(); free(tmp); return error; }

    int error = 0;
    size_t rgb_size = (size_t)job->width * 3;
    uint8_t *row = malloc(rgb_size);
    if (!row) error = ENOMEM;
    errno = 0;
    if (!error && fprintf(f, "P6\n%u %u\n255\n", job->width, job->height) < 0) error = io_error();
    for (uint32_t y = 0; !error && y < job->height; y++) {
        const uint8_t *src = job->pixels + (size_t)y * job->width * 4;
        for (uint32_t x = 0; x < job->width; x++) {
            row[(size_t)x * 3] = src[(size_t)x * 4 + job->r];
            row[(size_t)x * 3 + 1] = src[(size_t)x * 4 + job->g];
            row[(size_t)x * 3 + 2] = src[(size_t)x * 4 + job->b];
        }
        errno = 0;
        if (fwrite(row, 1, rgb_size, f) != rgb_size) error = io_error();
    }
    free(row);
    errno = 0;
    if (fclose(f) != 0 && !error) error = io_error();
    if (!error && rename(tmp, job->path) != 0) error = io_error();
    if (error) unlink(tmp);
    free(tmp);
    return error;
}

static void *dump_worker(void *unused)
{
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&dump_mutex);
        while (!dump_head && !dump_stopping) pthread_cond_wait(&dump_cond, &dump_mutex);
        if (!dump_head && dump_stopping) { pthread_mutex_unlock(&dump_mutex); break; }
        struct dump_job *job = dump_head;
        dump_head = job->next;
        if (!dump_head) dump_tail = NULL;
        pthread_mutex_unlock(&dump_mutex);

        int error = write_job(job);
        if (job->done) job->done(job->path, job->width, job->height, error, job->context);
        else if (error) fprintf(stderr, "screen dump: %s: %s\n", job->path, strerror(error));
        free(job->pixels);
        free(job->path);
        free(job);
        pthread_mutex_lock(&dump_mutex);
        dump_outstanding--;
        pthread_mutex_unlock(&dump_mutex);
    }
    return NULL;
}

bool screen_dump_submit(const char *path, const uint8_t *source, size_t source_size,
                        uint32_t width, uint32_t height, size_t stride,
                        unsigned r, unsigned g, unsigned b,
                        screen_dump_done_fn done, void *context)
{
    if (!path || !*path || !source || !width || !height || r > 3 || g > 3 || b > 3) {
        errno = EINVAL; return false;
    }
    size_t row_size = (size_t)width * 4;
    if (row_size / 4 != width || stride < row_size || height > SIZE_MAX / row_size ||
        (height > 1 && stride > (SIZE_MAX - row_size) / (height - 1)) ||
        source_size < (size_t)(height - 1) * stride + row_size) {
        errno = EOVERFLOW; return false;
    }
    struct dump_job *job = calloc(1, sizeof(*job));
    if (!job) return false;
    job->path = strdup(path);
    job->pixels = malloc(row_size * height);
    if (!job->path || !job->pixels) {
        free(job->pixels); free(job->path); free(job); errno = ENOMEM; return false;
    }
    job->width = width; job->height = height; job->r = r; job->g = g; job->b = b;
    job->done = done; job->context = context;
    for (uint32_t y = 0; y < height; y++)
        memcpy(job->pixels + (size_t)y * row_size, source + (size_t)y * stride, row_size);

    pthread_mutex_lock(&dump_mutex);
    int error = 0;
    if (dump_stopping) error = ESHUTDOWN;
    else if (dump_outstanding >= DUMP_MAX_OUTSTANDING) error = EBUSY;
    else if (!dump_running) {
        error = pthread_create(&dump_thread, NULL, dump_worker, NULL);
        if (!error) dump_running = true;
    }
    if (!error) {
        if (dump_tail) dump_tail->next = job;
        else dump_head = job;
        dump_tail = job;
        dump_outstanding++;
        pthread_cond_signal(&dump_cond);
    }
    pthread_mutex_unlock(&dump_mutex);
    if (error) {
        free(job->pixels); free(job->path); free(job); errno = error; return false;
    }
    return true;
}

void screen_dump_finish(void)
{
    pthread_mutex_lock(&dump_mutex);
    if (!dump_running) { pthread_mutex_unlock(&dump_mutex); return; }
    dump_stopping = true;
    pthread_cond_signal(&dump_cond);
    pthread_mutex_unlock(&dump_mutex);
    pthread_join(dump_thread, NULL);
    pthread_mutex_lock(&dump_mutex);
    dump_running = false;
    dump_stopping = false;
    pthread_mutex_unlock(&dump_mutex);
}
