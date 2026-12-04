/*
 * vtpv_v4l2.h - the AppleGVA host device's decoder over a V4L2 stateful (mem2mem) hardware decoder, e.g. the
 * Qualcomm iris VPU of the arm64 laptop (/dev/video0). Plan: apple-virgl analysis/20261204-L22-LAPTOP-HW-VIDEO-PLAN.md
 * (blocks B1, B1 r2, B1 r3); probe receipts evidence/runs/l22-laptop-hwvideo-20261204/b0/RESULT.md.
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
 *   V4L2-ADMIT-02  (B1b r2) Decode-order output, in one qualified domain only: the Qualcomm iris driver
 *     (VIDIOC_QUERYCAP driver "iris_driver", iris_vidc.c:21/499) carrying the decode-order patch (apple-virgl
 *     2c33f88daf, 0001-media-iris-add-decode-order-output, sha256 8cbc53f4...; the owner's module srcversion
 *     DC927330716BE35E391ABBF = iris-glymur-src.tgz sha256 33b3cea7... + that patch). Any other driver: the controls
 *     are never touched and only V4L2-ADMIT-01 applies. Source facts (patched tree):
 *       - the pair V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE / _DISPLAY_DELAY exists only with the patch (the base
 *         iris_ctrls.c maps neither; patched iris_ctrls.c:166-169/321-324, iris_hfi_gen2.c:1109-1134, both 0..1,
 *         default 0, not dynamic: S_CTRL while OUTPUT streams is EINVAL, iris_ctrls.c:343-345);
 *       - at OUTPUT STREAMON (iris_vdec.c:369-373 -> iris_set_properties, iris_ctrls.c:1653-1674) the instance sends
 *         HFI_PROP_DECODE_ORDER_OUTPUT = ENABLE && !DELAY when the client set either (iris_ctrls.c:1625-1650); the
 *         set result is not checked there (iris_ctrls.c:1670), so firmware acceptance is runtime evidence only;
 *         (B1b r4) that pinned patch v1 also sends the value 0 for a withdrawn request (ENABLE back to 0); the kernel
 *         patch v2 (apple-virgl analysis/20261204-L22-IRIS-DECODE-ORDER) sends the property only for ENABLE 1 / DELAY 0
 *         and nothing otherwise. The backend's contract is the same on both: ON or OFF is proved by read-back;
 *       - buffer ownership: every decoder CAPTURE format (NV12/QC08C/P010/QC10C, iris_vdec.c:66-71) runs in split
 *         mode (iris_utils.c:43-48 -> HFI_PROP_OPB_ENABLE, iris_hfi_gen2_command.c:462-474): reference pictures live in
 *         driver-internal BUF_DPB buffers (iris_buffer.c:463-467, iris_vpu_buffer.c:2583-2593, queued at STREAMON
 *         iris_vb2.c:208) and the CAPTURE buffer is the output copy; a CAPTURE buffer is returned whole (no read-only
 *         hold: HFI_BUF_FW_FLAG_READONLY is never consumed, iris_hfi_gen2_response.c:97-121/348-391). The backend
 *         reads the picture from the dequeued buffer and the guest gets a copy, never the buffer.
 *     Why the driver name is the domain (B1b r3): the generic meaning of the pair (ext-ctrls-codec.rst: a frame is
 *     returned after "display delay" frames, which "may result in frames returned out of display order") does not by
 *     itself promise one picture per unit in decode order nor where reference pictures live; both were established
 *     only from this driver's source, and the kernel names that driver to userspace only by
 *     VIDIOC_QUERYCAP.driver (iris_vidc.c:21/499; srcversion is not visible through V4L2). The name alone is not
 *     taken as proof of the patch: the probe also requires (a) the drain (TRY_DECODER_CMD STOP/START, the recovery
 *     of a unit whose picture does not come), (b) both controls described by VIDIOC_QUERYCTRL as the patched source
 *     creates them (v4l2_ctrl_new_std from caps 0..1 step 1 default 0, patched iris_ctrls.c:404-410: ENABLE boolean
 *     0..1, DELAY integer with 0 in range, neither disabled, read-only nor write-only; the unpatched iris has
 *     neither control), and (c) the requested state read back (below). Any of them missing: the controls are not
 *     touched (a) (b) or withdrawn (c), and only V4L2-ADMIT-01 applies. Every unit still waits for its own timestamp.
 *     Control state is READ BACK (VIDIOC_G_CTRL; S_CTRL's value is write-only): the probe and every session instance
 *     (and every reopened one, VT-V4L2-FATAL-01) request ENABLE 1 / DELAY 0 before streaming; ON = read back 1 / 0;
 *     otherwise ENABLE 0 is requested and must read back 0 (OFF); neither proved -> that instance is refused AND the
 *     device is demoted for the rest of the handle's life (a failed withdrawal departs from the audited source, where
 *     ENABLE 0 is always accepted before streaming): decode order is off, every later reordering session is refused
 *     at open_decoder and a running one's reopen is refused; describe says "control state unproved". With ON
 *     an SPS with pic_order_cnt_type 0 is admitted too (type 1 stays held: no qualified positive fixture). The
 *     one-picture-per-unit outcome is not inferred from the controls: every unit still waits for the CAPTURE buffer
 *     carrying its own timestamp within its bound (VT-V4L2-DEFER-01), else it fails. A reordering session whose
 *     instance is not ON fails its units (VTPV_ERR_BACKEND); an avcC with type 0 without ON is refused at
 *     open_decoder; an in-band SPS outside this admission is VT-V4L2-RESYNC-01.
 *   V4L2-DOMAIN-01  The device must enumerate a stepwise/continuous H.264 frame-size range (VIDIOC_ENUM_FRAMESIZES on
 *     the coded format: CODED sizes); a device without one, or with a discrete list, is refused at open (the caps
 *     record can express only a range). The step must put every 16-aligned coded size (H.264, frame_mbs_only) of the
 *     range on the grid (step 1/2/4/8/16 dividing the minimum; CONTINUOUS = step 1), else the device is refused.
 *     NV12 is looked for on CAPTURE after H.264 is selected on OUTPUT (dev-decoder.rst "Querying capabilities": the
 *     raw formats depend on the coded format). Published maximum: min(device max, 4096) rounded down to 16 (4096 =
 *     the H.264 domain of the other stream backends), so a visible size within it has a coded size within it; a
 *     description whose coded size (16-aligned) is outside [device min .. that maximum] is refused at open_decoder.
 *     The OUTPUT format carries the coded size.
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
 *     with V4L2_DEC_CMD_START only once the drain is complete on both queues (dev-decoder.rst "Drain": the LAST
 *     CAPTURE buffer and every OUTPUT buffer queued before the STOP dequeued, in either order; START before that is
 *     EBUSY): the picture is returned, or the unit fails if the drain ends without it; a drain that does not complete
 *     within the bound, or a refused START, is VT-V4L2-FATAL-01. A device that refuses VIDIOC_TRY_DECODER_CMD
 *     STOP/START cannot drain: a deferred unit then fails at the bound.
 *   VT-V4L2-SRC-01  SOURCE_CHANGE mid-stream: the old sequence is drained to its LAST buffer (dev-decoder.rst
 *     "Dynamic resolution change"), then CAPTURE is reallocated for the new format and decoding continues. (r4) A
 *     LAST buffer is classified only after every queued event has been taken: the SOURCE_CHANGE is queued before the
 *     old sequence's LAST (DRC steps 1-2) but can arrive after the client's last DQEVENT, so the event may be seen
 *     after the LAST it explains. (r5) A change reached during a drain is handled first; its CAPTURE STREAMOFF may end
 *     the drain ("Drain": STREAMOFF on either queue aborts it) or the drain may continue past it ("Drain" step 2;
 *     iris keeps the drain sub-state). The backend then STOPs again: EBUSY (a drain in progress) = it continues,
 *     success = a new drain of the same input. Either way the unit's picture and exactly one drain LAST follow, then
 *     START once both queues are drained; nothing waits for a retired drain's LAST.
 *     (B1 r5) CAPTURE generations: a LAST is classified BEFORE its buffer is held or requeued; once a change is known
 *     every buffer dequeued belongs to the generation it retires - never held, never requeued (STREAMOFF returns it),
 *     and a picture held in it is released before the pool is, so no pointer into a retired buffer is published.
 *     This unit's picture in that generation (on the change's LAST - iris keeps a payload there - or before it) is
 *     refused (the unit fails, VTPV_ERR_BACKEND; the instance stays): V4L2-ADMIT-03 puts every parameter set the
 *     device sees before the unit's first slice, so the unit's picture follows the change point. The new pool is
 *     queued only after CAPTURE STREAMON: vb2 hands buffers queued before STREAMON to the driver before its
 *     start_streaming clears the pending change, and iris returns such a buffer at once as another LAST when the old
 *     LAST was an empty (ERROR) one (iris_vb2.c:321-336, iris_hfi_gen2_response.c:392-395, iris_buffer.c:899-904).
 *     After the change inside a drain, EBUSY on the second STOP is a drain in progress (iris: DRAIN set, also after
 *     its LAST, until START): its LAST comes from the firmware or, if the firmware ended the drain with the change's
 *     own LAST, as the first buffer queued after STREAMON (STREAMON resets "LAST returned", iris_common.c:163). After
 *     START one sweep collects this unit's picture if it is already done; a drain that ended before the picture
 *     exists fails the unit without a reset.
 *     QUALIFICATION HOLD: what the firmware does with a pending drain across the change's CAPTURE STREAMOFF is not in
 *     the driver source. If it drops the drain, no LAST ever comes and STOP/START stay EBUSY: the unit ends at its
 *     bound with VT-V4L2-FATAL-01 (a clean per-session reset, the guest sees the error), never a hang.
 *   VT-V4L2-ERR-01  (B1 r5) An ERROR CAPTURE buffer that is not LAST, while this unit's picture is outstanding, fails
 *     the unit at once (VTPV_ERR_BACKEND, no drain, no reset): iris sends every ERROR buffer with payload 0 and
 *     timestamp 0 (iris_buffer.c:899-904), so it cannot be matched by timestamp; one unit is in flight, so it is
 *     this unit's.
 *   VT-V4L2-FATAL-01  POLLERR, a failing DQBUF on either queue, an OUTPUT buffer returned with ERROR, an unsolicited
 *     LAST, or the bound: the unit fails, the session's fd is closed and reopened, and decoding resumes at the next
 *     IDR unit (units before it fail without touching the device). The reopened instance first receives every
 *     parameter set currently held (avcC and later admitted in-band SPS/PPS, latest per id).
 *   VT-V4L2-CARRY-01  Non-picture units (parameter sets, SEI) are carried into the next picture unit up to 64 KiB;
 *     a unit that would exceed it fails with VTPV_ERR_TOO_LARGE before anything of it is stored, the carry is
 *     emptied, and the next picture unit is preceded by every held parameter set (so the decoder gets exactly the
 *     store, including the sets of the discarded carry). A picture unit that cannot be queued (TOO_LARGE: larger than
 *     the smallest OUTPUT buffer with the header it would carry) is handled the same way (r5: checked before anything
 *     of it is committed - its parameter sets never enter the store and a pending resync stays), and if it held a
 *     reference picture (nal_ref_idc != 0) recovery waits for an IDR. (B1 r5) Like the overflow, it empties the carry:
 *     the carried SEI belonged to the refused picture, the carried parameter sets are in the store and precede the
 *     next picture unit. So does an inter unit refused while recovery waits for an IDR.
 *   VT-V4L2-RESYNC-01  A unit whose parameter set is refused (an SPS outside V4L2-ADMIT-01, a parameter-set NAL over
 *     1 KiB -> VTPV_ERR_TOO_LARGE, a malformed one, one placed after a slice - V4L2-ADMIT-03) fails without anything of
 *     it stored or sent; the store and the decoder keep the last coherent sets. Because the stream's next units were
 *     coded against the refused sets, every unit then fails (VTPV_ERR_BACKEND, no device work, nothing stored) until a
 *     unit carrying an admitted SPS; from there decoding resumes at the next IDR (this unit or a later one). (B1 r5)
 *     Only a refused parameter set starts it: a unit failing for its framing (a bad NAL length, trailing bytes) is
 *     VTPV_ERR_MALFORMED with nothing of it stored or sent, and decoding continues. An admitted SPS in an inter unit
 *     ends it: that unit fails without device work (it waits for the IDR) but its parameter sets are committed.
 *   VT-V4L2-IDR-01  (B1 r5) While recovery waits for an IDR (after VT-V4L2-FATAL-01, a refused reference picture or a
 *     resync), an inter unit fails without device work, but its parameter sets are the stream's current ones: they
 *     are committed and the IDR's bitstream is preceded by every held set.
 *   V4L2-ADMIT-03  (B1 r5) Every parameter set of a unit comes before its first slice. A parameter set after a slice
 *     would begin the next access unit (ITU-T H.264 7.4.1.2.3; the unit would not be one picture) and a sequence
 *     change there would put this unit's picture before the change point: refused as above (VTPV_ERR_MALFORMED).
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
/* "coded frame sizes WxH..WxH (device max WxH, step WxH), drain yes|no, decode order yes (iris_driver, confirmed by
 * G_CTRL)|no (iris_driver, not confirmed)|no" for the device's up-line */
