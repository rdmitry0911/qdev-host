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
 *         "ok the plugin took the panel's list of <n> mode(s) ..."; no panel: "err no panel..." and nothing called; plugin results -ENOTSUP
 *         and -ENOENT (a plugin from before: port 0 is no slot) "err unsupported...", -ENODEV "err stopped", -EINVAL
 *         "err invalid..."; ABI 4: "err unsupported"; a reload in progress: "err busy..." (as swap); extra words:
 *         "err usage: ..."
 *   DV-08 the panel's list is offered once both are known - the probe's list and the plugin's setup - whichever
 *         comes last; nothing before
 *   DV-09 (D-L165-PANEL-REOFFER) an offer the plugin refused because the device was stopped (-ENODEV, qdp.h
 *         display_attach: "the device is stopped", its only transient result; uniq-vgpu keeps no list then) is offered
 *         again, once, when a reload succeeds (the device takes host ingress again: the recovery rule, qdev-host
 *         1f05052), on the direct path and the job path; the reload's reply still starts "ok reloaded PATH" and names
 *         the re-offer.  An accepted list (the plugin reinstalls it in every re-created Session itself, uniq-vgpu
 *         pvg_reinstall_ui_info_mode_list) and a refusal that is a verdict (-ENOTSUP, -EINVAL, -EIO) are not offered
 *         again, and those reloads' replies are unchanged.  A failed reload, a no-change refusal (busy, usage,
 *         unsupported) and a re-offer refused again leave it owed; an accepted display-reconnect settles it.
 *           a the probe-end offer refused, the device unavailable: the recovering reload re-offers it
 *           b an accepted offer: no re-offer, the reply unchanged
 *           c a verdict (-ENOTSUP, -EINVAL, -EIO): no re-offer, the reply unchanged
 *           d a failed reload: no re-offer; the next successful one re-offers
 *           e the re-offer refused (-ENODEV) again: still owed; accepted: settled
 *           f an accepted display-reconnect settles it: no re-offer at the next reload
 *           g no-change replies (busy, usage, unsupported): no re-offer; still owed
 *           h the job path (reload_job_stopped, no QMP stop): one re-offer
 *           i the panel's list gone: the re-offer answers "err no panel", nothing is attached, it is settled
 *   DV-10 (D-L165-SLOT-REPLAY-REFUSED-HOST-STATE; oracle: the FIX_CANDIDATE's reply grammar, AUDIT-DRAFT-SLOT-REPLAY-
 *         REFUSED-HOST-STATE.md section 4 K1, and uniq-vgpu's report token slot<k>_kept=pending|attached|refused in
 *         the structured part) an attach the plugin accepted with 0 while its report names slot<k>_kept=pending is
 *         answered "ok kept <k> <n> mode(s)"; another slot's token, no token or no report: "ok attached ..." as
 *         before.  "display <k> status" answers "ok status <k> pending|attached|refused|none" from that token, calls
 *         no plugin operation and logs no record; two tokens or another value: "err ..."; no report or ABI 4:
 *         "err unsupported"; extra words: "err usage: ..."
 *   DV-11 (L177 SLOT-FRAME-STATS; oracle: the lane brief's token names, uniq-vgpu's report tokens
 *         slot<k>_signals|merged|dropped|jobs|job_ms_sum|job_ms_max per exported slot) the control "stats" reply
 *         repeats exactly those report tokens (whole, with their values, in the report's order) after qdev-host's own
 *         fields, as it repeats the intx_* / irq_* tokens; a slot<k>_kept token, another slot<k>_ name, a token
 *         without a slot number and one after the first quoted value are not repeated.  R2 (QMAC REWORK
 *         20261223T182649Z finding 1): slot<k>_ingress and slot<k>_jobs_timed too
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
    int reloads, reload_ret, avail;        /* DV-09: the reload op's calls and result; device_available in the report */
    char kept[512];                        /* DV-10: slot<k>_kept tokens in the report's structured part */
    char tail[256];                        /* DV-11: free text after the first quoted value */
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

/* DV-09: a v5 double with the reload operations (qdp.h v4 reload / backend_report), the report in the uniq-vgpu
 * layout so that qdev-host's admission reads device_available from its structured prefix */
static int tp_reload(void *p, const char *path, uint32_t flags)
{
    (void)p; (void)path; (void)flags;
    TP.reloads++;
    return TP.reload_ret;
}
static const char *tp_report(void *p, char *buf, size_t len)
{
    (void)p;
    snprintf(buf, len, "envelope=t reloads=%d handshake_gen=0 qmu_errors=0 gpu_restarts=0 device_available=%d "
             "state_handover=0 handover_flush=0%s path=/x/a.so irq_msi_disabled_raises=0 banner='t' "
             "last_reload_error='%s'", TP.reloads, TP.avail, TP.kept, TP.tail);
    return buf;
}
static qdp_device_ops tp_ops_reload = { .abi_version = 5, .name = "display-verb-reload", .version = "test",
                                        .display_attach = tp_attach, .display_detach = tp_detach,
                                        .reload = tp_reload, .backend_report = tp_report };

/* as load_plugin binds them (qdev-host.c 601-606) */
static void use(qdp_device_ops *o)
{
    ops = o; priv = &TP; abi = o->abi_version;
    v2.quiesce = NULL; v2.resume = NULL;
    v2.reload = abi >= 4 ? o->reload : NULL;
    v2.backend_report = abi >= 4 ? o->backend_report : NULL;
}
static void clear(void) { memset(&TP, 0, sizeof(TP)); TP.avail = 1; }

/* ------------------------------------------------------------------ one control line through ctl_command */
static int sv[2];
static char reply[8192];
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
/* DV-09h: the reply a reload job (reload_job_done) sent to its client JC (fd sv[0]) */
static const char *job_reply(void)
{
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
          !strcmp(TP.a.name, "DELL U2720Q") && starts(r, "ok the plugin took the panel's list of 3 mode(s)"),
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

    /* DV-09 (D-L165-PANEL-REOFFER) */
    use(&tp_ops_reload);
    plugin_set_up = true;
#define DV09_PANEL() do { host_panel = (panel_list_t){ .n = 3, .modes = { { 3840, 2160, 30.0 }, { 2560, 1440, 59.951 }, \
                              { 1920, 1080, 60.0 } }, .mm_w = 600, .mm_h = 340, .edid = true, .serial = 16909060, \
                              .name = "DELL U2720Q" }; host_panel_known = true; } while (0)
    /* settle: an accepted offer (nothing owed after it), then a fresh double */
