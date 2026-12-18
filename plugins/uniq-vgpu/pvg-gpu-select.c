/* uniq-vgpu plugin: the physical GPU of the backend Session (contract in pvg-gpu-select.h). */
#include "pvg-gpu-select.h"

#include <errno.h>
#include <glib.h>
#include <stdlib.h>
#include <string.h>

bool pvg_gpu_selector_valid(const char *sel) { (void)sel; return false; }   /* RED: not implemented */

int pvg_reload_target_split(const char *token, char **path_out, char **gpu_out)
{
    (void)token; (void)path_out; (void)gpu_out;
    return -EINVAL;
}

void pvg_gpu_selector_apply(const char *sel, char **prev_out) { (void)sel; if (prev_out) *prev_out = NULL; }
