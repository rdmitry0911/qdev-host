/* SPDX-License-Identifier: GPL-2.0-or-later */
/* RED stub (L157 B1): the interface of usc_wire.h only; every function refuses.  The GREEN commit replaces it. */
#include "usc_wire.h"

usc_decision usc_decide(const uint8_t *req, uint64_t len, uint64_t wcap)
{
    usc_decision d = { USC_ACT_RESET, "unimplemented", 0 };
    (void)req; (void)len; (void)wcap;
    return d;
}
int usc_serve_caps(uint8_t req[USC_T1_LEN], usc_map_fn map, void *ctx) { (void)req; (void)map; (void)ctx; return -1; }
void usc_caps_encode(uint8_t out[USC_CAPS_LEN]) { (void)out; }
uint32_t usc_prepare_transform(uint8_t req[USC_T2_LEN], usc_transform *out) { (void)req; (void)out; return 0xffffffffu; }
void usc_set_status(uint8_t *req, uint32_t status) { (void)req; (void)status; }
