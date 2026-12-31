/*
 * uniq-vgpu plugin: the display's mode lists and its physical size
 * (D-ARM64-DISPLAY-PHYSICAL-SIZE).
 *
 * The guest's physical display size is the one the VMM gives the display
 * (PGDisplayDescriptor.sizeInMillimeters). The PG host copies it unchanged
 * into the display shared-state page (-[_PGDisplayNub testUpdateSettings],
 * ParavirtualizedGraphics arm64e 25G83 @0x22c75f754: +0x24/+0x28 float mm,
 * +0x14/+0x16 = (short)(int)(mm + 0.5)); QMetal's qmu_display_settings is
 * that description. The guest's AppleParavirtDisplay::createDisplayAttributes
 * (AppleParavirtGPUIOGPUFamily arm64e 25G83 @0xfffffe00084df748) reports
 * (u16 + 9) / 10 cm from it, and an arm64 WindowServer takes its native mode
 * from that aspect ratio.
 *
 * - display-ppi not given: nothing here replaces QMetal's default, reference
 *   QEMU apple-gfx.m's 400 x 300 mm (the x86 reference stack).
 * - display-ppi=N: the size is the preferred mode's pixels at N pixels per
 *   inch, as Virtualization.framework describes a display
 *   (VZMacGraphicsDisplayConfiguration widthInPixels / heightInPixels /
 *   pixelsPerInch, an integer of at least 1: validateWithError:, x86_64 25C56
 *   @0x7ffb165b9eb0) and converts it in its VM service: (float)px /
 *   ((float)N / 25.46f) mm, unrounded (pvg_display_mm_at_ppi). The mode list
 *   is VZ's too: that one mode (D-ARM64-DISPLAY-SINGLE-TIMING).
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#ifndef PVG_DISPLAY_SIZE_H
#define PVG_DISPLAY_SIZE_H

#include <stdbool.h>
#include <stdint.h>
#include "qdp.h"
#include "qmu/qmetal_unified.h"

/* the configured list: reference apple-gfx.m:45-49, mode 0 the configured one */
#define PVG_DISPLAY_CONFIGURED_MODES 3u

/* +0x14/+0x16 of the display page hold whole millimetres in 16 bits */
#define PVG_DISPLAY_PAGE_MM_MAX 65535u

/* display-ppi=: a decimal integer of at least 1 (VZ's pixelsPerInch). */
bool pvg_display_ppi_parse(const char *v, uint32_t *ppi);

/* One side in millimetres: px pixels at ppi pixels per inch, by VZ's float32
 * conversion. False for px or ppi 0, or more than the page's 65535 mm. */
bool pvg_display_mm_at_ppi(uint32_t px, uint32_t ppi, float *mm);

/* DISPLAY-RATES-01 (L177): the refresh rate a guest display is offered.
 *
 * The rate is a fact about the display the guest's picture goes to, stated by whoever knows it:
 * - the --kms panel's own list (display_attach on port 0): each size at the fastest rate the panel lists for it, the
 *   mode kms-sink.c scanout_set picks for that size; a size the panel does not list is scaled into its preferred
 *   mode, so it has that mode's rate;
 * - else display-hz=, the operator's statement for a display qdev-host cannot see (as display-ppi= is for its density);
 * - else 60 Hz, as Virtualization and the reference QEMU device always offer.
 * A rate up to 61 Hz is offered as 60 exactly, as before (59.94, 59.95 and 60.3 Hz are the 60 Hz modes of real panels);
 * a rate above 200 Hz is not offered: the eee1 kext's VBL timer takes periods from 5 ms (AppleVirgl.cpp
 * updateVBLPeriod), and falls back to 60 Hz below that.  A size keeps 60 Hz when none of its rates can be offered. */
#define PVG_DISPLAY_HZ_DEFAULT 60.0
#define PVG_DISPLAY_HZ_MIN 60u
#define PVG_DISPLAY_HZ_60_BELOW 61.0
#define PVG_DISPLAY_HZ_MAX 200u

/* display-hz=: a decimal integer, 60..200. */
bool pvg_display_hz_parse(const char *v, double *hz);

/* The rate of a display of w x h pixels shown on the panel of a display_attach request (above).  0, or -EINVAL for a
 * malformed request. */
