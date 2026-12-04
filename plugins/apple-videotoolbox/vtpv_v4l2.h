/*
 * vtpv_v4l2.h - the AppleGVA host device's decoder over a V4L2 stateful (mem2mem) hardware decoder, e.g. the
 * Qualcomm iris VPU of the arm64 laptop (/dev/video0). Plan: apple-virgl analysis/20261204-L22-LAPTOP-HW-VIDEO-PLAN.md
 * (block B1); probe receipts evidence/runs/l22-laptop-hwvideo-20261204/b0/RESULT.md.
 *
 * Contract (Apple's host decoder, as recorded in vtpv_lavc.h): one picture per access unit, emitted in DECODE order
 * right after that unit; a unit without a coded picture is dropped without a buffer; a unit that does not decode gets
 * the decoder's status. The guest keeps one frame per session in flight, so decode() must return THIS unit's picture
 * before the next unit exists. A stateful V4L2 decoder returns pictures in display order: for a stream that reorders
 * pictures the picture of a unit can come only after later units (B0: the iris decoder has no decode-order control
 * as shipped). This backend therefore admits only streams whose order is provably the decode order:
 *
 *   V4L2-ADMIT-01: H.264 whose every SPS has pic_order_cnt_type == 2 (ITU-T H.264 8.2.1.3: output order equals
 *   decoding order), 4:2:0, 8-bit, frame_mbs_only. Any other SPS: VTPV_ERR_UNSUPPORTED at open (the guest keeps its
 *   own decoder; the same refusal contract as hevc10=0), or that unit fails if the SPS arrives in-band.
 *
 * Each unit is converted to Annex-B (start codes; the avcC SPS/PPS precede the first unit after open), queued alone on
 * the OUTPUT queue with timestamp = its sequence number, and the CAPTURE buffer carrying that timestamp is this unit's
 * picture (bounded wait; a missing picture fails the unit, it never stalls the guest). The picture stays dequeued (the
 * device lands it from the mmapped buffer) until the next unit or close of that session. NV12 linear only (the iris
 * compressed QC08C/QC10C formats have no guest pool format). The device never falls back to software decode.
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
 * decode / close on the same session. */
typedef struct vtpv_v4l2_frame {
    uint32_t       width;      /* visible size (the decoder's compose rectangle)  */
    uint32_t       height;
    uint32_t       pixfmt;     /* VTPV_PIXFMT_NV12                                */
    const uint8_t *plane[2];   /* [0] luma, [1] interleaved CbCr                  */
    size_t         stride[2];
} vtpv_v4l2_frame;

/* Open the device node: it must be a multiplanar mem2mem decoder with H.264 on OUTPUT and NV12 on CAPTURE. Opens
 * and closes the node once to check; every decoder session opens its own fd. 0 or VTPV_ERR_* with a reason. */
int  vtpv_v4l2_open(const char *dev, vtpv_v4l2 **out, char *errbuf, size_t errlen);
void vtpv_v4l2_close(vtpv_v4l2 *v);
const char *vtpv_v4l2_dev(const vtpv_v4l2 *v);

/* The unit wait bound (ms) for decoders opened afterwards; the first unit of a session gets twice that (capture
 * setup). Default VTPV_V4L2_WAIT_MS. */
#define VTPV_V4L2_WAIT_MS 1000u
void vtpv_v4l2_set_wait_ms(vtpv_v4l2 *v, unsigned ms);

int  vtpv_v4l2_query_caps(vtpv_v4l2 *v, vtpv_caps *out, size_t out_cap);

/* codec = VTPV_CODEC_H264 with its avcC record; anything else VTPV_ERR_UNSUPPORTED; a stream refused by
 * V4L2-ADMIT-01 VTPV_ERR_UNSUPPORTED. */
int  vtpv_v4l2_open_decoder(vtpv_v4l2 *v, uint32_t codec, uint32_t width, uint32_t height,
                            const uint8_t *extradata, size_t extradata_len, vtpv_v4l2_dec **out);
/* One access unit (length-prefixed NAL units as the guest sends them). VTPV_OK and *out = this unit's picture;
 * VTPV_DROPPED: no coded picture in the unit; <0: the unit did not decode (VTPV_ERR_UNSUPPORTED: an in-band SPS the
 * admission refuses; VTPV_ERR_BACKEND: decoder error, timeout or a picture of another unit). */
int  vtpv_v4l2_decode(vtpv_v4l2_dec *d, const uint8_t *sample, size_t sample_len, vtpv_v4l2_frame *out);
void vtpv_v4l2_close_decoder(vtpv_v4l2_dec *d);
uint32_t vtpv_v4l2_output_format(const vtpv_v4l2_dec *d);

/* Session counters (tests, telemetry). */
typedef struct vtpv_v4l2_stats {
    unsigned units, pictures, dropped, errors, timeouts, foreign, reopens;
} vtpv_v4l2_stats;
void vtpv_v4l2_get_stats(const vtpv_v4l2_dec *d, vtpv_v4l2_stats *out);

/* V4L2-ADMIT-01 on one SPS NAL (NAL header first, emulation prevention present): 1 admit, 0 refuse (*why set),
 * <0 malformed. */
int  vtpv_v4l2_h264_admit(const uint8_t *sps, size_t len, const char **why);

/* ---- vtpv_decoder_backend adapter (ctx = vtpv_v4l2 *) ---- */
const vtpv_decoder_backend *vtpv_v4l2_backend(void);
/* The current picture of a surface id (the session's id), for the device's direct landing. */
int  vtpv_v4l2_get_frame(vtpv_v4l2 *v, uint32_t surface_id, vtpv_v4l2_frame *out);

#ifdef __cplusplus
}
#endif

#endif /* VTPV_V4L2_H */
