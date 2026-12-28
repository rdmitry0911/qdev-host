/* UVG-CURSOR-SPACE-01 (apple-virgl L61, D-CURSOR-1X-EDGE): the space of the cursor position uniq-vgpu hands the host.
 *
 * The production uniq-vgpu.c is compiled in (as pvg_scanout_owed_delivery_test.c does).  The one boundary double,
 * explicit in scope: QMetal's qmu_get_display_cursor_position (it returns the display page's +0xe00 word the test
 * sets).  The scanout is the production producer (pvg_scanout_init / pvg_publish_display_mode), the glyph the
 * production pvg_cursor_glyph_bh, the read the production get_cursor op.  No GPU, guest, Session, DRM device or host
 * process is used; this is not E2E evidence.
 *
 * Oracle (independent of this implementation):
 * - qdp.h qdp_cursor: x, y are the image's top-left corner in SCANOUT pixels; x + hot_x, y + hot_y is the pointer.
 * - The PG cursor position is the display page's +0xe00 word unchanged (-[_PGDisplayNub cursorPosition],
 *   ParavirtualizedGraphics arm64e 25G83 @0x22c75f474: return *(sharedState + 0xe00)).  The stock arm64 guest writes
 *   it as (u16)(layer position + surface hotspot) (AppleParavirtDisplay::program_hardware_cursor_gated
 *   @0xfffffe00084e3a10 -> program_hardware_cursor_position_gated @0xfffffe00084e4374, AppleParavirtGPUIOGPUFamily
 *   arm64e 25G83), in the pixels of the display MODE (the timing), not of the scanout surface.  Runtime, VM 102,
 *   package qdev 78e4f12, single VZ timing 2880x1800 (apple-virgl evidence/runs/l46-u9b-20261206/stand/cursor-003358
 *   and the qdev-host journal of 2026-12-05 22:34Z): HiDPI scanout 2880x1800 reaches pos (2878,1798); 1x scanout
 *   1440x900 reaches pos x 2751 > 1440; 1x scanout 1344x1008 has its left edge at pos x 240 = (2880 - 2400) / 2.
 * - The guest places a scaled scanout into its mode aspect-fit and centred (1344x1008 -> 2400x1800 at +240+0, the
 *   same as qdev-host's own presentation in the KMS journal) and rounds to the nearest mode pixel: the measured
 *   1344x1008 doorbells (2538,1698) and (1429,890) are 240 + round(1216 * 2400/1344) + 127 = 2538,
 *   round(880 * 1800/1008) + 127 = 1698, 240 + round(659 * 2400/1344) + 12 = 1429, round(492 * 1800/1008) + 11 = 890
 *   (truncation gives 1428 and 889).  So a mode pixel t shows scanout pixel p with t = x0 + round(p * fit / scan).
 * - Where the plugin itself installed the guest's only mode it knows the mode: display-ppi (VZ's single timing,
 *   D-ARM64-DISPLAY-SINGLE-TIMING, xres x yres) and an accepted ui_info list (one mode, the request's size; the later
 *   list wins).  Otherwise the guest chooses among QMetal's configured list and the reference QEMU semantics stand:
 *   apple-gfx.m passes cursorPosition to dpy_mouse_set in console (= scanout) coordinates, unchanged.
 * - Not the host's to repair: the stock guest adds the surface hotspot unscaled to a scaled layer position, so in a
 *   scaled mode the word is short of the pointer by (scale - 1) x hotspot (D-CURSOR-1X-EDGE residual).  The host maps
 *   the word it is given and invents no correction (CS-06).
 *
 * SLOT-CURSOR-SPACE-01 (apple-virgl L177 D-SLOT-CURSOR-SPACE, analysis/20261223-L177-HDMI-SCALED-CURSOR-FIX-CANDIDATE.md):
 * the same contract for a display slot k >= 1 (qdp v6 get_cursor_port).  Oracle additions:
 * - a slot's word is its own display page's +0xe00 (the port's 0x1220 doorbell), written by the same stock guest code,
 *   so it is in the pixels of the timing the guest selected for that display, and the slot scanout is the presented
 *   surface (QMetal mode_change reports the surface size, qmu_vulkan.cpp present path), not the timing;
 * - the guest never tells the host which timing it selected (arm64 25G83 set_digital_out_mode @0xfffffe00084df354 sets
 *   only local properties; no display command carries a mode), so the plugin knows the timing exactly when the slot's
 *   installed list is one mode (the VZ single-timing shape, VZMacGraphicsDisplayConfiguration); otherwise the word
 *   passes through, as for port 0 without a plugin-installed single mode;
 * - VM 104 (2026-12-23, osx): the TV's 3840x2160 timing with a 5120x2880 surface ("looks like 2560x1440"), presented by
 *   qdev-disp scaled 5120x2880 -> 3840x2160; the native surface 3840x2160 is the timing (L152: words up to 3838,2158).
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#define _GNU_SOURCE
#include "uniq-vgpu.c"
#include <stdarg.h>

static unsigned checks, failures;
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;

    checks++;
    failures += !ok;
    printf("%s ", ok ? "PASS" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

/* the boundary double: the display page's +0xe00 word */
static uint32_t page_pos;
static qmu_status test_cursor_position(qmu_session *session, uint32_t display_id, uint32_t *packed)
{
    (void)session; (void)display_id;
    *packed = page_pos;
    return QMU_OK;
}
static struct pvg_qmu_vt vt;

