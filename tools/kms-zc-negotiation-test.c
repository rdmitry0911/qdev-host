/* KMS-ZC-FLIP-01 revision 2: zero-copy KMS only for a plugin that retains its last two scanout buffers.
 *
 * The actual qdev-host.c is compiled below with only its executable main renamed (as kms-host-fetch-contract-test.c
 * does); the startup step under test is kms_negotiate_zero_copy(), which main() runs right after load_plugin().
 * The KMS sink's kms_set_allow_zero_copy() is a recording boundary double; the plugin descriptors are test doubles
 * carrying the two capability shapes (no plugin DSO, DRM device, GPU or guest).
 *
 * Oracle: qdp.h get_scanout() custody (the host is done with the previous buffer when it calls get_scanout()
 * again; the zero-copy sink is not covered) and QDP_F_SCANOUT_RETAIN2 (the plugin keeps the last two distinct
 * fetched buffers unwritten); DRM_MODE_PAGE_FLIP_EVENT keeps the old fb scanned until the event.  So an old plugin
 * (flags without RETAIN2, or ABI 1 with no flags) must get the copy path, a new one may get zero-copy flipping,
 * and --kms-copy always copies.
 */
#define _GNU_SOURCE
#define main qdev_host_unused_main
#include "qdev-host.c"
#undef main

static unsigned checks, failures;
static int allow_calls; static bool allow_value;
void kms_set_allow_zero_copy(kms_t *k, bool allow) { (void)k; allow_calls++; allow_value = allow; }
/* L118 residual (a): the owner's escalation hook, set by the same step (kms-sink.h); not under test here */
void kms_set_escalate(kms_t *k, void (*ask)(void *), void *ctx) { (void)k; (void)ask; (void)ctx; }
static void check(bool ok, const char *what) { printf("%s %s\n", ok ? "PASS" : "FAIL", what); fflush(stdout); checks++; failures += !ok; }

static qdp_device_ops plugin = { .name = "negotiation-test", .version = "test" };
static bool negotiate(uint32_t plugin_abi, uint32_t plugin_flags, bool kms_copy)
{
    static int fake_kms;
    plugin.abi_version = plugin_abi; plugin.flags = plugin_flags;
    ops = &plugin; abi = plugin_abi; memset(&v2, 0, sizeof(v2));
    if (abi >= 2) v2.flags = ops->flags;                  /* what load_plugin() takes from a v2+ plugin */
    opt.kms_copy = kms_copy; kms = (kms_t *)&fake_kms;
    allow_calls = 0; allow_value = true;
    kms_negotiate_zero_copy();
    return allow_calls == 1 && allow_value;
}
int main(void)
{
    check(!negotiate(4, QDP_F_PLUGIN_DAMAGE, false),
          "Z2-01 new host + old plugin (ABI 4, no QDP_F_SCANOUT_RETAIN2): copy path");
    check(negotiate(4, QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, false),
          "Z2-02 new host + new plugin (QDP_F_SCANOUT_RETAIN2): zero-copy page flips");
    check(!negotiate(4, QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, true),
          "Z2-03 --kms-copy keeps the copy path with a retaining plugin");
    check(!negotiate(1, QDP_F_SCANOUT_RETAIN2, false),
          "Z2-04 an ABI 1 plugin (no flags field) gets the copy path");
    check(!negotiate(2, 0, false), "Z2-05 a v2 polling plugin without the flag gets the copy path");
    kms = NULL; allow_calls = 0; kms_negotiate_zero_copy();
    check(allow_calls == 0, "Z2-06 no --kms: nothing to negotiate");
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
