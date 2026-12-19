/* pvg-scaler.c - the scaler executor's USC1 listener (pvg-scaler.h; D-MIRROR-PANEL-FREEZE block B2, lane L158).
 * RED stub: no listener.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "pvg-scaler.h"

#include <errno.h>
#include <string.h>

int pvg_scaler_start(const char *path, pvg_scaler_exec_fn exec, pvg_scaler_log_fn log, void *opaque,
                     PvgScaler **out)
{
    (void)path; (void)exec; (void)log; (void)opaque; (void)out;
    return -ENOSYS;   /* RED stub */
}

void pvg_scaler_stop(PvgScaler *x)
{
    (void)x;
}

void pvg_scaler_stats(PvgScaler *x, PvgScalerStats *out)
{
    (void)x;
    if (out) {
        memset(out, 0, sizeof *out);
    }
}