#define DV09_SETTLE() do { DV09_PANEL(); clear(); panel_modes_ready("setup"); clear(); } while (0)
    /* owe: the probe-end offer refused because the device is stopped (uniq-vgpu pvg_panel_attach -ENODEV) */
#define DV09_OWE() do { TP.ret = -ENODEV; panel_modes_ready("probe"); TP.ret = 0; } while (0)
    const char *ok_plain = "ok reloaded /x/b.so";
    char rr[1024];

    /* a */
    DV09_SETTLE(); DV09_OWE(); TP.avail = 0;
    r = cmd("reload /x/b.so");
    CHECK(TP.reloads == 1 && TP.attaches == 2 && TP.port == 0 && TP.a.nmodes == 3 && mode_is(0, 3840, 2160, 30.0) &&
          TP.a.width_mm == 600 && TP.a.height_mm == 340 && TP.a.has_serial && !strcmp(TP.a.name, "DELL U2720Q"),
          "DV-09a the recovering reload re-offers the refused list: reloads %d, display_attach calls %d (port %u, %u "
          "modes)", TP.reloads, TP.attaches, TP.port, TP.a.nmodes);
    CHECK(starts(r, "ok reloaded /x/b.so (recovery)") && strstr(r, "(panel re-offered: ok the plugin took the panel's list of 3 mode(s)"),
          "DV-09a reply '%s'", r);

    /* b */
    DV09_SETTLE();
    r = cmd("reload /x/b.so");
    CHECK(TP.reloads == 1 && TP.attaches == 0 && !strcmp(r, ok_plain), "DV-09b an accepted list: no re-offer (%d), "
          "reply '%s'", TP.attaches, r);

    /* c */
    static const int verdicts[] = { -ENOTSUP, -EINVAL, -EIO };
    for (size_t i = 0; i < sizeof(verdicts) / sizeof(verdicts[0]); i++) {
        DV09_SETTLE();
        TP.ret = verdicts[i]; panel_modes_ready("probe"); TP.ret = 0;
        r = cmd("reload /x/b.so");
        CHECK(TP.attaches == 1 && !strcmp(r, ok_plain), "DV-09c the offer refused %d: no re-offer (%d), reply '%s'",
              verdicts[i], TP.attaches, r);
    }

    /* d */
    DV09_SETTLE(); DV09_OWE();
    TP.reload_ret = -EIO;
    r = cmd("reload /x/b.so");
    snprintf(rr, sizeof(rr), "%s", r);
    int after_fail = TP.attaches;
    TP.reload_ret = 0;
    r = cmd("reload /x/b.so");
    CHECK(after_fail == 1 && starts(rr, "err reload: ") && TP.attaches == 2 && strstr(r, "(panel re-offered: ok "),
          "DV-09d a failed reload: no re-offer (%d, '%s'); the next successful one: %d, '%s'", after_fail, rr,
          TP.attaches, r);

    /* e */
    DV09_SETTLE(); DV09_OWE();
    TP.ret = -ENODEV;
    r = cmd("reload /x/b.so");
    snprintf(rr, sizeof(rr), "%s", r);
    int first = TP.attaches;
    TP.ret = 0;
    r = cmd("reload /x/b.so");
    int second = TP.attaches;
    char rr2[1024];
    snprintf(rr2, sizeof(rr2), "%s", r);
    r = cmd("reload /x/b.so");
    CHECK(first == 2 && strstr(rr, "(panel re-offered: err stopped)") && second == 3 &&
          strstr(rr2, "(panel re-offered: ok ") && TP.attaches == 3 && !strcmp(r, ok_plain),
          "DV-09e refused again: %d '%s'; accepted: %d '%s'; settled: %d '%s'", first, rr, second, rr2, TP.attaches, r);

    /* f */
    DV09_SETTLE(); DV09_OWE();
    r = cmd("display-reconnect");
    int reconnected = TP.attaches;
    r = cmd("reload /x/b.so");
    CHECK(reconnected == 2 && TP.attaches == 2 && !strcmp(r, ok_plain), "DV-09f an accepted display-reconnect "
          "settles it: %d, then no re-offer (%d), reply '%s'", reconnected, TP.attaches, r);

    /* g */
    DV09_SETTLE(); DV09_OWE();
    static reload_job_t in_progress = { .fd = -1 };
    reload_job = &in_progress;                     /* a reload in progress (no client) */
    r = cmd("reload /x/b.so");
    reload_job = NULL;
    bool busy = starts(r, "err reload busy");
    r = cmd("reload");
    bool usage_r = starts(r, "err usage: reload");
    use(&tp_ops);                                  /* v5 without the reload operation */
    r = cmd("reload /x/b.so");
    bool unsupported = starts(r, "err reload unsupported by plugin");
    use(&tp_ops_reload);
    int during = TP.attaches;
    r = cmd("reload /x/b.so");
    CHECK(busy && usage_r && unsupported && during == 1 && TP.reloads == 1 && TP.attaches == 2 &&
          strstr(r, "(panel re-offered: ok "), "DV-09g busy/usage/unsupported (%d/%d/%d): no re-offer (%d); still owed: "
          "the next success re-offers (%d, '%s')", busy, usage_r, unsupported, during, TP.attaches, r);

    /* h: the job path, as reload_job_start leaves it when the vCPUs need no stop (no QMP error, nothing stopped) */
    DV09_SETTLE(); DV09_OWE();
    ctl_t jc = { .fd = sv[0], .in = g_string_new(""), .busy = true };   /* the client the job answers, as ctl_command
                                                                        * leaves it (busy until reload_job_done) */
    reload_job_t *j = g_new0(reload_job_t, 1);
    j->c = &jc; j->path = g_strdup("/x/b.so"); j->fd = -1; j->t0 = now_s(); j->t_stopped = j->t0;
    reload_job = j;
    (void)reload_job_stopped(j);                   /* reload_run, then reload_job_done: the reply */
    r = job_reply();
    CHECK(TP.reloads == 1 && TP.attaches == 2 && TP.port == 0 && reload_job == NULL && !jc.busy, "DV-09h the job path "
          "re-offers once (reloads %d, display_attach calls %d), the job done (%s)", TP.reloads, TP.attaches,
          reload_job ? "still set" : "cleared");
    CHECK(starts(r, "ok reloaded /x/b.so (vCPUs already stopped ") &&
          strstr(r, " ms) (panel re-offered: ok the plugin took the panel's list of 3 mode(s)"), "DV-09h reply '%s'", r);
    DV09_SETTLE();
    jc.busy = true;
    j = g_new0(reload_job_t, 1);
    j->c = &jc; j->path = g_strdup("/x/b.so"); j->fd = -1; j->t0 = now_s(); j->t_stopped = j->t0;
    reload_job = j;
    (void)reload_job_stopped(j);
    r = job_reply();
    size_t rl = strlen(r);
    CHECK(TP.reloads == 1 && TP.attaches == 0 && starts(r, "ok reloaded /x/b.so (vCPUs already stopped ") && rl > 4 &&
          !strcmp(r + rl - 4, " ms)") && !strstr(r, "panel"), "DV-09h nothing owed: the job path offers nothing (%d), "
          "reply '%s'", TP.attaches, r);
    g_string_free(jc.in, TRUE);

    /* i */
    DV09_SETTLE(); DV09_OWE();
    host_panel_known = false;
    r = cmd("reload /x/b.so");
    snprintf(rr, sizeof(rr), "%s", r);
    DV09_PANEL();
    r = cmd("reload /x/b.so");
    CHECK(TP.attaches == 1 && starts(rr, "ok reloaded /x/b.so (panel re-offered: err no panel") && !strcmp(r, ok_plain),
          "DV-09i the list gone: '%s', nothing attached (%d); settled: '%s'", rr, TP.attaches, r);