#define MODE_PF 0x42475241u   /* 'BGRA', the guest's IOSurface format in the 2026-12-05 journal */

static PvgState *create_state(void)
{
    PvgState *s = calloc(1, sizeof(*s));

    if (!s || pvg_scanout_init(s, (size_t)2880 * 1800 * 4)) {
        perror("pvg_scanout_init");
        exit(2);
    }
    pthread_mutex_init(&s->cursor.lock, NULL);
    s->qmu_dev = (qmu_session *)(uintptr_t)1;   /* only the cursor-position double is called */
    vt.get_display_cursor_position = test_cursor_position;
    pvg_qvt = &vt;
    return s;
}

static void destroy_state(PvgState *s)
{
    munmap(s->scan.map, s->scan.slot_size * s->scan.nslots);
    close(s->scan.fd);
    g_free(s->cursor.data);
    g_free(s->cursor.host_copy);
    g_free(s->scan.owed);
    pvg_qvt = NULL;
    free(s);
}

/* qdev-host presents the last scanout it fetched, which may lag a published frame. */
static void fetch_scanout(PvgState *s)
{
    qdp_scanout scan;
    if (!ops.get_scanout(s, &scan) || !scan.enabled) {
        fprintf(stderr, "test fixture: no published scanout to fetch\n");
        exit(2);
    }
}

/* the guest's glyph through the production device-loop job (which also reads the position once) */
static void define_glyph(PvgState *s, uint32_t w, uint32_t h, uint32_t hx, uint32_t hy)
{
    PvgCursorGlyphJob *job = g_new0(PvgCursorGlyphJob, 1);

    job->state = s;
    job->pixels = g_malloc0((size_t)w * h * 4);
    job->mapped_length = (uint64_t)w * h * 4;
    job->stride = (uint64_t)w * 4;
    job->width = w;
    job->height = h;
    job->hot_x = hx;
    job->hot_y = hy;
    pvg_cursor_glyph_bh(job);
}

/* the port the reads go to: 0 = get_cursor (port 0), k >= 1 = get_cursor_port(k) (SLOT-CURSOR-SPACE-01) */
static uint32_t read_port;

/* the pointer get_cursor / get_cursor_port reports for page word (tx, ty): x + hot_x, y + hot_y */
static bool pointer_at(PvgState *s, uint32_t tx, uint32_t ty, int32_t *px, int32_t *py, qdp_cursor *out)
{
    qdp_cursor c;

    page_pos = (ty << 16) | (tx & 0xffffu);
    if (read_port) {
        pvg_slot_update_cursor(s, read_port);
        if (!ops.get_cursor_port(s, read_port, &c) || !c.pixels) {
            return false;
        }
    } else {
        pvg_update_cursor(s, 0);
        if (!ops.get_cursor(s, &c) || !c.pixels) {
            return false;
        }
    }
    *px = c.x + (int32_t)c.hot_x;
    *py = c.y + (int32_t)c.hot_y;
    if (out) {
        *out = c;
    }
    return true;
}

static uint32_t round_div(uint64_t num, uint64_t den) { return (uint32_t)((2 * num + den) / (2 * den)); }

/* every scanout pixel p of a scanout sw x sh shown at (x0, y0) fit_w x fit_h in the mode: the guest's mode pixel
 * x0 + round(p * fit_w / sw) must come back as p (columns, then rows) */
