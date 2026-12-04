/*
 * test_v4l2_double.h - a deterministic V4L2 stateful H.264 decoder BOUNDARY DOUBLE for the backend=v4l2 tests
 * (installed through vtpv_v4l2_set_sys). Scope: the V4L2 stateful decoder interface as dev-decoder.rst describes it -
 * formats, frame-size enumeration, buffers on two queues, SOURCE_CHANGE and EOS events, the compose selection, drain
 * (V4L2_DEC_CMD_STOP -> pending pictures -> the LAST buffer, then EPIPE until START; START/STOP are EBUSY until the
 * LAST buffer and every OUTPUT buffer queued before the STOP are dequeued), dynamic resolution change (LAST
 * of the old sequence and SOURCE_CHANGE, both visible together or - ev_at_last - the event only once that LAST is
 * dequeued; CAPTURE reallocated by the client; a drain in progress continues after the change to its own LAST, which
 * is the only LAST completing it - or, drc_aborts_drain, ends at the change's CAPTURE STREAMOFF), and fault injection. It does not
 * decode: the "picture" of a unit is a deterministic NV12 pattern of an FNV-1a hash of the unit's VCL NAL bytes
 * (v4d_luma / v4d_chroma), written into the compose rectangle at the configured origin and data_offset; every other
 * byte of the buffer is 0xEE. The coded size comes from the SPS it is given (pic_width/height_in_mbs, frame cropping;
 * profiles without the high-profile fields only). Not evidence of any real decoder, firmware or GPU behaviour.
 *
 * (B1 r5) The drain and resolution-change STATE follows the iris driver source exactly (the pinned patched tree,
 * qcom-iris srcversion DC927330716BE35E391ABBF; file:line there), not the client under test:
 *  - four sub-states DRAIN, DRAIN_LAST, DRC, DRC_LAST (iris_state.c); DRAIN_LAST / DRC_LAST are set when the firmware
 *    returns the buffer flagged LAST / PSC_LAST (iris_hfi_gen2_response.c:357-367), not when the client dequeues it;
 *  - STOP only while OUTPUT streams and DRAIN is clear, else EBUSY - also after the drain's LAST, until START
 *    (iris_state.c:270-273, iris_vidc.c:632-635); START only with DRC+DRC_LAST (cleared first) or DRAIN+DRAIN_LAST,
 *    else EBUSY (iris_state.c:266-269, iris_vdec.c:477-537); CAPTURE STREAMON clears DRC+DRC_LAST, else
 *    DRAIN+DRAIN_LAST (iris_common.c:112-121); CAPTURE STREAMOFF clears neither (iris_common.c:211-236);
 *  - an empty CAPTURE buffer without the firmware's drain LAST while both queues stream is ERROR
 *    (iris_hfi_gen2_response.c:392-395), and every ERROR buffer goes out with payload 0, timestamp 0 and without
 *    marking the LAST returned (iris_buffer.c:899-904): the empty old-sequence LAST of a resolution change is
 *    LAST|ERROR; a CAPTURE buffer handed to the driver while a DRC or drain LAST is pending and no LAST was returned
 *    comes back at once as an empty LAST (iris_vb2.c:321-336); CAPTURE STREAMON resets "LAST returned"
 *    (iris_common.c:163);
 *  - vb2: buffers queued before STREAMON reach the driver at STREAMON BEFORE its start_streaming
 *    (vb2_start_streaming: __enqueue_in_driver for the queued list, then start_streaming) - so before iris clears a
 *    pending DRC; QBUF of a buffer the driver owns is EINVAL (counted: a stale index across a CAPTURE reallocation
 *    hits a buffer of the new pool that is queued).
 * What the FIRMWARE does with a pending drain across the CAPTURE STREAMOFF of a resolution change is not in the
 * driver source: the double offers it continuing (default), dropped (fw_drops_drain: DRAIN stays, no LAST ever) and
 * ending with the change's own LAST (combined_last). drc_aborts_drain is a generic dev-decoder driver, not iris.
 */
#ifndef TEST_V4L2_DOUBLE_H
#define TEST_V4L2_DOUBLE_H

#include <stddef.h>
#include <stdint.h>

#define V4D_OUTLEN (1u << 20)   /* every OUTPUT (bitstream) buffer's length */

