/* Pixman scanout channels used by the PPM sinks.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef QDEV_PPM_FORMAT_H
#define QDEV_PPM_FORMAT_H
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>

static inline bool ppm_shifts(uint32_t format, int *rs, int *gs, int *bs)
{
    if ((format >> 24) != 32) { errno = ENOTSUP; return false; }
    switch ((format >> 16) & 0xff) {
    case 2: *rs = 16; *gs = 8; *bs = 0; break;      /* ARGB */
    case 3: *rs = 0; *gs = 8; *bs = 16; break;      /* ABGR */
    case 8: *rs = 8; *gs = 16; *bs = 24; break;     /* BGRA */
    case 9: *rs = 24; *gs = 16; *bs = 8; break;     /* RGBA */
    default: errno = ENOTSUP; return false;
    }
    return true;
}

static inline unsigned ppm_byte(int shift)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return (unsigned)shift / 8;
#else
    return 3 - (unsigned)shift / 8;
#endif
}
#endif