void vtpv_v4l2_describe(const vtpv_v4l2 *v, char *buf, size_t n);
/* 1: an iris_driver device whose probe instance read back decode-order output ON (V4L2-ADMIT-02) */
int  vtpv_v4l2_decode_order(const vtpv_v4l2 *v);
#define VTPV_V4L2_ORDER_DRIVER "iris_driver"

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
    unsigned drain_restops;   /* resolution change inside a drain: the second STOP was accepted (the drain had ended) */
    unsigned drain_continued; /* ... the second STOP was EBUSY and that drain's LAST came                           */
    unsigned drain_busy;      /* (B1 r5) ... the second STOP was EBUSY (a drain in progress)                         */
    unsigned old_seq_pictures;/* (B1 r5) this unit's picture in a CAPTURE generation a resolution change retires     */
    unsigned pic_errors;      /* (B1 r5) an ERROR CAPTURE buffer failed the unit                                      */
    unsigned decode_order;   /* the current instance read back decode-order output ON (V4L2-ADMIT-02)       */
    unsigned order_unproved; /* instances refused: control state neither ON nor a confirmed OFF            */
    unsigned reorder;        /* the session holds an admitted SPS with pic_order_cnt_type != 2             */
} vtpv_v4l2_stats;
void vtpv_v4l2_get_stats(const vtpv_v4l2_dec *d, vtpv_v4l2_stats *out);

/* V4L2-ADMIT-01 on one SPS NAL (NAL header first, emulation prevention present): 1 admit, 0 refuse (*why set),
 * <0 malformed. */
int  vtpv_v4l2_h264_admit(const uint8_t *sps, size_t len, const char **why);
/* the same with V4L2-ADMIT-02: decode_order != 0 also admits pic_order_cnt_type 0 (type 1 stays held) */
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
