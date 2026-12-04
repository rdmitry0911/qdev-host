/*
 * vtpv_v4l2.h - the AppleGVA host device's decoder over a V4L2 stateful (mem2mem) hardware decoder, e.g. the
 * Qualcomm iris VPU of the arm64 laptop (/dev/video0). Plan: apple-virgl analysis/20261204-L22-LAPTOP-HW-VIDEO-PLAN.md
 * (blocks B1, B1 r2); probe receipts evidence/runs/l22-laptop-hwvideo-20261204/b0/RESULT.md.
 *
 * Contract (Apple's host decoder, as recorded in vtpv_lavc.h): one picture per access unit, emitted in DECODE order
 * right after that unit; a unit without a coded picture is dropped without a buffer; a unit that does not decode gets
 * the decoder's status. The guest keeps one frame per session in flight, so decode() must return THIS unit's picture
 * before the next unit exists. A stateful V4L2 decoder returns pictures in display order: for a stream that reorders
 * pictures the picture of a unit can come only after later units (B0: no decode-order control on the shipped iris).
 *
 * Admitted domain (each item is enforced; anything outside it is refused, never guessed):
 *   V4L2-ADMIT-01  H.264 whose every SPS has pic_order_cnt_type == 2 (ITU-T H.264 8.2.1.3: output order equals
 *     decoding order), 4:2:0, 8-bit, frame_mbs_only. Any other SPS: VTPV_ERR_UNSUPPORTED at open (the guest keeps its
 *     own decoder; the same refusal contract as hevc10=0), or that unit fails if the SPS arrives in-band.
 *   V4L2-ADMIT-02  (B1b) Decode-order output. The V4L2 codec controls V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE = 1
 *     with V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY = 0 force the decoder to return each decoded frame after 0 frames,
 *     i.e. at once, out of display order (ext-ctrls-codec.rst). When the instance accepts both (VIDIOC_S_CTRL succeeds
 *     and returns exactly those values) before its OUTPUT STREAMON, an SPS with pic_order_cnt_type 0 or 1 is admitted
 *     as well (every other V4L2-ADMIT-01 condition unchanged). Probed at device open (a probe fd, then closed); set on
 *     every session instance, and on every reopened one (VT-V4L2-FATAL-01), before streaming. Where they are not
 *     accepted, only pic_order_cnt_type 2 is admitted: an avcC with another type is refused at open_decoder without a
 *     session instance, an in-band one fails its unit, and a reordering session whose reopened instance refuses them
 *     fails its units (VTPV_ERR_BACKEND) instead of decoding in display order. A device without the controls behaves
 *     exactly as before (they are only probed).
 *   V4L2-DOMAIN-01  The device must enumerate a stepwise/continuous H.264 frame-size range (VIDIOC_ENUM_FRAMESIZES);
 *     a device without one, or with a discrete list, is refused at open (the caps record can express only a range).
 *     Published: [device min .. min(device max, 4096)] (4096 = the H.264 domain of the other stream backends); a
 *     description outside it is refused at open_decoder.
 *   V4L2-GEOM-01  NV12 single-plane CAPTURE. The visible picture is the CAPTURE compose rectangle (VIDIOC_G_SELECTION
 *     V4L2_SEL_TGT_COMPOSE, required), at its origin; luma at data_offset + top*bpl + left, CbCr at data_offset +
 *     bpl*scanlines + (top/2)*bpl + left (scanlines = the CAPTURE format height). Refused (the unit fails): no compose
 *     rectangle, an odd origin, a rectangle outside the format, a buffer shorter than the rectangle's rows; a dequeued
 *     picture whose payload (data_offset, bytesused) does not cover the rectangle's rows fails its unit.
 *
 * Each unit is converted to Annex-B (start codes), queued alone on the OUTPUT queue with timestamp = its sequence
 * number, and the CAPTURE buffer carrying that timestamp is this unit's picture (bounded wait; it never stalls the
 * guest). The picture stays dequeued (the device lands it from the mmapped buffer) until the next unit or close of that
 * session. NV12 linear only (the iris compressed QC08C/QC10C formats have no guest pool format). The device never falls
 * back to software decode.
 *
 * Terminal outcome of every unit within one bound (first unit of a session 2x wait_ms, else wait_ms):
 *   VT-V4L2-DEFER-01  A decoder may hold a picture until later input for reasons other than reordering (the V4L2
 *     stateful contract does not promise immediate CAPTURE). If this unit's picture has not come drain_ms after it
 *     was queued, the backend drains (V4L2_DEC_CMD_STOP: every pending picture, then the LAST buffer) and resumes
 *     (V4L2_DEC_CMD_START): the picture is returned, or the unit fails if the drain ends without it. A device that
 *     refuses VIDIOC_TRY_DECODER_CMD STOP/START cannot drain: a deferred unit then fails at the bound.
 *   VT-V4L2-SRC-01  SOURCE_CHANGE mid-stream: the old sequence is drained to its LAST buffer (dev-decoder.rst
 *     "Dynamic resolution change"), then CAPTURE is reallocated for the new format and decoding continues.
 *   VT-V4L2-FATAL-01  POLLERR, a failing DQBUF on either queue, an OUTPUT buffer returned with ERROR, an unsolicited
 *     LAST, or the bound: the unit fails, the session's fd is closed and reopened, and decoding resumes at the next
 *     IDR unit (units before it fail without touching the device). The reopened instance first receives every
 *     parameter set currently held (avcC and later admitted in-band SPS/PPS, latest per id).
 *   VT-V4L2-CARRY-01  Non-picture units (parameter sets, SEI) are carried into the next picture unit up to 64 KiB;
 *     a unit that would exceed it fails with VTPV_ERR_TOO_LARGE and the carry is emptied (parameter sets stay in the
 *     per-id store). A parameter-set NAL over 1 KiB fails its unit with VTPV_ERR_TOO_LARGE.
 * Written from the V4L2 stateful decoder interface documentation and ITU-T H.264; CLEAN-ROOM.
 */
