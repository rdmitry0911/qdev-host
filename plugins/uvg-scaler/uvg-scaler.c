/* SPDX-License-Identifier: GPL-2.0-or-later */
/* RED stub (L157 B1): the qdp plugin entry only; setup refuses everything.  The GREEN commit replaces it. */
#define _GNU_SOURCE
#include <errno.h>
#include <stddef.h>

#include <libvfio-user.h>

#include "qdp.h"

static int usc_setup(vfu_ctx_t *ctx, const char *args, const qdp_host_env *env, void **priv)
{ (void)ctx; (void)args; (void)env; (void)priv; return -ENOSYS; }
static void usc_teardown(void *priv) { (void)priv; }
static int usc_reset(void *priv, vfu_reset_type_t type) { (void)priv; (void)type; return 0; }
static int usc_quiesce(void *priv) { (void)priv; return 0; }
static void usc_resume(void *priv) { (void)priv; }
static void usc_dma_register(void *priv, const qdp_dma_region *r) { (void)priv; (void)r; }
static void usc_dma_unregister(void *priv, const qdp_dma_region *r) { (void)priv; (void)r; }
static const char *usc_backend_report(void *priv, char *buf, size_t len) { (void)priv; (void)buf; (void)len; return NULL; }

static const qdp_device_ops ops = {
    .abi_version = QDP_ABI_VERSION, .name = "uvg-scaler", .version = "red-stub",
    .setup = usc_setup, .teardown = usc_teardown, .reset = usc_reset, .quiesce = usc_quiesce, .resume = usc_resume,
    .dma_register = usc_dma_register, .dma_unregister = usc_dma_unregister, .backend_report = usc_backend_report,
};

__attribute__((visibility("default")))
const qdp_device_ops *qdp_plugin_v1(void) { return &ops; }
