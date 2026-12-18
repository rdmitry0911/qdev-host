/*
 * Native test of the plugin's GPU selector (B13-G1-GPU-SELECT-01): production pvg-gpu-select.c.
 * Reference: QMetal's QMU_GPU grammar (qmetal tests/ml_gpu_select_tests.cpp 01a, the same accepted and malformed forms)
 * and the reload contract of pvg-gpu-select.h (coordinator 2026-12-18: plugin-side ",gpu=SEL" suffix).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "pvg-gpu-select.h"

#include <errno.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void split_ok(const char *token, const char *path, const char *gpu)
{
    char *p = (char *)0x1, *g = (char *)0x1;
    const int r = pvg_reload_target_split(token, &p, &g);
    if (r != 0) { printf("FAIL split [%s] r=%d\n", token, r); failures++; return; }
    CHECK(p && !strcmp(p, path));
    if (gpu) CHECK(g && !strcmp(g, gpu)); else CHECK(g == NULL);
    g_free(p);
    g_free(g);
}

static void split_bad(const char *token)
{
    char *p = NULL, *g = NULL;
    const int r = pvg_reload_target_split(token, &p, &g);
    if (r != -EINVAL) { printf("FAIL split accepted [%s] r=%d\n", token ? token : "(null)", r); failures++; }
    CHECK(p == NULL && g == NULL);
}

int main(void)
{
    /* 01a grammar: the QMetal forms */
    const char *good[] = {"", "0000:01:00.0", "10000:c3:1f.7", "2d:00.1", "00112233-4455-6677-8899-aabbccddeeff",
                          "00112233445566778899AABBCCDDEEFF"};
    const char *bad[] = {"gpu0", "01:00", "0000:01:00", "0000:01:00.8", "0000:01:20.0", "0000:100:00.0",
                         "0000:01:00.0x", " 0000:01:00.0", "0011223344556677889900aabbccddee0",
                         "0011223344556677889900aabbccdd", "00112233-4455-6677-8899-aabbccddeegg", "discrete"};
    for (size_t i = 0; i < G_N_ELEMENTS(good); i++)
        if (!pvg_gpu_selector_valid(good[i])) { printf("FAIL valid rejected [%s]\n", good[i]); failures++; }
    for (size_t i = 0; i < G_N_ELEMENTS(bad); i++)
        if (pvg_gpu_selector_valid(bad[i])) { printf("FAIL malformed accepted [%s]\n", bad[i]); failures++; }
    CHECK(pvg_gpu_selector_valid(NULL));

    /* 01b reload target split */
    split_ok("/opt/pkg/lib/libmlapi.so", "/opt/pkg/lib/libmlapi.so", NULL);
    split_ok("/opt/pkg/lib/libmlapi.so,gpu=0000:01:00.0", "/opt/pkg/lib/libmlapi.so", "0000:01:00.0");
    split_ok("/opt/a,b/libmlapi.so,gpu=00112233-4455-6677-8899-aabbccddeeff", "/opt/a,b/libmlapi.so",
             "00112233-4455-6677-8899-aabbccddeeff");                       /* a comma in the path */
    split_ok("/x,gpu=1/libmlapi.so,gpu=2d:00.1", "/x,gpu=1/libmlapi.so", "2d:00.1");   /* the LAST ",gpu=" */
    split_bad(NULL);
    split_bad("");
    split_bad(",gpu=0000:01:00.0");                                         /* empty path */
    split_bad("/opt/pkg/lib/libmlapi.so,gpu=");                             /* empty selector */
    split_bad("/opt/pkg/lib/libmlapi.so,gpu=gpu0");                         /* malformed: refused before teardown */

    /* 01c apply / restore */
    unsetenv("QMU_GPU");
    char *prev = (char *)0x1;
    pvg_gpu_selector_apply("0000:01:00.0", &prev);
    CHECK(prev == NULL);
    CHECK(getenv("QMU_GPU") && !strcmp(getenv("QMU_GPU"), "0000:01:00.0"));
    char *prev2 = NULL;
    pvg_gpu_selector_apply("2d:00.1", &prev2);
    CHECK(prev2 && !strcmp(prev2, "0000:01:00.0"));
    CHECK(getenv("QMU_GPU") && !strcmp(getenv("QMU_GPU"), "2d:00.1"));
    pvg_gpu_selector_apply(prev2, NULL);                                    /* restore */
    CHECK(getenv("QMU_GPU") && !strcmp(getenv("QMU_GPU"), "0000:01:00.0"));
    g_free(prev2);
    pvg_gpu_selector_apply(NULL, NULL);
    CHECK(getenv("QMU_GPU") == NULL);
    pvg_gpu_selector_apply("", NULL);
    CHECK(getenv("QMU_GPU") == NULL);

    printf("%s pvg_gpu_select_test (%d failure%s)\n", failures ? "FAIL" : "PASS", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
