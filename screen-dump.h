/* Owned snapshots for PPM output.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef QDEV_SCREEN_DUMP_H
#define QDEV_SCREEN_DUMP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Runs on the output worker after atomic publication or a terminal error.
 * The callback and its context must remain valid until screen_dump_finish(). */
typedef void (*screen_dump_done_fn)(const char *path, uint32_t width, uint32_t height, int error, void *context);

/* Called on the event loop, serialized with screen_dump_finish(). Capture
 * width*height 32-bit pixels now; source_size and stride describe the
 * readable input, and r/g/b are byte positions within each pixel. File output
 * uses an owned snapshot and returns independently of the caller and source.
 * On failure no job is accepted and errno describes the reason. */
bool screen_dump_submit(const char *path, const uint8_t *source, size_t source_size,
                        uint32_t width, uint32_t height, size_t stride,
                        unsigned r, unsigned g, unsigned b,
                        screen_dump_done_fn done, void *context);

/* Finish accepted jobs and join the worker during host shutdown. */
void screen_dump_finish(void);
#endif