static void every_pixel(PvgState *s, const char *id, uint32_t sw, uint32_t sh, uint32_t x0, uint32_t y0,
                        uint32_t fit_w, uint32_t fit_h)
{
    unsigned bad_x = 0, bad_y = 0;
    int32_t first_px = 0, first_py = 0, px, py;
    uint32_t first_p = 0, first_q = 0;

    for (uint32_t p = 0; p < sw; p++) {
        uint32_t t = x0 + round_div((uint64_t)p * fit_w, sw);
        if (!pointer_at(s, t, y0, &px, &py, NULL) || px != (int32_t)p || py != 0) {
            if (!bad_x++) { first_p = p; first_px = px; first_py = py; }
        }
    }
    check(!bad_x, "%s columns: all %u scanout columns from their mode pixels (first miss: column %u -> %d,%d)", id, sw,
          first_p, first_px, first_py);
    for (uint32_t q = 0; q < sh; q++) {
        uint32_t t = y0 + round_div((uint64_t)q * fit_h, sh);
        if (!pointer_at(s, x0, t, &px, &py, NULL) || px != 0 || py != (int32_t)q) {
            if (!bad_y++) { first_q = q; first_px = px; first_py = py; }
        }
    }
    check(!bad_y, "%s rows: all %u scanout rows from their mode pixels (first miss: row %u -> %d,%d)", id, sh, first_q,
          first_px, first_py);
}

/* a scanout LARGER than its fit (a downscaled surface, e.g. 5120x2880 shown in a 3840x2160 timing) has fewer mode
 * pixels than scanout pixels, so not every scanout pixel has a word of its own; the oracle goes the other way: every
 * mode pixel t inside the fit must come back as a scanout pixel p that the guest's own placement shows at t,
 * x0 + round(p * fit / scan) == t (the guest's forward rule above), and inside the scanout (columns, then rows) */
static void every_mode_pixel(PvgState *s, const char *id, uint32_t sw, uint32_t sh, uint32_t x0, uint32_t y0,
                             uint32_t fit_w, uint32_t fit_h)
{
    unsigned bad_x = 0, bad_y = 0;
    int32_t px, py, first_px = 0, first_py = 0;
    uint32_t first_t = 0;

    for (uint32_t t = x0; t < x0 + fit_w; t++) {
        bool ok = pointer_at(s, t, y0, &px, &py, NULL) && px >= 0 && px < (int32_t)sw && py == 0 &&
                  x0 + round_div((uint64_t)px * fit_w, sw) == t;
        if (!ok && !bad_x++) { first_t = t; first_px = px; first_py = py; }
    }
    check(!bad_x, "%s columns: all %u mode columns map to a scanout column the guest shows there (first miss: mode "
          "column %u -> %d,%d)", id, fit_w, first_t, first_px, first_py);
    for (uint32_t t = y0; t < y0 + fit_h; t++) {
        bool ok = pointer_at(s, x0, t, &px, &py, NULL) && px == 0 && py >= 0 && py < (int32_t)sh &&
                  y0 + round_div((uint64_t)py * fit_h, sh) == t;
        if (!ok && !bad_y++) { first_t = t; first_px = px; first_py = py; }
    }
    check(!bad_y, "%s rows: all %u mode rows map to a scanout row the guest shows there (first miss: mode row %u -> "
          "%d,%d)", id, fit_h, first_t, first_px, first_py);
}

/* ---- SLOT-CURSOR-SPACE-01 fixture: slot 1 of a two-port device, its scanout as the production get_scanout_port hands
 * it to the host (front buffer 0, already held: no reap), its installed list s->slots[1] (what pvg_display_attach
 * installed), its glyph through the production device-loop job */
static void slot_init(PvgState *s)
{
    s->display_ports = 2;
    s->slot_frames = true;
    s->slot_cursors = true;
    pthread_mutex_init(&s->slot_cursor[1].lock, NULL);
    pthread_mutex_init(&s->slot_out[1].scan.lock, NULL);
    s->slot_out[1].scan.fd = -1;
}

static void slot_timing(PvgState *s, uint32_t nmodes, uint32_t w, uint32_t h)
{
    memset(&s->slots[1], 0, sizeof(s->slots[1]));
    s->slots[1].attached = true;
    s->slots[1].nmodes = nmodes;
    for (uint32_t i = 0; i < nmodes; i++) {
        s->slots[1].modes[i] = (qmu_display_mode){ i ? w / 2 : w, i ? h / 2 : h, 60.0, 0 };
    }
}