int pvg_display_panel_hz(const qdp_display_attach *a, uint32_t w, uint32_t h, double *hz);

/* The mode the panel itself runs in while the guest shows w x h pixels (kms-sink.c scanout_set: its fastest mode of
 * that size, else its preferred mode), at the panel's own rate: not capped, not rounded to 60.  0, or -EINVAL. */
int pvg_display_panel_shows(const qdp_display_attach *a, uint32_t w, uint32_t h, qdp_display_mode *m);

/* The configured list (xres x yres, 1440x1080, 1280x1024) at hz; returns
 * PVG_DISPLAY_CONFIGURED_MODES. */
uint32_t pvg_display_configured_modes(uint32_t xres, uint32_t yres, double hz, qmu_display_mode *modes);

/* D-ARM64-DISPLAY-SINGLE-TIMING: VZ's list, the one mode xres x yres at
 * hz (VZ: 60), flags 0 (Virtualization VM service 25C56 arm64e 0x100162cbc-
 * 0x100162d2c and 0x1001641bc-0x10016422c: one PGDisplayMode
 * initWithSizeInPixels:(w | h << 16) refreshRateInHz:60.0, an NSArray of
 * count 1, setModeList:). Every guest resolution is then a scaled mode of the
 * one timing; with more timings, a guest that switched timing kept placing the
 * cursor inside the boot timing's pixels (VM 102, 2026-12-05). Returns 1. */
uint32_t pvg_display_vz_modes(uint32_t xres, uint32_t yres, double hz, qmu_display_mode *modes);

/* The Session's list at creation (qmu_extended_config): VZ's single mode with
 * display-ppi (ppi != 0), else the configured apple-gfx.m list. Returns the
 * count, at most PVG_DISPLAY_CONFIGURED_MODES. */
uint32_t pvg_display_session_modes(uint32_t xres, uint32_t yres, uint32_t ppi, double hz, qmu_display_mode *modes);

/* What a new Session gets beyond qmu_extended_config:
 * 0 - nothing (no display-ppi, 60 Hz): QMetal's configured list and default size stand;
 * 1 - without display-ppi at another rate: the configured list at hz, QMetal's default 400 x 300 mm;
 * 1 - VZ's single mode in modes[0..*count) (*count 1) with settings at ppi;
 * -ERANGE - display-ppi gives xres x yres a size the page cannot hold. */
int pvg_display_configured_install(uint32_t xres, uint32_t yres, uint32_t ppi, double hz,
                                   qmu_display_mode *modes, uint32_t *count,
                                   qmu_display_settings *settings);

/* The one-mode list and settings for a normalized, accepted UI size request:
 * the request's mm when it gives both; otherwise the size at ppi when
 * display-ppi is given, else the provisional 4.8 px/mm. False only when ppi
 * gives a size the page cannot hold. */
bool pvg_ui_info_mode_list(const qdp_ui_info *req, uint32_t ppi, qmu_display_mode *mode,
                           qmu_display_settings *settings);

/* X86-SCALED-MODES-01 (L177).
 *
 * An x86 guest (AppleParavirtGPU's IOFramebuffer, or the eee1 kext built on it) offers only the host's modes:
 * - Stock 25C56 x86 AppleParavirtFramebuffer publishes no IOFBScalerInfo; its getAttributeForConnection answers only
 *   'cena', 'enab' and 'hddc'.
 * - The x86 25C56 CoreDisplay IOFBBuildModeList installs scaled resolutions, the half-size HiDPI one included, only for
 *   a framebuffer with IOFBScalerInfo.
 * - So every option the guest's Displays shows is a host mode.
 *
 * The scaled sizes come from the guest OS's own list, Tahoe 25C56
 * CoreDisplay.framework/Resources/IOGraphicsProperties.plist "scale-resolutions-4k" (sha256 edca76be..., the list
 * CoreDisplay installs for a 4K display with a scaler):
 * - Each width below the preferred mode's is taken with a height of (uint32)(w / (W / (float)H)), CoreDisplay's
 *   height for an entry without one.
 * - At least 640x480 (IOFBInstallScaledResolution's minimum).
 * - Each size once, kept only if the guest can take it (pvg_display_mode_refusal), at the preferred mode's rate, flags 0.
 * - The preferred mode stays first (the guest's EDID marks it preferred); then the widths, largest first; at most
 *   QMU_DISPLAY_MODE_LIST_MAX in all.
 *
 * Entries the list gives with their own height (1440x900, 1920x1200, 2560x1600 ...) are not added: they are another
 * aspect ratio than the preferred mode's.
 *
 * modes[0] holds the preferred mode on entry. Returns the new count (at least 1). */
