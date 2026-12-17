/* display-verb-test - L118 U6a: gpu0r's control-socket "display <k> attach|detach" verb (production qdev-host.c
 * ctl_command and display-verb.c) in front of a qdp v5 plugin double that records what it is handed.
 *
 * Contract sources (the oracle; not derived from display-verb.c or qdev-host.c):
 *   - the client lines and the replies the client relies on: qdev-host disp-follow.h (U4, main f08f5f3 + U4 R2
 *     5a55629): "display <k> attach <W>x<H>@<Hz>[,...] [mm=<W>x<H>] [serial=<n>] [name=<percent-encoded>]" (refresh
 *     "%.6f", preferred first; name: every byte but [0-9A-Za-z._-] as %XX), "display <k> detach"; the client treats
 *     "ok..." as attached / detached, "err no-slot" as no slot, "err not-attached" as a detach already done;
 *   - the plugin operations and their results: qdp.h v5 display_attach / display_detach (this unit's ABI);
 *   - QMetal's limits the plugin passes on: QMU_DISPLAY_MODE_LIST_MAX 128, QMU_DISPLAY_NAME_MAX 14 (with the NUL)
 *     (qmetal_unified.h); the EDID product name is at most 13 bytes (EDID 1.4 display descriptor 0xFC).
 * No plugin, device, guest or monitor: a boundary double of the plugin, not E2E evidence.
 *
 *   DV-01 U4's attach line (DF-01's monitor) reaches display_attach(1) with the three modes in order, 600x340 mm,
 *         serial 16909060 and the name "DELL U2720Q"; the reply starts "ok attached"
 *   DV-02 "display 1 detach" reaches display_detach(1); the reply starts "ok detached"
 *   DV-03 plugin results: -ENOENT "err no-slot", -ENOTCONN (detach) "err not-attached", -ENODEV "err stopped",
 *         -EINVAL "err invalid", -EIO another "err ..."
 *   DV-04 lines that do not parse answer "err usage: ..." and call nothing
 *   DV-05 128 modes are handed over; 129 are a usage error
 *   DV-06 a plugin of ABI 4, and an ABI-5 plugin without the operations: "err unsupported", nothing called
 *   DV-07 (L130 PANEL-MODES-01) "display-reconnect": the --kms panel's guest list (its probe's, panel-modes.h) to
 *         display_attach(0) - the primary display's monitor (qdp.h v5) - with the panel's mm, EDID serial and name;
 *         "ok reconnected <n> mode(s) ..."; no panel: "err no panel..." and nothing called; plugin results -ENOTSUP
 *         and -ENOENT (a plugin from before: port 0 is no slot) "err unsupported...", -ENODEV "err stopped", -EINVAL
 *         "err invalid..."; ABI 4: "err unsupported"; a reload in progress: "err busy..." (as swap); extra words:
 *         "err usage: ..."
 *   DV-08 the panel's list is offered once both are known - the probe's list and the plugin's setup - whichever
 *         comes last; nothing before
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define main qdev_host_unused_main
#include "qdev-host.c"
#undef main
#include <math.h>
#include "display-verb.h"

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) printf("PASS "); else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)

/* ------------------------------------------------------------------ the qdp v5 plugin double */
static struct {
    int attaches, detaches, ret;
    uint32_t port;
    qdp_display_attach a;
    qdp_display_mode modes[QDP_DISPLAY_MODES_MAX];
} TP;
static int tp_attach(void *p, uint32_t port, const qdp_display_attach *a)
{
    (void)p;
    TP.attaches++;
    TP.port = port;
    TP.a = *a;
    if (a->modes && a->nmodes <= QDP_DISPLAY_MODES_MAX) memcpy(TP.modes, a->modes, sizeof(TP.modes[0]) * a->nmodes);
    TP.a.modes = TP.modes;
    return TP.ret;
}
static int tp_detach(void *p, uint32_t port)
{
    (void)p;
    TP.detaches++;
    TP.port = port;
    return TP.ret;
}
static qdp_device_ops tp_ops = { .abi_version = 5, .name = "display-verb-double", .version = "test",
                                 .display_attach = tp_attach, .display_detach = tp_detach };