/* the slot's front becomes sw x sh (published, not yet fetched by the host) */
static void slot_publish(PvgState *s, uint32_t sw, uint32_t sh)
{
    PvgSlotScanout *sc = &s->slot_out[1].scan;

    pthread_mutex_lock(&sc->lock);
    sc->shown = true;
    sc->sleeping = false;
    sc->front = sc->held = 0;
    sc->gen = sc->held_gen = 1;
    sc->width = sw;
    sc->height = sh;
    sc->stride = sw * 4;
    sc->buf_size = (size_t)sw * 4 * sh;
    pthread_mutex_unlock(&sc->lock);
}

static void slot_fetch(PvgState *s)
{
    qdp_scanout q;

    if (!ops.get_scanout_port(s, 1, &q) || !q.enabled) {
        fprintf(stderr, "test fixture: no slot scanout to fetch\n");
        exit(2);
    }
}

static void slot_glyph(PvgState *s, uint32_t w, uint32_t h, uint32_t hx, uint32_t hy)
{
    PvgCursorGlyphJob *job = g_new0(PvgCursorGlyphJob, 1);

    job->state = s;
    job->pixels = g_malloc0((size_t)w * h * 4);
    job->mapped_length = (uint64_t)w * h * 4;
    job->stride = (uint64_t)w * 4;
    job->width = w;
    job->height = h;
    job->hot_x = hx;
    job->hot_y = hy;
    job->port = 1;
    pvg_slot_cursor_glyph_bh(job);
}