typedef struct v4d_cfg {
    int      frmsize;            /* 0 stepwise 96x96..8192x8192, 1 a discrete list, 2 no enumeration, 3 continuous 16x16..1920x1088,
                                    4 stepwise fs_min..fs_max step fs_step (below)                                      */
    uint32_t fs_min_w, fs_min_h, fs_max_w, fs_max_h, fs_step_w, fs_step_h;
    int      cap_after_out;      /* ENUM_FMT CAPTURE lists NV12 only once H.264 is set on OUTPUT (else nothing)         */
    int      out_lag;            /* an OUTPUT buffer is dequeueable only that many poll()s after its unit was consumed
                                    (independent queue order: a drain's LAST can come before the OUTPUT buffers)       */
    uint64_t snap_seq;           /* snapshot the OUTPUT buffer queued with that timestamp (v4d_stats.snap)              */
    int      no_drain;           /* VIDIOC_(TRY_)DECODER_CMD refused                                                    */
    int      defer;              /* a picture is released only by the next picture unit or a drain                      */
    uint32_t org_x, org_y;       /* compose rectangle origin in the CAPTURE buffer                                      */
    uint32_t data_offset;        /* CAPTURE plane data_offset                                                           */
    int      no_selection;       /* VIDIOC_G_SELECTION fails                                                            */
    uint64_t short_seq;          /* that unit's picture: bytesused one byte short of the rectangle's rows              */
    uint64_t fatal_seq;          /* once that unit is queued: POLLERR, DQBUF EIO on both queues (one-shot)             */
    uint64_t outerr_seq;         /* that unit's OUTPUT buffer: its DQBUF fails EIO (one-shot; no other error state)    */
    int      hold_until_stop;    /* once the first geometry is known, an OUTPUT unit is consumed only while a STOP is
                                    pending (a decoder slower than the drain timer: every unit, and a resolution change,
                                    is reached during a drain)                                                          */
    int      ev_at_last;         /* a resolution change's SOURCE_CHANGE becomes dequeueable only as its LAST buffer is
                                    dequeued (the event is queued first, dev-decoder.rst "Dynamic Resolution Change"
                                    steps 1-2, but after the client's last DQEVENT: the client sees LAST first)          */
    int      drc_aborts_drain;   /* a GENERIC driver (not iris): the CAPTURE STREAMOFF of a resolution change aborts a
                                    drain in progress ("STREAMOFF aborts the drain"), its sub-state cleared            */
    int      fw_drops_drain;     /* iris, firmware unproven: the drain pending at a resolution change's CAPTURE
                                    STREAMOFF is forgotten by the firmware; DRAIN stays set, no drain LAST ever       */
    int      combined_last;      /* iris, firmware unproven: a resolution change reached while a STOP is pending ends
                                    the drain with the same buffer (firmware LAST and PSC_LAST together); input
                                    resumes at CAPTURE STREAMON (resume_drain, iris_common.c:138-143)                */
    int      last_payload;       /* 1 a pending picture rides on the LAST buffer (drain or resolution change) instead
                                    of its own; 2 the resolution-changing unit's own picture is decoded in the OLD
                                    sequence and rides on its LAST (a device deviation); 3 the same picture as an
                                    ordinary OLD-sequence buffer before an empty LAST; 4 the change's LAST carries a
                                    picture with a foreign timestamp                                                  */
    uint64_t err_seq;            /* that unit's picture comes back ERROR (iris: payload 0, timestamp 0)               */
    int      err_keep_ts;        /* ... keeping the unit's timestamp (a generic driver)                                */
    /* VIDIOC_QUERYCAP driver name; NULL: "v4l2_double" (V4L2-ADMIT-02 is served for "iris_driver" only) */
    const char *driver;
    /* V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY(_ENABLE) (V4L2-ADMIT-02). S_CTRL never writes its struct back (the value is
     * write-only, vidioc-g-ctrl.rst); G_CTRL returns the value held. Range 0..1, default ENABLE 0 / DELAY delay_default.
     * 0 absent (S_CTRL/G_CTRL EINVAL, the shipped iris); 1 conforming, settable while OUTPUT is not streaming (EBUSY
     * after; the decode-order iris module); 2 DELAY's S_CTRL refused (EINVAL), DELAY keeps its default; 3 DELAY = 0
     * accepted but held as 1 (an adjusting driver); 4 as 3, and ENABLE = 0 is refused (a failed withdrawal); 5 S_CTRL
     * accepted but the pair is not readable (G_CTRL EINVAL). A sequence whose SPS has pic_order_cnt_type != 2 is output
     * in display order - modelled as every picture held until later input or a drain - unless ENABLE = 1 and DELAY = 0
     * are held at the OUTPUT STREAMON. */
    int      dec_order;
    int      dec_order_fds;      /* nonzero: dec_order applies to the first that many opened fds, dec_order_late after */
    int      dec_order_late;
    int      dec_order_late_fds; /* nonzero: dec_order_late only for that many fds after the first dec_order_fds, then
                                    dec_order again (one misbehaving instance between conforming ones)                */
    int      delay_default;
    /* VIDIOC_QUERYCTRL of the pair (present when dec_order != 0): 0 as the patched iris creates them (ENABLE boolean,
     * DELAY integer, both 0..1); 1 ENABLE integer; 2 DELAY minimum 1; 3 ENABLE read-only; 4 DELAY disabled;
     * 5 ENABLE maximum 3 */
    int      ctrl_desc;
} v4d_cfg;