static qdp_device_ops tp_ops_none = { .abi_version = 5, .name = "display-verb-none", .version = "test" };
static qdp_device_ops tp_ops_v4 = { .abi_version = 4, .name = "display-verb-v4", .version = "test",
                                    .display_attach = tp_attach, .display_detach = tp_detach };

static void use(qdp_device_ops *o) { ops = o; priv = &TP; abi = o->abi_version; }
static void clear(void) { memset(&TP, 0, sizeof(TP)); }

/* ------------------------------------------------------------------ one control line through ctl_command */
static int sv[2];
static char reply[1024];
static const char *cmd(const char *line)
{
    static char buf[16384];
    snprintf(buf, sizeof(buf), "%s", line);
    ctl_t c;
    memset(&c, 0, sizeof(c));
    c.fd = sv[0];
    ctl_command(&c, buf);
    size_t n = 0;
    char ch;
    while (n + 1 < sizeof(reply) && recv(sv[1], &ch, 1, MSG_DONTWAIT) == 1 && ch != '\n') reply[n++] = ch;
    reply[n] = 0;
    return reply;
}
static bool starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
static bool mode_is(int i, uint32_t w, uint32_t h, double hz)
{
    return TP.modes[i].width == w && TP.modes[i].height == h && fabs(TP.modes[i].refresh_hz - hz) < 1e-6;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) { perror("socketpair"); return 2; }

    /* DV-01: the line U4's DF-01 expects disp-follow to send for its test monitor */
    use(&tp_ops); clear();
    const char *r = cmd("display 1 attach 2560x1440@60.000000,1920x1080@60.000000,1280x720@75.000000 mm=600x340 "
                        "serial=16909060 name=DELL%20U2720Q");
    CHECK(TP.attaches == 1 && TP.port == 1 && TP.a.size >= sizeof(qdp_display_attach) && TP.a.nmodes == 3 &&
          mode_is(0, 2560, 1440, 60.0) && mode_is(1, 1920, 1080, 60.0) && mode_is(2, 1280, 720, 75.0),
          "DV-01 display_attach(%u) with %u modes: %ux%u@%g, %ux%u@%g, %ux%u@%g", TP.port, TP.a.nmodes,
          TP.modes[0].width, TP.modes[0].height, TP.modes[0].refresh_hz, TP.modes[1].width, TP.modes[1].height,
          TP.modes[1].refresh_hz, TP.modes[2].width, TP.modes[2].height, TP.modes[2].refresh_hz);
    CHECK(TP.a.width_mm == 600 && TP.a.height_mm == 340 && TP.a.has_serial && TP.a.serial == 16909060u &&
          !strcmp(TP.a.name, "DELL U2720Q"), "DV-01 %ux%u mm, serial %s%u, name '%s'", TP.a.width_mm, TP.a.height_mm,
          TP.a.has_serial ? "" : "(none) ", TP.a.serial, TP.a.name);
    CHECK(starts(r, "ok attached"), "DV-01 reply '%s'", r);
    /* without the optional words: no size, serial or name */
    clear();
    r = cmd("display 2 attach 1024x768@60.004000");
    CHECK(TP.attaches == 1 && TP.port == 2 && TP.a.nmodes == 1 && mode_is(0, 1024, 768, 60.004) && TP.a.width_mm == 0 &&
          TP.a.height_mm == 0 && !TP.a.has_serial && TP.a.name[0] == 0 && starts(r, "ok attached"),
          "DV-01 a bare list: port %u, %u mode(s), no size/serial/name; '%s'", TP.port, TP.a.nmodes, r);

    /* DV-02 */
    clear();
    r = cmd("display 1 detach");
    CHECK(TP.detaches == 1 && TP.attaches == 0 && TP.port == 1 && starts(r, "ok detached"), "DV-02 display_detach(%u); "
          "reply '%s'", TP.port, r);

    /* DV-03 */
    clear(); TP.ret = -ENOENT;
    r = cmd("display 3 attach 1920x1080@60.000000");
    CHECK(TP.attaches == 1 && !strcmp(r, "err no-slot"), "DV-03 attach -ENOENT: '%s'", r);
    clear(); TP.ret = -ENOENT;
    r = cmd("display 3 detach");
    CHECK(TP.detaches == 1 && !strcmp(r, "err no-slot"), "DV-03 detach -ENOENT: '%s'", r);
    clear(); TP.ret = -ENOTCONN;
    r = cmd("display 1 detach");
    CHECK(TP.detaches == 1 && !strcmp(r, "err not-attached"), "DV-03 detach -ENOTCONN: '%s'", r);
    clear(); TP.ret = -ENODEV;
    r = cmd("display 1 attach 1920x1080@60.000000");
    CHECK(!strcmp(r, "err stopped"), "DV-03 -ENODEV: '%s'", r);
    clear(); TP.ret = -EINVAL;
    r = cmd("display 1 attach 1920x1080@60.000000");
    CHECK(!strcmp(r, "err invalid"), "DV-03 -EINVAL: '%s'", r);
    clear(); TP.ret = -EIO;
    r = cmd("display 1 attach 1920x1080@60.000000");
    CHECK(starts(r, "err ") && strcmp(r, "err no-slot") && strcmp(r, "err not-attached") && !starts(r, "err usage"),
          "DV-03 -EIO: '%s'", r);

    /* DV-04 */
    static const char *bad[] = {
        "display", "display 1", "display x detach", "display 16 detach", "display -1 detach", "display 1 frob",
        "display 1 detach now", "display 1 attach", "display 1 attach 0x1080@60", "display 1 attach 1920x0@60",
        "display 1 attach 1920x1080", "display 1 attach 1920x1080@0", "display 1 attach 1920x1080@abc",
        "display 1 attach 1920x1080@60,", "display 1 attach 1920*1080@60", "display 1 attach 1920x1080@60 mm=600",
        "display 1 attach 1920x1080@60 mm=0x340", "display 1 attach 1920x1080@60 serial=x",
        "display 1 attach 1920x1080@60 serial=4294967296", "display 1 attach 1920x1080@60 name=%ZZ",
        "display 1 attach 1920x1080@60 name=%00", "display 1 attach 1920x1080@60 name=ABCDEFGHIJKLMN",
        "display 1 attach 1920x1080@60 color=1", "display 1 attach 1920x1080@60 mm=600x340 mm=600x340",
    };
    use(&tp_ops); clear();
    int usage = 0;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        r = cmd(bad[i]);
        if (starts(r, "err usage:")) usage++;
        else printf("INFO DV-04 '%s' -> '%s'\n", bad[i], r);
    }
    CHECK(usage == (int)(sizeof(bad) / sizeof(bad[0])) && TP.attaches == 0 && TP.detaches == 0,
          "DV-04 %d of %zu malformed lines answered 'err usage: ...'; plugin calls %d/%d", usage,
          sizeof(bad) / sizeof(bad[0]), TP.attaches, TP.detaches);
    r = cmd("display 1 attach 1920x1080@60 name=ABCDEFGHIJKLM");     /* 13 bytes: the EDID maximum */
    CHECK(TP.attaches == 1 && !strcmp(TP.a.name, "ABCDEFGHIJKLM") && starts(r, "ok"), "DV-04 a 13-byte name is "
          "accepted ('%s', '%s')", TP.a.name, r);

    /* DV-05 */
    static char line[16384];
    size_t o = (size_t)snprintf(line, sizeof(line), "display 1 attach ");
    for (int i = 0; i < 129; i++)
        o += (size_t)snprintf(line + o, sizeof(line) - o, "%s%ux%u@60.000000", i ? "," : "", 640 + i, 480);
    clear();
    r = cmd(line);
    CHECK(TP.attaches == 0 && starts(r, "err usage:"), "DV-05 129 modes: '%.40s', no call", r);
    *strrchr(line, ',') = 0;                                         /* 128 modes */
    clear();
    r = cmd(line);
    CHECK(TP.attaches == 1 && TP.a.nmodes == 128 && mode_is(127, 767, 480, 60.0) && starts(r, "ok attached"),
          "DV-05 128 modes handed over (%u; the last %ux%u)", TP.a.nmodes, TP.modes[127].width, TP.modes[127].height);

    /* DV-06 */
    use(&tp_ops_v4); clear();
    r = cmd("display 1 attach 1920x1080@60.000000");
    const char *r2 = strdup(cmd("display 1 detach"));
    CHECK(TP.attaches == 0 && TP.detaches == 0 && starts(r, "err unsupported") && starts(r2, "err unsupported"),
          "DV-06 ABI 4: '%s' / '%s', nothing called", r, r2);
    use(&tp_ops_none); clear();
    r = cmd("display 1 attach 1920x1080@60.000000");
    CHECK(TP.attaches == 0 && starts(r, "err unsupported"), "DV-06 ABI 5 without the operations: '%s'", r);

    /* DV-07 */
    use(&tp_ops); clear();
    memset(&host_panel, 0, sizeof(host_panel));
    host_panel_known = false;
    r = cmd("display-reconnect");
    CHECK(TP.attaches == 0 && starts(r, "err no panel"), "DV-07 no --kms panel: '%s', nothing called", r);
    host_panel = (panel_list_t){ .n = 3, .modes = { { 3840, 2160, 30.0 }, { 2560, 1440, 59.951 }, { 1920, 1080, 60.0 } },
                                 .mm_w = 600, .mm_h = 340, .edid = true, .serial = 16909060, .name = "DELL U2720Q" };
    host_panel_known = true;
    clear();
    r = cmd("display-reconnect");
    CHECK(TP.attaches == 1 && TP.port == 0 && TP.a.size >= sizeof(qdp_display_attach) && TP.a.nmodes == 3 &&
          mode_is(0, 3840, 2160, 30.0) && mode_is(1, 2560, 1440, 59.951) && mode_is(2, 1920, 1080, 60.0) &&
          TP.a.width_mm == 600 && TP.a.height_mm == 340 && TP.a.has_serial && TP.a.serial == 16909060u &&
          !strcmp(TP.a.name, "DELL U2720Q") && starts(r, "ok reconnected 3 mode(s)"),
          "DV-07 display_attach(%u) with %u modes, %ux%u mm, serial %u, name '%s'; reply '%s'", TP.port, TP.a.nmodes,
          TP.a.width_mm, TP.a.height_mm, TP.a.serial, TP.a.name, r);
    static const struct { int ret; const char *want; } res[] = {
        { -ENOTSUP, "err unsupported" }, { -ENOENT, "err unsupported" }, { -ENODEV, "err stopped" },
        { -EINVAL, "err invalid" }, { -EIO, "err " },
    };
    for (size_t i = 0; i < sizeof(res) / sizeof(res[0]); i++) {
        clear(); TP.ret = res[i].ret;
        r = cmd("display-reconnect");
        CHECK(TP.attaches == 1 && starts(r, res[i].want) && !starts(r, "err usage"), "DV-07 plugin %d: '%s'",
              res[i].ret, r);
    }
    use(&tp_ops_v4); clear();
    r = cmd("display-reconnect");
    CHECK(TP.attaches == 0 && starts(r, "err unsupported"), "DV-07 ABI 4: '%s', nothing called", r);
    use(&tp_ops); clear();
    reload_job = (reload_job_t *)&TP;              /* any non-NULL: a reload in progress */
    r = cmd("display-reconnect");
    reload_job = NULL;
    CHECK(TP.attaches == 0 && starts(r, "err busy"), "DV-07 during a reload: '%s', nothing called", r);
    clear();
    r = cmd("display-reconnect now");
    CHECK(TP.attaches == 0 && starts(r, "err usage:"), "DV-07 extra words: '%s', nothing called", r);

    /* DV-08 */
    use(&tp_ops); clear();
    plugin_set_up = false;
    panel_modes_ready("probe");
    int before = TP.attaches;
    plugin_set_up = true;
    panel_modes_ready("setup");
    CHECK(before == 0 && TP.attaches == 1 && TP.port == 0 && TP.a.nmodes == 3, "DV-08 the probe's list before the "
          "plugin's setup: nothing (%d); after it: one display_attach(%u) with %u modes", before, TP.port, TP.a.nmodes);
    clear();
    host_panel_known = false;
    panel_modes_ready("probe");
    CHECK(TP.attaches == 0, "DV-08 no panel list: nothing offered (%d)", TP.attaches);

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
