/* disp-frames: the Display1 receiver of a display process's guest display slot (L118 U6b-2); see disp-frames.h.
 * RED stub.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <stdlib.h>
#include "disp-frames.h"

struct dframes { kms_t *sink; };

dframes_t *dframes_new(const char *socket, kms_t *sink, const char *tag)
{
    dframes_t *f = calloc(1, sizeof(*f));
    if (f) f->sink = sink;
    return f;
}
void dframes_free(dframes_t *f) { free(f); }
bool dframes_registered(const dframes_t *f) { return false; }
unsigned dframes_attempts(const dframes_t *f) { return 0; }
