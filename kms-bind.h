/* kms-bind: a monitor (a DRM/KMS connector) bound to and unbound from a running device (UD-2 D1).
 *
 * Transport-agnostic: it knows the device only through a kmsb_feed (its current scanout and cursor, the sink
 * add/remove, the follow request and the provider events).  qdev-host drives it through its control verb
 * "kms ..." (the thin adapter); the reloadable uniq-vgpu core drives the same code through "core kms ..." once
 * the qdp control passthrough (UD-1 H-A, design 2.6-2.7, K-core) exists.  Every entry point runs on the main loop.
 *
 * Owner rule (user D-HW: the host console is never disturbed): DRM master is per card, and the first opener of a
 * primary node becomes master when nobody holds it, so the console is checked in sysfs BEFORE the card is opened.
 * A card whose fbdev emulation carries an fbcon console is refused unless take-console is given; another master
 * is refused by the kernel (drmSetMaster EBUSY); a CRTC that lights another connector is never taken.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KMS_BIND_H
#define KMS_BIND_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "kms-sink.h"

#define KMSB_MAX_MODES 128          /* = QMU_DISPLAY_MODE_LIST_MAX (testUpdateModeList clamps to 0x80) */
#define KMSB_EDID_MAX  4096
#define KMSB_SPEC_MAX  128          /* "/dev/dri/cardN:CONNECTOR": a path below 96 bytes, ':', a connector below 32 */
#define KMSB_MAX_ARGS  8            /* the longest control line: attach SPEC copy follow take-console verbose gen=N */
#define KMSB_DETACH_DEGRADED 1      /* kmsb_detach: released (master dropped, fd closed) but a restore step refused */
#define KMSB_UI_UNCHANGED 1         /* feed ui_info: the request equals the last accepted one (QDP_UI_INFO_UNCHANGED) */

typedef struct kmsb kmsb_t;

/* ---------------------------------------------------------------- the provider (monitor modes + EDID, for W7K) */
typedef struct {
    uint32_t width, height;         /* hdisplay, vdisplay */
    double   refresh_hz;            /* clock * 1000 / (htotal * vtotal), x2 interlaced, /2 doublescan, /vscan */
    uint32_t clock_khz;
    uint32_t drm_flags;             /* DRM_MODE_FLAG_* */
    uint32_t drm_type;              /* DRM_MODE_TYPE_* */
    bool     preferred;             /* DRM_MODE_TYPE_PREFERRED */
} kmsb_mode;

typedef struct {
    uint32_t size;                  /* sizeof(kmsb_monitor_info) the writer filled */
    uint64_t generation;            /* + 1 on every attach, detach and connector status change of this binding */
    bool     attached;              /* a monitor is bound (DRM master held); all fields below are 0 when not */
    bool     connected;             /* the connector's last status was "connected" */
    char     card[32];              /* "card1" */
    char     connector[32];         /* "DP-2" */
    uint16_t width_mm, height_mm;   /* drmModeConnector mmWidth/mmHeight (0: unknown) */
    uint32_t edid_serial;           /* EDID bytes 12..15 little-endian (0 without EDID) */
    char     edid_name[14];         /* EDID display product name descriptor (tag 0xFC), "" if none */
    uint32_t nmodes;                /* DRM order (the kernel sorts the preferred mode first) */
    kmsb_mode modes[KMSB_MAX_MODES];
    bool     modes_truncated;       /* the connector had more than KMSB_MAX_MODES */
    uint32_t edid_len;              /* bytes in edid[] */
    bool     edid_truncated;        /* the blob was longer than KMSB_EDID_MAX */
    uint8_t  edid[KMSB_EDID_MAX];
} kmsb_monitor_info;

/* One guest mode: qmu_display_mode without flags (QMetal include/qmu/qmetal_unified.h). */
typedef struct { uint32_t width, height; double refresh_hz; } kmsb_guest_mode;

/* The monitor's modes as a guest mode list for qmu_display_set_mode_list / a D2 attach: progressive modes only
 * (no interlace, no doublescan), the preferred one first, entries equal at the page's precision (w, h,
 * floor(refresh * 65536 + 0.5)) dropped, at most cap.  Returns the count. */
uint32_t kmsb_guest_modes(const kmsb_monitor_info *m, kmsb_guest_mode *out, uint32_t cap);

/* ---------------------------------------------------------------- the device side */
typedef struct {
    bool enabled;
    const uint8_t *pix;
    uint32_t width, height, stride;
    int fd;                         /* the pixels as a file for zero-copy (memfd), -1: none */
    uint32_t offset;
    int map_errno;                  /* positive errno when an enabled picture could not be mapped, else 0 */
} kmsb_scanout;

typedef struct {
    bool have, visible;
    const uint32_t *argb;           /* w*h ARGB8888, NULL: no image */
    uint32_t w, h, hot_x, hot_y;
    int32_t x, y;                   /* the image's top-left in scanout pixels */
} kmsb_cursor;