#ifndef VTPV_V4L2_H
#define VTPV_V4L2_H

#include <stddef.h>
#include <stdint.h>

#include "vtpv_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vtpv_v4l2     vtpv_v4l2;     /* one V4L2 decoder device node       */
typedef struct vtpv_v4l2_dec vtpv_v4l2_dec; /* one decoder session (its own fd)   */

/* One decoded picture, read straight from the mmapped CAPTURE buffer. Plane pointers stay valid until the next
 * decode / close on the same session. plane[] point at the compose rectangle's top-left sample. */
typedef struct vtpv_v4l2_frame {
    uint32_t       width;      /* visible size (the decoder's compose rectangle)  */
    uint32_t       height;
    uint32_t       pixfmt;     /* VTPV_PIXFMT_NV12                                */
    const uint8_t *plane[2];   /* [0] luma, [1] interleaved CbCr                  */
    size_t         stride[2];
} vtpv_v4l2_frame;

/* Open the device node: it must be a multiplanar mem2mem decoder with H.264 on OUTPUT and NV12 on CAPTURE and a
 * frame-size range (V4L2-DOMAIN-01). Opens and closes the node once to check; every decoder session opens its own
 * fd. 0 or VTPV_ERR_* with a reason. */
int  vtpv_v4l2_open(const char *dev, vtpv_v4l2 **out, char *errbuf, size_t errlen);
void vtpv_v4l2_close(vtpv_v4l2 *v);
const char *vtpv_v4l2_dev(const vtpv_v4l2 *v);
/* "frame sizes WxH..WxH (device max WxH), drain yes|no, decode order yes|no" for the device's up-line */
void vtpv_v4l2_describe(const vtpv_v4l2 *v, char *buf, size_t n);
/* 1: the device accepted the decode-order controls at the probe (V4L2-ADMIT-02) */
int  vtpv_v4l2_decode_order(const vtpv_v4l2 *v);

/* The unit wait bound (ms) for decoders opened afterwards; the first unit of a session gets twice that (capture
 * setup). Default VTPV_V4L2_WAIT_MS. The drain trigger (VT-V4L2-DEFER-01), default VTPV_V4L2_DRAIN_MS. */