static void slot_cases(void)
{
    PvgState *s = create_state();
    int32_t px = 0, py = 0;
    qdp_cursor c = { 0 };
    qdp_scanout q;
    bool ok;

    /* VM 104's launch: display-ppi=212 (port 0's VZ single timing); slot 1 = the TV, one installed timing 3840x2160 */
    s->display_width = 2880; s->display_height = 1800; s->display_ppi = 212;
    slot_init(s);
    slot_timing(s, 1, 3840, 2160);
    slot_publish(s, 5120, 2880);
    slot_fetch(s);
    slot_glyph(s, 48, 48, 10, 10);
    read_port = 1;
    ok = ops.get_scanout_port(s, 1, &q) && q.enabled && q.width == 5120 && q.height == 2880;
    check(ok, "CS-10 fixture: slot 1 hands the host its 5120x2880 scanout (\"looks like 2560x1440\")");
    every_mode_pixel(s, "CS-11 slot 1 single timing 3840x2160, scanout 5120x2880", 5120, 2880, 0, 0, 3840, 2160);
    ok = pointer_at(s, 3838, 2158, &px, &py, &c);
    check(ok && px == 5117 && py == 2877,
          "CS-11b slot 1 timing pixel (3838,2158) is scanout pixel (5117,2877), not 3838,2158 (got %d,%d)", px, py);
    check(ok && c.width == 48 && c.height == 48 && c.hot_x == 10 && c.hot_y == 10 && c.x == px - 10 && c.y == py - 10,
          "CS-11c the slot glyph, its hotspot and top-left = pointer - hotspot stay in scanout pixels (%ux%u hot %u,%u "
          "at %d,%d)", c.width, c.height, c.hot_x, c.hot_y, c.x, c.y);

    /* CS-17: VM 104's live corner word in this mode (S0, osx 2026-12-23, qdev-host-device@104-gpu0r journal 08:58:22Z:
     * display_doorbell pos (3870,2190), the maximum of 1900 words while slot 1 was 5120x2880): the stock guest's
     * word overshoots the 3840x2160 timing by (1 - 0.75) x hotspot (the D-CURSOR-1X-EDGE residual, sign reversed for a
     * downscale); the host maps what it is given, unclamped, and adds no correction */
    ok = pointer_at(s, 3870, 2190, &px, &py, NULL);
    check(ok && px == 5160 && py == 2920,
          "CS-17 VM 104's corner word (3870,2190) maps to (5160,2920), unclamped, no invented residual correction "
          "(got %d,%d)", px, py);

    /* a scanout change with no cursor event: published but not fetched -> the last fetched geometry; fetched -> new */
    ok = pointer_at(s, 3838, 2158, &px, &py, NULL);
    slot_publish(s, 3840, 2160);
    ok = ok && ops.get_cursor_port(s, 1, &c) && c.pixels;
    check(ok && c.x + (int32_t)c.hot_x == 5117 && c.y + (int32_t)c.hot_y == 2877,
          "CS-16 pending slot scanout: the cursor uses the last fetched geometry (got %d,%d)",
          c.x + (int32_t)c.hot_x, c.y + (int32_t)c.hot_y);
    slot_fetch(s);
    ok = ops.get_cursor_port(s, 1, &c) && c.pixels;
    check(ok && c.x + (int32_t)c.hot_x == 3838 && c.y + (int32_t)c.hot_y == 2158,
          "CS-12 slot scanout 3840x2160 = the timing: identity, (3838,2158) read against the newly fetched scanout "
          "(L152's measured native words) (got %d,%d)", c.x + (int32_t)c.hot_x, c.y + (int32_t)c.hot_y);

    /* 16:10 surface in the 16:9 timing: 3456x2160 at +192+0 */
    slot_publish(s, 2880, 1800);
    slot_fetch(s);
    every_pixel(s, "CS-13 slot 1 single timing 3840x2160, pillarboxed scanout 2880x1800", 2880, 1800, 192, 0, 3456,
                2160);
    ok = pointer_at(s, 100, 1080, &px, &py, NULL);
    check(ok && px == -77 && py == 900,
          "CS-14 a slot timing pixel in the left bar maps outside the scanout, unclamped (100,1080 -> %d,%d; want "
          "-77,900)", px, py);

    /* more than one installed mode: the guest's timing is not the plugin's: unchanged */
    slot_timing(s, 2, 3840, 2160);
    slot_publish(s, 5120, 2880);
    slot_fetch(s);
    ok = pointer_at(s, 3838, 2158, &px, &py, NULL);
    check(ok && px == 3838 && py == 2158,
          "CS-15 slot 1 with two installed modes: the word is passed through (3838,2158 -> %d,%d)", px, py);

    /* CS-18 (QMAC 20261223T094840Z finding 1): display-ppi off (the reference-QEMU shape): a one-mode attach is a
     * supported input there too (display-verb.c "display <k> attach WxH@Hz"), but the timing is not the plugin's
     * single VZ timing: the word passes through, even with one installed mode and a scanout of another size */
    s->display_ppi = 0;
    slot_timing(s, 1, 3840, 2160);
    slot_publish(s, 5120, 2880);
    slot_fetch(s);
    ok = pointer_at(s, 3838, 2158, &px, &py, NULL);
    check(ok && px == 3838 && py == 2158,
          "CS-18 display-ppi off, one installed timing 3840x2160, scanout 5120x2880: the word is passed through "
          "(3838,2158 -> %d,%d)", px, py);

    read_port = 0;
    g_free(s->slot_cursor[1].data);
    g_free(s->slot_cursor[1].host_copy);
    destroy_state(s);
}