uint32_t pvg_display_x86_scaled_modes(qmu_display_mode *modes);

/* The UI size request's list: pvg_ui_info_mode_list's mode, then for an x86 guest (x86_scaled) the scaled sizes of
 * pvg_display_x86_scaled_modes. An arm64 guest keeps the one mode (D-ARM64-DISPLAY-SINGLE-TIMING).
 * Returns the count (at least 1), or 0 when pvg_ui_info_mode_list returns false; modes holds
 * QMU_DISPLAY_MODE_LIST_MAX entries. */
uint32_t pvg_ui_info_mode_list_for_guest(const qdp_ui_info *req, uint32_t ppi, bool x86_scaled, qmu_display_mode *modes,
                                         qmu_display_settings *settings);

/* D-CURSOR-1X-EDGE (apple-virgl L61, UVG-CURSOR-SPACE-01): a point (*x, *y) in the pixels of the guest's display
 * mode, mode_w x mode_h, into the pixels of a scan_w x scan_h scanout that the mode shows aspect-fit and centred,
 * to the nearest scanout pixel (halves up); a point outside the scanout's rectangle maps outside the scanout,
 * unclamped.  Unchanged when a size is 0 or scanout and mode are the same size.
 * The PG cursor position is the display page's +0xe00 word (-[_PGDisplayNub cursorPosition], arm64e 25G83
 * @0x22c75f474), which the stock arm64 guest writes in its mode's pixels (AppleParavirtDisplay::
 * program_hardware_cursor_position_gated @0xfffffe00084e4374); a qdp cursor is in scanout pixels (qdp.h).  VM 102 on
 * VZ's single timing 2880x1800 (qdev 78e4f12, 2026-12-05): scanout 1344x1008 at +240+0 in 2400x1800, rounded to the
 * nearest mode pixel (doorbells (2538,1698) and (1429,890)). */
void pvg_display_mode_point_to_scanout(uint32_t mode_w, uint32_t mode_h, uint32_t scan_w, uint32_t scan_h,
                                       int32_t *x, int32_t *y);

/* NULL when the guest can be offered one mode of w x h pixels at refresh_mhz (millihertz), else the reason: the
 * guest limits a UI size request is held to (uniq-vgpu.c pvg_ui_info_refusal documents their reference sources):
 * each side 1..16384, at most 16777216 pixels, the guest edidInit pixel clock, and 60..200 Hz (DISPLAY-RATES-01). */
const char *pvg_display_mode_refusal(uint32_t w, uint32_t h, uint32_t refresh_mhz);

/* L130 PANEL-MODES-01: port 0's list from the host's description of the primary display's monitor (qdp v5
 * display_attach on port 0: the --kms panel).  Each size of the request once, in its order (the preferred mode
 * first), at the panel's rate for it (DISPLAY-RATES-01), those pvg_display_mode_refusal refuses left out (*dropped counts them), at most
 * QMU_DISPLAY_MODE_LIST_MAX; settings: the request's mm when it gives both, else the first mode at the UI path's
 * 4.8 px/mm; serial 1, no origin, scale 0 (the primary display keeps its identity).  Returns 0, or -EINVAL for a
 * malformed request or one without a size the guest can take (nothing is changed then). */
int pvg_display_panel_modes(const qdp_display_attach *a, qmu_display_mode *modes, uint32_t *count,
                            qmu_display_settings *settings, uint32_t *dropped);

/* L118 U6a: a display slot's QMetal mode list and descriptor from a qdp v5 attach request for slot `port`.  Returns
 * 0, or -EINVAL when the request cannot be handed to QMetal (nothing is changed then). */
int pvg_display_slot_attach(const qdp_display_attach *a, uint32_t port, qmu_display_mode *modes,
                            qmu_display_descriptor *desc);

#endif
