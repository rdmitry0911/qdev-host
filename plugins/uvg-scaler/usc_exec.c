/* SPDX-License-Identifier: GPL-2.0-or-later */
/* RED stub (L157 B1): the interface of usc_exec.h only; every function refuses.  The GREEN commit replaces it. */
#include "usc_exec.h"

#include <errno.h>
#include <string.h>

int usc_exec_init(usc_exec *x, const char *path) { (void)path; memset(x, 0, sizeof *x); x->fd = -1; return 0; }
int usc_exec_connect(usc_exec *x, int wait_ms) { (void)x; (void)wait_ms; return -ENOSYS; }
int usc_exec_connected(const usc_exec *x) { (void)x; return 0; }
uint32_t usc_exec_call(usc_exec *x, const usc_transform *t, int answer_ms) { (void)x; (void)t; (void)answer_ms; return 0xffffffffu; }
void usc_exec_close(usc_exec *x) { (void)x; }
