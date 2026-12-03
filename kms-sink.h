/* DRM/KMS sink: scan the device framebuffer out on a physical connector.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KMS_SINK_H
#define KMS_SINK_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

typedef struct kms kms_t;

/* spec: "/dev/dri/card0" (first connected connector) or "/dev/dri/card0:eDP-1" */
kms_t *kms_open(const char *spec, bool verbose);
void   kms_close(kms_t *k);
const uint8_t *kms_edid(kms_t *k, uint32_t *len);
const char *kms_connector_name(kms_t *k);
/* new scanout (enabled with pixels/size) or blank (enabled == false).
 * memfd/offset describe the same pixels as a file; with them (and a mode of the
 * exact size) the sink scans the memfd out directly (udmabuf, zero-copy). */
void kms_scanout(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                 int memfd, uint32_t offset);
bool kms_zero_copy(kms_t *k);
void kms_set_allow_zero_copy(kms_t *k, bool allow);
/* damage in scanout coordinates; pix is the current scanout base pointer */
void kms_update(kms_t *k, const uint8_t *pix, uint32_t stride, int x, int y, int w, int h);
void kms_stats(kms_t *k, FILE *out, bool reset);
/* write the buffer currently scanned out as PPM (what the monitor shows) */
bool kms_dump_front(kms_t *k, const char *path);
/* The guest's cursor on the CRTC's hardware cursor plane (the scanned-out
 * picture never carries it). argb: w*h ARGB8888 pixels when the image changed
 * (define), else NULL; x/y: the image's top-left in scanout coordinates. */
void kms_cursor(kms_t *k, const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y,
                bool define, bool visible, int32_t x, int32_t y);
/* After replaying a nonempty visible cursor with an enabled scanout: 0 if its plane or software flip is accepted or
 * queued, else -errno. This is a submission result, not a physical-display acknowledgement. */
int kms_cursor_replay_error(kms_t *k);
/* "connected"/"disconnected"/"unknown" from sysfs for the chosen connector */
const char *kms_connector_status(kms_t *k);

/* kms_open with a runtime attach's checks (kms-bind.c): require_connected refuses a disconnected connector;
 * free_crtc never takes a CRTC that lights another connector (its current CRTC if free, else the first free possible
 * one); strict_dpms refuses unreadable connector property metadata or a refused DPMS-on operation. On failure NULL,
 * err the reason, *code -errno; master acquired here is dropped and the fd closed.
 * kms_open(spec, verbose) is kms_open_ex with both off (the start-time --kms behaviour). */
typedef struct {
    bool verbose, require_connected, free_crtc, strict_dpms;
    /* check_rdev: the opened file must be the character device rdev (checked after open, which alone cannot prevent
     * automatic master acquisition).  card_name is the probed card name ("card1"), NULL = the path's basename.
     * When use_path_fd is true, reopen the caller-owned
     * O_PATH descriptor through procfs instead of resolving the original pathname again; the caller closes it. */
    bool check_rdev; uint64_t rdev; const char *card_name;
    bool use_path_fd; int path_fd;
} kms_open_opts;
kms_t *kms_open_ex(const char *spec, const kms_open_opts *o, char *err, size_t errlen, int *code);
typedef struct {
    bool mode_set, enabled, zero_copy, exact;
    uint32_t mode_w, mode_h, mode_hz;
    int ox, oy;
    int zc_errno; char zc_step[24];   /* the last zero-copy refusal: step ("addfb2", "prime-import", ...) and errno */
    uint32_t flips_in_flight;         /* a flip pending plus completions still owed for abandoned ones */
    uint32_t crtc_id;
    int setup_errno; char setup_step[16];   /* the last scan-out setup that failed ("create dumb", "setcrtc", ...), 0: none */
} kms_state;
void kms_get_state(kms_t *k, kms_state *st);
/* the connector as last read: modes (DRM order), physical size; kms_refresh_connector re-reads them and the EDID */
struct _drmModeModeInfo;
int  kms_modes(kms_t *k, const struct _drmModeModeInfo **modes);
void kms_mm(kms_t *k, uint16_t *w, uint16_t *h);
/* all or nothing: one GetConnector and one EDID read; false (nothing changed) when either cannot be read */
bool kms_refresh_connector(kms_t *k);
/* Commit the refresh only if its DRM connection agrees with expected; NULL accepts any connection. */
bool kms_refresh_connector_if_status(kms_t *k, const char *expected);
/* kms_close with its restoration outcome: 0 or the errno of the step that the kernel refused.  The fd is closed and
 * master dropped in every case; a nonzero field is a degraded restoration (the monitor may not show what it showed). */
typedef struct { int cursor_err, crtc_err, dpms_err; } kms_close_report;
void kms_close_ex(kms_t *k, kms_close_report *rep);
const char *kms_card_name(kms_t *k);
bool kms_connected(kms_t *k);          /* the connection of the last read (open or kms_refresh_connector) */
const char *kms_observed_status(kms_t *k); /* last accepted DRM connection: connected, disconnected or unknown */
#endif