int main(void)
{
    PvgState *s;
    int32_t px = 0, py = 0, qx = 0, qy = 0;
    qdp_cursor c = { 0 };
    bool ok;

    /* display-ppi=212 xres=2880,yres=1800: VM 102's launch (VZ's single timing) */
    s = create_state();
    s->display_width = 2880; s->display_height = 1800; s->display_ppi = 212;
    pvg_publish_display_mode(s, 1440, 900, MODE_PF, 0);
    fetch_scanout(s);
    define_glyph(s, 6, 6, 5, 5);
    check(s->scan.width == 1440 && s->scan.height == 900, "CS-00 fixture: the producer publishes the 1440x900 scanout");
    every_pixel(s, "CS-01 single timing 2880x1800, 1x scanout 1440x900", 1440, 900, 0, 0, 2880, 1800);
    ok = pointer_at(s, 2878, 1798, &px, &py, &c);
    check(ok && px == 1439 && py == 899, "CS-01b mode pixel (2878,1798) is scanout pixel (1439,899) (got %d,%d)", px,
          py);
    check(c.hot_x == 5 && c.hot_y == 5 && c.width == 6 && c.height == 6 && c.x == px - 5 && c.y == py - 5,
          "CS-01c the glyph, its hotspot and the top-left = pointer - hotspot stay in scanout pixels "
          "(%ux%u hot %u,%u at %d,%d)", c.width, c.height, c.hot_x, c.hot_y, c.x, c.y);

    pvg_publish_display_mode(s, 1344, 1008, MODE_PF, 0);   /* no cursor event after the mode change */
    check(s->scan.width == 1344 && s->scan.height == 1008, "CS-02 fixture: the producer publishes the 1344x1008 scanout");
    {
        qdp_cursor d;
        bool ok = ops.get_cursor(s, &d) && d.pixels;
        check(ok && d.x + (int32_t)d.hot_x == 1439 && d.y + (int32_t)d.hot_y == 899,
              "CS-02 pending scanout: cursor uses the last fetched geometry (got %d,%d)",
              d.x + (int32_t)d.hot_x, d.y + (int32_t)d.hot_y);
    }
    fetch_scanout(s);
    {
        /* the last word, (2878,1798), read against the newly fetched scanout: 2400x1800 at +240+0 */
        qdp_cursor d;
        bool ok = ops.get_cursor(s, &d) && d.pixels;
        check(ok && d.x + (int32_t)d.hot_x == 1477 && d.y + (int32_t)d.hot_y == 1007,
              "CS-02a a mode change without a cursor event: (2878,1798) is read against the new 1344x1008 scanout as "
              "(1477,1007) (got %d,%d)", d.x + (int32_t)d.hot_x, d.y + (int32_t)d.hot_y);
    }
    every_pixel(s, "CS-02 single timing 2880x1800, 1x scanout 1344x1008", 1344, 1008, 240, 0, 2400, 1800);
    ok = pointer_at(s, 100, 900, &px, &py, NULL);
    check(ok && px == -78 && py == 504,
          "CS-02b a mode pixel in the left bar maps outside the scanout, unclamped (100,900 -> %d,%d; want -78,504)",
          px, py);

    pvg_publish_display_mode(s, 2880, 1800, MODE_PF, 0);
    fetch_scanout(s);
    ok = pointer_at(s, 2878, 1798, &px, &py, NULL) && pointer_at(s, 1438, 898, &qx, &qy, NULL);
    check(ok && px == 2878 && py == 1798 && qx == 1438 && qy == 898,
          "CS-03 HiDPI scanout 2880x1800 = the mode: identity (L54 pos (2878,1798) -> %d,%d, (1438,898) -> %d,%d)",
          px, py, qx, qy);

    /* CS-06: the stand's 1x corner as the guest reports it: the stock guest's word stays short of the edge by
     * (2 - 1) x 127; the host maps what it is given (round(2751/2), round(1671/2)) and adds no guess */
    pvg_publish_display_mode(s, 1440, 900, MODE_PF, 0);
    fetch_scanout(s);
    ok = pointer_at(s, 2751, 1671, &px, &py, NULL);
    check(ok && px == 1376 && py == 836,
          "CS-06 L54's 1440x900 doorbell max (2751,1671) maps to (1376,836), no invented (s-1) x hotspot correction "
          "(got %d,%d)", px, py);
    destroy_state(s);

    /* no display-ppi, no ui_info: QMetal's configured list, the guest's timing is not the plugin's: unchanged */
    s = create_state();
    s->display_width = 1920; s->display_height = 1080;
    pvg_publish_display_mode(s, 1440, 900, MODE_PF, 0);
    fetch_scanout(s);
    define_glyph(s, 6, 6, 5, 5);
    ok = pointer_at(s, 2751, 1671, &px, &py, NULL) && pointer_at(s, 100, 200, &qx, &qy, NULL);
    check(ok && px == 2751 && py == 1671 && qx == 100 && qy == 200,
          "CS-04 without a plugin-installed single mode the word is passed through (apple-gfx.m dpy_mouse_set) "
          "(2751,1671 -> %d,%d; 100,200 -> %d,%d)", px, py, qx, qy);

    /* an accepted ui_info list (one mode, the request's size) replaces display-ppi's */
    s->display_width = 2880; s->display_height = 1800; s->display_ppi = 212;
    s->ui_info_accepted = true;
    s->ui_info_last.size = sizeof(s->ui_info_last);
    s->ui_info_last.width = 1920; s->ui_info_last.height = 1200; s->ui_info_last.refresh_mhz = 60000;
    pvg_publish_display_mode(s, 960, 600, MODE_PF, 0);
    fetch_scanout(s);
    every_pixel(s, "CS-05 ui_info single mode 1920x1200, scanout 960x600", 960, 600, 0, 0, 1920, 1200);
    destroy_state(s);

    slot_cases();

    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