#undef DV09_PANEL
#undef DV09_SETTLE
#undef DV09_OWE

    /* DV-10 (D-L165-SLOT-REPLAY-REFUSED-HOST-STATE): a kept attach is answered as kept, and "display K status" reads
     * its outcome from the plugin's report token slot<K>_kept (uniq-vgpu pvg_backend_report) */
    use(&tp_ops_reload); clear();
    snprintf(TP.kept, sizeof(TP.kept), " slot1_kept=pending");
    r = cmd("display 1 attach 2560x1440@60.000000,1920x1080@60.000000 mm=600x340");
    CHECK(TP.attaches == 1 && !strcmp(r, "ok kept 1 2 mode(s)"), "DV-10 an attach the plugin kept (0, slot1_kept=pending): "
          "'%s' (want 'ok kept 1 2 mode(s)')", r);
    clear();
    snprintf(TP.kept, sizeof(TP.kept), " slot2_kept=pending");
    r = cmd("display 1 attach 1024x768@60.000000");
    CHECK(TP.attaches == 1 && !strcmp(r, "ok attached 1 1 mode(s)"), "DV-10 another slot's token: '%s'", r);
    clear();
    r = cmd("display 1 attach 1024x768@60.000000");
    CHECK(!strcmp(r, "ok attached 1 1 mode(s)"), "DV-10 no token: '%s'", r);
    use(&tp_ops); clear();
    r = cmd("display 1 attach 1024x768@60.000000");
    CHECK(!strcmp(r, "ok attached 1 1 mode(s)"), "DV-10 a plugin without a report: '%s'", r);
    /* status */
    static const struct { const char *tok, *want; } st[] = {
        { " slot1_kept=pending", "ok status 1 pending" }, { " slot1_kept=attached", "ok status 1 attached" },
        { " slot1_kept=refused", "ok status 1 refused" }, { "", "ok status 1 none" },
        { " slot2_kept=refused", "ok status 1 none" },
    };
    use(&tp_ops_reload);
    for (size_t i = 0; i <= sizeof(st) / sizeof(st[0]); i++) {
        const bool control = i == sizeof(st) / sizeof(st[0]);   /* the capture's positive control: an attach logs */
        clear();
        snprintf(TP.kept, sizeof(TP.kept), "%s", control ? "" : st[i].tok);
        /* the host's log records: with no logger started (this harness) each LOG record is counted as dropped at
         * admission (host_log_vrecord), so that count is the number of records the command logged */
        const uint64_t rec0 = __atomic_load_n(&host_log_status.admission_dropped[2], __ATOMIC_RELAXED);
        r = cmd(control ? "display 1 attach 1024x768@60.000000" : "display 1 status");
        const long logged = (long)(__atomic_load_n(&host_log_status.admission_dropped[2], __ATOMIC_RELAXED) - rec0);
        if (control) {
            CHECK(logged > 0, "DV-10 the record count sees the attach's log line (%ld record(s))", logged);
            break;
        }
        CHECK(!strcmp(r, st[i].want) && TP.attaches == 0 && TP.detaches == 0 && TP.reloads == 0 && logged == 0,
              "DV-10 status with '%s': '%s' (want '%s'), no operation called (%d %d), nothing logged (%ld record(s))",
              st[i].tok, r, st[i].want, TP.attaches, TP.detaches, logged);
    }
    clear();
    snprintf(TP.kept, sizeof(TP.kept), " slot1_kept=pending slot1_kept=refused");
    r = cmd("display 1 status");
    CHECK(starts(r, "err ") && TP.attaches == 0, "DV-10 two slot1_kept tokens: '%s'", r);
    clear();
    snprintf(TP.kept, sizeof(TP.kept), " slot1_kept=maybe");
    r = cmd("display 1 status");
    CHECK(starts(r, "err ") && TP.attaches == 0, "DV-10 an unknown value: '%s'", r);
    use(&tp_ops); clear();
    r = cmd("display 1 status");
    CHECK(!strcmp(r, "err unsupported"), "DV-10 a plugin without a report: '%s'", r);
    use(&tp_ops_v4); clear();
    r = cmd("display 1 status");
    CHECK(!strcmp(r, "err unsupported"), "DV-10 ABI 4: '%s'", r);
    use(&tp_ops_reload); clear();
    r = cmd("display 1 status now");
    CHECK(starts(r, "err usage: ") && TP.attaches == 0, "DV-10 extra words: '%s'", r);

    /* DV-11 (L177 SLOT-FRAME-STATS): the stats reply repeats the plugin's slot frame tokens */
    if (!listeners) listeners = g_ptr_array_new();   /* as main creates it */
    use(&tp_ops_reload); clear();
    snprintf(TP.kept, sizeof(TP.kept), " slot1_kept=attached slot1_signals=181 slot1_merged=12 slot1_dropped=3"
             " slot1_jobs=167 slot1_job_ms_sum=27845.125 slot1_job_ms_max=402.007 slot2_signals=0 slot1_ingress=190"
             " slot1_jobs_timed=166 slot1_foo=9"
             " slot_signals=4 slotx_jobs=5");
    snprintf(TP.tail, sizeof(TP.tail), "x slot3_signals=77 y");
    r = cmd("stats");
    {
        static const char *const want = " slot1_signals=181 slot1_merged=12 slot1_dropped=3 slot1_jobs=167"
                                        " slot1_job_ms_sum=27845.125 slot1_job_ms_max=402.007 slot2_signals=0"
                                        " slot1_ingress=190 slot1_jobs_timed=166";
        const char *at = strstr(r, want);
        CHECK(starts(r, "ok seq=") && at && (at[strlen(want)] == 0 || at[strlen(want)] == ' ') &&
              !strstr(r, "slot1_kept") && !strstr(r, "slot1_foo") && !strstr(r, "slot_signals") &&
              !strstr(r, "slotx_jobs") && !strstr(r, "slot3_signals") && strstr(r, "irq_msi_disabled_raises=0"),
              "DV-11 stats repeats the slot frame tokens, not slot1_kept, slot1_foo, slot_signals, slotx_jobs or the "
              "quoted text's slot3_signals: '%s'", r);
    }
    use(&tp_ops); clear();
    r = cmd("stats");
    CHECK(starts(r, "ok seq=") && !strstr(r, "slot1_signals"), "DV-11 a plugin without a report: no slot frame token: "
          "'%s'", r);

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
