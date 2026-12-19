/* SPDX-License-Identifier: GPL-2.0-or-later */
/* RED stub (L157 B1): the interface of usc_virtq.h only; every function refuses.  The GREEN commit replaces it. */
#include "usc_virtq.h"

int usc_vq_ready(const usc_vq *vq) { (void)vq; return 0; }
int usc_vq_pop(usc_vq *vq, usc_map_fn map, void *ctx, usc_chain *c) { (void)vq; (void)map; (void)ctx; (void)c; return 0; }
int usc_vq_gather(const usc_chain *c, usc_map_fn map, void *ctx, uint8_t *buf, size_t n)
{ (void)c; (void)map; (void)ctx; (void)buf; (void)n; return -1; }
int usc_vq_scatter(const usc_chain *c, usc_map_fn map, void *ctx, const uint8_t *src, size_t n)
{ (void)c; (void)map; (void)ctx; (void)src; (void)n; return -1; }
int usc_vq_retire(usc_vq *vq, usc_map_fn map, void *ctx, uint16_t head, uint32_t len)
{ (void)vq; (void)map; (void)ctx; (void)head; (void)len; return -1; }
