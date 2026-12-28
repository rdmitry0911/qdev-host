/*
 * Native test of the plugin's GPU selector (B13-G1-GPU-SELECT-01): production pvg-gpu-select.c.
 * Reference: QMetal's QMU_GPU grammar (qmetal tests/ml_gpu_select_tests.cpp 01a, the same accepted and malformed forms)
 * and the reload contract of pvg-gpu-select.h (coordinator 2026-12-18: plugin-side ",gpu=SEL" suffix; G1-R-HOLD-1: the
 * selector goes explicitly through qmu_get_private_physical_gpu_v1, never the environment; G4 report tokens).
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#include "pvg-gpu-select.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

/* stub QMetal table and create (boundary double) */
static char stub_sel[64], seen_at_create[64];
static int set_calls, creates;
static pthread_t create_tid;
static int stub_set(const char *sel)
{
    set_calls++;
    if (sel && !pvg_gpu_selector_valid(sel)) return -EINVAL;
    g_strlcpy(stub_sel, sel ? sel : "", sizeof stub_sel);
    return 0;
}
static int stub_probe(const char *sel) { (void)sel; return 0; }
static int stub_query(qmu_session *s, struct qmu_physical_identity_v1 *o) { (void)s; (void)o; return -EINVAL; }
static const struct qmu_private_physical_gpu_v1 stub_api = {
    QMU_PRIVATE_PHYSICAL_GPU_V1_VERSION, sizeof(struct qmu_private_physical_gpu_v1), stub_set, stub_probe, stub_query };
static void *stub_create(void *arg)
{
    creates++;
    create_tid = pthread_self();
    g_strlcpy(seen_at_create, stub_sel, sizeof seen_at_create);
    return arg;
}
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

    /* 01c create on a selector: set before create, cleared after (also on a NULL Session), on the calling thread;
     * a selector without the table refuses (no fallback); a refused selector never creates.  Stub table and create:
     * a boundary double of the QMetal instance, not GPU evidence. */
    void *out = (void *)0x1;
    stub_sel[0] = '\0';
    CHECK(pvg_gpu_create_with_selector(&stub_api, "0000:01:00.0", stub_create, (void *)0xabc, &out) == 0);
    CHECK(out == (void *)0xabc);
    CHECK(!strcmp(seen_at_create, "0000:01:00.0"));       /* the selector was set when create ran */
    CHECK(create_tid == pthread_self());                  /* on the calling thread */
    CHECK(stub_sel[0] == '\0' && set_calls == 2);         /* cleared after */
    out = (void *)0x1;
    CHECK(pvg_gpu_create_with_selector(&stub_api, "2d:00.1", stub_create, NULL, &out) == 0);
    CHECK(out == NULL && stub_sel[0] == '\0' && set_calls == 4);   /* a refused create: cleared too */
    out = (void *)0x1;
    creates = 0;
    CHECK(pvg_gpu_create_with_selector(NULL, "0000:01:00.0", stub_create, (void *)0xabc, &out) == -ENOTSUP);
    CHECK(out == NULL && creates == 0);                   /* no table: refused, never the default GPU */
    out = (void *)0x1;
    CHECK(pvg_gpu_create_with_selector(&stub_api, "gpu0", stub_create, (void *)0xabc, &out) == -EINVAL);
    CHECK(out == NULL && creates == 0 && stub_sel[0] == '\0');
    out = (void *)0x1;
    set_calls = 0;
    CHECK(pvg_gpu_create_with_selector(NULL, NULL, stub_create, (void *)0xdef, &out) == 0);
    CHECK(out == (void *)0xdef && creates == 1 && set_calls == 0);   /* no selector: create alone */
    CHECK(pvg_gpu_create_with_selector(&stub_api, "", stub_create, (void *)0xdef, &out) == 0);
    CHECK(set_calls == 0);

    /* 01d report tokens (G4): structured, no quote, before the report's first quoted value */
    char rep[256];
    struct qmu_physical_identity_v1 id;
    memset(&id, 0, sizeof id);
    id.version = QMU_PRIVATE_PHYSICAL_GPU_V1_VERSION;
    id.struct_size = sizeof id;
    for (int i = 0; i < 16; i++) id.device_uuid[i] = (uint8_t)(0x10 + i);
    id.vendor_id = 0x10de; id.device_id = 0x2704; id.driver_id = 4; id.driver_version = 0x8a8c4000u;
    id.has_pci = 1; id.pci_domain = 0; id.pci_bus = 0x2d; id.pci_device = 0; id.pci_function = 0;
    pvg_gpu_report_tokens(&id, rep, sizeof rep);
    CHECK(!strcmp(rep, "gpu_uuid=10111213-1415-1617-1819-1a1b1c1d1e1f gpu_pci=0000:2d:00.0 gpu_vendor=0x10de "
                       "gpu_device=0x2704 gpu_driver=4/0x8a8c4000 device_lost=0"));
    id.has_pci = 0; id.device_lost = 1; id.vendor_id = 0x10005; id.device_id = 0;
    pvg_gpu_report_tokens(&id, rep, sizeof rep);
    CHECK(!strcmp(rep, "gpu_uuid=10111213-1415-1617-1819-1a1b1c1d1e1f gpu_pci=none gpu_vendor=0x10005 "
                       "gpu_device=0x0000 gpu_driver=4/0x8a8c4000 device_lost=1"));
    pvg_gpu_report_tokens(NULL, rep, sizeof rep);
    CHECK(!strcmp(rep, "gpu_uuid=? gpu_pci=? device_lost=?"));
    char small[8];
    pvg_gpu_report_tokens(NULL, small, sizeof small);
    CHECK(strlen(small) < sizeof small);                  /* truncated, terminated */

    printf("%s pvg_gpu_select_test (%d failure%s)\n", failures ? "FAIL" : "PASS", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