typedef struct {
    void *ctx;
    /* the device's current scanout and cursor, replayed into a new binding; false: none yet */
    bool (*get_scanout)(void *ctx, kmsb_scanout *out);
    bool (*get_cursor)(void *ctx, kmsb_cursor *out);
    /* after sink_add the device feeds k (kms_scanout/kms_update/kms_cursor, main loop); after sink_remove returns
     * it never calls into k again */
    void (*sink_add)(void *ctx, kms_t *k);
    void (*sink_remove)(void *ctx, kms_t *k);
    /* follow: ask the guest for a display of w x h at refresh_mhz (qdp ui_info); 0 queued, KMSB_UI_UNCHANGED, or
     * -errno refused (the monitor then does not own the guest size); NULL: the device cannot follow */
    int  (*ui_info)(void *ctx, uint32_t w, uint32_t h, uint16_t wmm, uint16_t hmm, uint32_t refresh_mhz);
    /* the provider event: attach, detach, connector status change (info valid during the call); may be NULL */
    void (*monitor_changed)(void *ctx, const kmsb_monitor_info *info);
    /* the connector's status changed ("connected", "disconnected"); may be NULL */
    void (*connector_status)(void *ctx, const char *status);
} kmsb_feed;

typedef struct {
    bool copy;                      /* the copy path only (no udmabuf zero-copy) */
    bool follow;                    /* requested: the guest takes the monitor's preferred progressive mode (ui_info)
                                       and keeps it (S3) once the device accepts it */
    bool take_console;              /* the operator accepts taking a card that carries the host console */
    bool legacy;                    /* start-time --kms without --kms-policy: kms_open as before (no sysfs/owner
                                       refusals); strict otherwise: the probed card is the opened device */
    bool verbose;
} kmsb_attach_opts;

typedef struct {
    bool attached;
    char spec[KMSB_SPEC_MAX];       /* admitted path and connector; path can alias the provider's actual card */
    kmsb_attach_opts opts;          /* as requested (opts.follow: follow requested) */
    bool size_owner;                /* follow accepted by the device: the monitor owns the guest size (S3) */
    int  setup_errno;               /* the last scan-out setup the kernel refused (0: none) and its step */
    char setup_step[16];
    bool mode_set;                  /* a mode is on the CRTC */
    uint32_t mode_w, mode_h, mode_hz;
    bool exact;                     /* the guest size is the CRTC mode (not centered) */
    bool zero_copy;                 /* the CRTC scans the device memfd directly */
    int  zc_errno;                  /* the last zero-copy refusal (0: none) and its step */
    char zc_step[24];               /* "udmabuf", "prime-import", "addfb2", "setcrtc", "seal", "range" */
    uint32_t flips_in_flight;       /* flips the sink still waits for or swallows */
    uint64_t attaches, detaches, generation;
} kmsb_status;

kmsb_t *kmsb_new(const kmsb_feed *feed);
void    kmsb_free(kmsb_t *b);       /* detaches first */
/* sysfs root for the console and status probes ("" = the real one); tests point it at a fixture tree */
void    kmsb_set_sysroot(kmsb_t *b, const char *root);

/* 0, or -errno with msg the reason; msg always gets the reply text without "ok "/"err ".  An attach whose replayed
 * scanout cannot be set up (dumb buffers, SetCrtc) is undone and refused; "no-scanout" (the device has no picture
 * yet, the mode is set with the first frame) is an accepted attach. */
int     kmsb_attach(kmsb_t *b, const char *spec, const kmsb_attach_opts *o, char *msg, size_t n);
/* 0 detached, KMSB_DETACH_DEGRADED released with a refused restore step (msg names it), -ENOENT not attached */
int     kmsb_detach(kmsb_t *b, char *msg, size_t n);
/* the follow request of an attached binding again (a start-time attach runs before the device can take ui_info):
 * 0 the monitor owns the size, -errno refused or nothing to follow (msg says which) */
int     kmsb_follow_retry(kmsb_t *b, char *msg, size_t n);
/* --kms-policy "strict[,follow|,no-follow][,take-console]" -> o (legacy false); -EINVAL on anything else */
int     kmsb_policy_parse(const char *csv, kmsb_attach_opts *o);
kms_t  *kmsb_kms(kmsb_t *b);        /* NULL while detached */
void    kmsb_get_status(kmsb_t *b, kmsb_status *st);
/* false while detached (out->attached false, out->generation set) */
bool    kmsb_monitor(kmsb_t *b, kmsb_monitor_info *out);
/* S3: may `from` re-size the guest?  Not while a following monitor owns the size (why says so). */
bool    kmsb_ui_info_allowed(kmsb_t *b, const char *from, char *why, size_t n);
/* one control line without the "kms " prefix, one reply line "ok ..." / "err ...":
 *   attach SPEC [copy] [follow|no-follow] [take-console] [gen=N] | detach [gen=N] | status | monitor
 * gen=N: refused (ESTALE) unless the binding's generation is N (a caller that read the status pins it). */
void    kmsb_control(kmsb_t *b, const char *line, char *reply, size_t n);
/* the 1 s connector poll (attached only): status change -> connector_status, re-probe, monitor_changed */
void    kmsb_poll(kmsb_t *b);

/* A core reload (K-core): the outgoing core records the binding and detaches (console restored, master dropped);
 * the incoming core re-attaches from the record.  The monitor shows the restored console/black for the reload.
 * Export returns 0 for normal or already-detached, KMSB_DETACH_DEGRADED if restoration was refused after release.
 * The adapter must carry that result; the record remains available for reconciliation in either case. */
typedef struct { uint32_t size; bool attached; char spec[KMSB_SPEC_MAX]; kmsb_attach_opts opts; } kmsb_record;
int     kmsb_export(kmsb_t *b, kmsb_record *rec);
/* 0 attached or an exact detached record on a detached binding; -EALREADY for a detached record on an attached
 * binding; -EINVAL for a record of another size, a detached record naming an output or an unterminated/empty spec
 * (nothing is touched); else kmsb_attach's result */
int     kmsb_import(kmsb_t *b, const kmsb_record *rec, char *msg, size_t n);
#endif
