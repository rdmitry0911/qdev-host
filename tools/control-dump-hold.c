/* Test-only output boundary: hold the specified PPM open until a FIFO signal.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

FILE *fopen(const char *path, const char *mode)
{
    static FILE *(*real_fopen)(const char *, const char *);
    if (!real_fopen) real_fopen = dlsym(RTLD_NEXT, "fopen");
    const char *hold = getenv("QMAC_HOLD_FILE");
    const char *marker = getenv("QMAC_HOLD_MARKER");
    const char *fifo = getenv("QMAC_HOLD_FIFO");
    if (hold && marker && fifo && !strcmp(path, hold) && !strcmp(mode, "wb")) {
        int m = open(marker, O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
        if (m >= 0) close(m);
        int fd = open(fifo, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { char ch; (void)read(fd, &ch, 1); close(fd); }
    }
    return real_fopen(path, mode);
}
