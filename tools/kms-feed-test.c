/* Exercise qdev-host's production scanout state and KMS feed with a scoped mapping double.
 * No DRM device, GPU or guest is used. SPDX-License-Identifier: GPL-2.0-or-later */
#define main qdev_host_main_for_kms_feed_test
#include "../qdev-host.c"
#undef main

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) printf("PASS "); else { failures++; printf("FAIL "); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)
static bool map_fails;
static int map_calls;
static uint8_t pixels[16];
static void *fake_map(void *ud, int fd, size_t offset, size_t len)
{
    map_calls++;
    if (map_fails) { errno = ENOMEM; return NULL; }
    return pixels;
}
static void fake_unmap(void *ud, void *base, size_t len) { }

int main(void)
{
    disp.sinks = g_ptr_array_new();
    disp.maps.map = fake_map;
    disp.maps.unmap = fake_unmap;
    disp.maps.page = 4096;
    v2.flags = QDP_F_PLUGIN_DAMAGE;
    kmsb_scanout out = {0};
    CHECK(!kms_feed_scanout(NULL, &out), "initial absent picture has no scanout");
    errno = 0;
    CHECK(!disp_mmap(NULL, -1, 0, 4096) && errno == EBADF,
          "the real mmap failure retains EBADF after logging");

    qdp_scanout frame = { .enabled = true, .fd = 7, .width = 2, .height = 2, .stride = 8,
                          .pixman_format = 0x20020888 };
    map_fails = true;
    bool changed = disp_set_mode(&frame);
    out = (kmsb_scanout){0};
    bool have = kms_feed_scanout(NULL, &out);
    CHECK(changed && have && out.enabled && !out.pix && out.map_errno == ENOMEM,
          "enabled map failure is an unavailable picture with ENOMEM: changed=%d have=%d enabled=%d errno=%d",
          changed, have, out.enabled, out.map_errno);

    map_fails = false;
    changed = disp_set_mode(&frame);
    out = (kmsb_scanout){0};
    have = kms_feed_scanout(NULL, &out);
    CHECK(changed && have && out.enabled && out.pix == pixels && out.map_errno == 0,
          "a successful retry publishes the mapped picture and clears the error");

    qdp_scanout next = frame;
    next.offset = 4096;
    map_fails = true;
    int calls_before = map_calls;
    changed = disp_set_mode(&next);
    out = (kmsb_scanout){0};
    have = kms_feed_scanout(NULL, &out);
    CHECK(changed && map_calls == calls_before + 2 && have && out.enabled && !out.pix && out.map_errno == ENOMEM,
          "a failed slot flip and fresh map retain the map error");
    map_fails = false;
    disp_set_mode(&next);
    out = (kmsb_scanout){0};
    CHECK(kms_feed_scanout(NULL, &out) && out.pix == pixels && out.map_errno == 0,
          "the failed slot flip recovers on a later successful map");

    qdp_scanout disabled = next;
    disabled.enabled = false;
    disp_set_mode(&disabled);
    out = (kmsb_scanout){0};
    CHECK(!kms_feed_scanout(NULL, &out), "a deliberately disabled picture is absent");
    map_fails = true;
    disp_set_mode(&next);
    disp_set_mode(&disabled);
    out = (kmsb_scanout){0};
    CHECK(!kms_feed_scanout(NULL, &out), "disabling the same geometry after a map failure clears the error");

    disp_unmap();
    g_ptr_array_free(disp.sinks, TRUE);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
