/* display-verb: the control-socket "display <k> attach|detach" verb of a VM's gpu0r (L118 U6a); see display-verb.h.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "display-verb.h"

int display_verb_parse(const char *args, display_verb_t *v, const char **why)
{
    (void)args;
    memset(v, 0, sizeof(*v));
    *why = "not implemented";
    return -EINVAL;
}

const char *display_verb_reply(const display_verb_t *v, int r, char *buf, size_t len)
{
    (void)v; (void)r;
    snprintf(buf, len, "err unsupported");
    return buf;
}