typedef struct v4d_stats {
    int      opens, closes;
    int      stops, starts, lasts_emitted, lasts_dequeued, src_events;
    int      src_streamoff_before_last;  /* violations of the resolution-change drain                                  */
    int      pictures, max_out_queued;
    int      out_qbufs;                  /* OUTPUT buffers queued (units that reached the decoder)                     */
    int      start_ebusy, stop_ebusy;    /* DEC_CMD START/STOP refused EBUSY while a drain was incomplete             */
    int      drains_completed;           /* LAST and every pre-STOP OUTPUT buffer dequeued                            */
    int      drc_in_drain;               /* resolution changes reached while a drain was in progress                  */
    int      drains_aborted;             /* drains ended by STREAMOFF before completion                               */
    int      drains_dropped, drains_combined;   /* fw_drops_drain / combined_last applied                             */
    int      start_early;                /* START accepted before the client dequeued the drain's LAST and every
                                            OUTPUT buffer queued before the STOP (iris allows it; the client must not) */
    int      drain_cleared_by_streamon;  /* CAPTURE STREAMON cleared DRAIN+DRAIN_LAST (no START for that drain)      */
    int      immediate_lasts;            /* a CAPTURE buffer handed to the driver while a DRC or drain LAST is pending
                                            and no LAST was returned: back at once as an empty LAST (iris_vb2.c:321-336) */
    int      cap_qbuf_owned;             /* CAPTURE QBUF of a buffer the driver owns: EINVAL                          */
    uint8_t  snap[4096];                 /* the OUTPUT buffer with timestamp cfg.snap_seq                             */
    size_t   snap_len;
    int      ctrl_sets;                  /* accepted S_CTRL of the display-delay controls                              */
    int      ctrl_gets;                  /* G_CTRL of them answered                                                    */
    int      ctrl_while_streaming;       /* S_CTRL of them while OUTPUT streams (refused EBUSY)                        */
    int      ctrl_queries;               /* VIDIOC_QUERYCTRL of them answered                                          */
    int      out_streamons, order_streamons; /* OUTPUT STREAMONs; of those with decode-order output in effect        */
    int      display_order_pics;         /* pictures of a POC type != 2 sequence held in display order                 */
    uint8_t  first_out[4096];            /* the first OUTPUT buffer queued on the latest fd                            */
    size_t   first_out_len;
} v4d_stats;

#include "vtpv_v4l2.h"

void v4d_reset(const v4d_cfg *cfg);     /* close every double fd, zero the stats, take cfg (NULL: defaults) */
const vtpv_v4l2_sys *v4d_sys(void);     /* the double as a vtpv_v4l2 system-call boundary                  */
const v4d_stats *v4d_get_stats(void);
/* reset and install into the vtpv_v4l2 linked with the test (a test that dlopens the plugin installs v4d_sys() with
 * the plugin's own vtpv_v4l2_set_sys instead) */
static inline void v4d_install(const v4d_cfg *cfg) { v4d_reset(cfg); vtpv_v4l2_set_sys(v4d_sys()); }
static inline void v4d_uninstall(void) { vtpv_v4l2_set_sys(NULL); }

uint32_t v4d_hash_lp(const uint8_t *unit, size_t n, int nls);   /* hash of the VCL NALs of a length-prefixed unit */
uint8_t  v4d_luma(uint32_t h, uint32_t x, uint32_t y);
uint8_t  v4d_chroma(uint32_t h, uint32_t cx, uint32_t cy, int cr);
/* the packed NV12 (as surf_packed) the double's picture of hash h has at w x h_px: returns its size */
size_t   v4d_expected(uint32_t h, uint32_t w, uint32_t h_px, uint8_t *out);

#endif /* TEST_V4L2_DOUBLE_H */