#define VTPV_V4L2_WAIT_MS  1000u
#define VTPV_V4L2_DRAIN_MS 100u
#define VTPV_V4L2_MAXDIM   4096u
#define VTPV_V4L2_CARRY_MAX (64u << 10)
#define VTPV_V4L2_PS_MAX   1024u
void vtpv_v4l2_set_wait_ms(vtpv_v4l2 *v, unsigned ms);
void vtpv_v4l2_set_drain_ms(vtpv_v4l2 *v, unsigned ms);

int  vtpv_v4l2_query_caps(vtpv_v4l2 *v, vtpv_caps *out, size_t out_cap);

/* codec = VTPV_CODEC_H264 with its avcC record; anything else VTPV_ERR_UNSUPPORTED; a stream refused by
 * V4L2-ADMIT-01 or a size outside V4L2-DOMAIN-01 VTPV_ERR_UNSUPPORTED. */
int  vtpv_v4l2_open_decoder(vtpv_v4l2 *v, uint32_t codec, uint32_t width, uint32_t height,
                            const uint8_t *extradata, size_t extradata_len, vtpv_v4l2_dec **out);
/* One access unit (length-prefixed NAL units as the guest sends them). VTPV_OK and *out = this unit's picture;
 * VTPV_DROPPED: no coded picture in the unit; <0: the unit did not decode (VTPV_ERR_UNSUPPORTED: an in-band SPS the
 * admission refuses; VTPV_ERR_TOO_LARGE: VT-V4L2-CARRY-01 or the OUTPUT buffer; VTPV_ERR_BACKEND: decoder error,
 * bound, picture error, or waiting for an IDR after a reset). */
int  vtpv_v4l2_decode(vtpv_v4l2_dec *d, const uint8_t *sample, size_t sample_len, vtpv_v4l2_frame *out);
void vtpv_v4l2_close_decoder(vtpv_v4l2_dec *d);
uint32_t vtpv_v4l2_output_format(const vtpv_v4l2_dec *d);

/* Session counters (tests, telemetry). */
typedef struct vtpv_v4l2_stats {
    unsigned units, pictures, dropped, errors, timeouts, foreign, reopens;
    unsigned drains, src_changes, bad_payload, carry_overflows;
    unsigned decode_order;   /* the current instance accepted the decode-order controls (V4L2-ADMIT-02)     */
    unsigned reorder;        /* the session holds an admitted SPS with pic_order_cnt_type != 2             */
} vtpv_v4l2_stats;
void vtpv_v4l2_get_stats(const vtpv_v4l2_dec *d, vtpv_v4l2_stats *out);

/* V4L2-ADMIT-01 on one SPS NAL (NAL header first, emulation prevention present): 1 admit, 0 refuse (*why set),
 * <0 malformed. */
int  vtpv_v4l2_h264_admit(const uint8_t *sps, size_t len, const char **why);
/* the same with V4L2-ADMIT-02: decode_order != 0 also admits pic_order_cnt_type 0 and 1 */
int  vtpv_v4l2_h264_admit_order(const uint8_t *sps, size_t len, int decode_order, const char **why);

/* ---- vtpv_decoder_backend adapter (ctx = vtpv_v4l2 *) ---- */
const vtpv_decoder_backend *vtpv_v4l2_backend(void);
/* The current picture of a surface id (the session's id), for the device's direct landing. */
int  vtpv_v4l2_get_frame(vtpv_v4l2 *v, uint32_t surface_id, vtpv_v4l2_frame *out);

/* ---- the system-call boundary (tests: a V4L2 boundary double; production: libc). NULL restores libc. Process-
 * global; set it before vtpv_v4l2_open and not while a session is open. mmap returns NULL on failure. ---- */
typedef struct vtpv_v4l2_sys {
    int   (*open)(const char *path, int flags);
    int   (*close)(int fd);
    int   (*ioctl)(int fd, unsigned long req, void *arg);
    int   (*poll1)(int fd, short events, short *revents, int timeout_ms);
    void *(*mmap)(size_t len, int prot, int fd, int64_t off);
    int   (*munmap)(void *p, size_t len);
} vtpv_v4l2_sys;
void vtpv_v4l2_set_sys(const vtpv_v4l2_sys *s);
/* device handles open now (vtpv_v4l2_open minus vtpv_v4l2_close): a refused device setup must leave it unchanged */
int  vtpv_v4l2_live(void);

#ifdef __cplusplus
}
#endif

#endif /* VTPV_V4L2_H */
