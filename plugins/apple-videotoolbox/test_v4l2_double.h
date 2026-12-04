/*
 * test_v4l2_double.h - a deterministic V4L2 stateful H.264 decoder BOUNDARY DOUBLE for the backend=v4l2 tests
 * (installed through vtpv_v4l2_set_sys). Scope: the V4L2 stateful decoder interface as dev-decoder.rst describes it -
 * formats, frame-size enumeration, buffers on two queues, SOURCE_CHANGE and EOS events, the compose selection, drain
 * (V4L2_DEC_CMD_STOP -> pending pictures -> the LAST buffer, then EPIPE until START), dynamic resolution change (LAST
 * of the old sequence, then SOURCE_CHANGE; CAPTURE reallocated by the client), and fault injection. It does not
 * decode: the "picture" of a unit is a deterministic NV12 pattern of an FNV-1a hash of the unit's VCL NAL bytes
 * (v4d_luma / v4d_chroma), written into the compose rectangle at the configured origin and data_offset; every other
 * byte of the buffer is 0xEE. The coded size comes from the SPS it is given (pic_width/height_in_mbs, frame cropping;
 * profiles without the high-profile fields only). Not evidence of any real decoder, firmware or GPU behaviour.
 */
#ifndef TEST_V4L2_DOUBLE_H
#define TEST_V4L2_DOUBLE_H

#include <stddef.h>
#include <stdint.h>

typedef struct v4d_cfg {
    int      frmsize;            /* 0 stepwise 96x96..8192x8192, 1 a discrete list, 2 no enumeration, 3 continuous 16x16..1920x1088 */
    int      no_drain;           /* VIDIOC_(TRY_)DECODER_CMD refused                                                    */
    int      defer;              /* a picture is released only by the next picture unit or a drain                      */
    uint32_t org_x, org_y;       /* compose rectangle origin in the CAPTURE buffer                                      */
    uint32_t data_offset;        /* CAPTURE plane data_offset                                                           */
    int      no_selection;       /* VIDIOC_G_SELECTION fails                                                            */
    uint64_t short_seq;          /* that unit's picture: bytesused one byte short of the rectangle's rows              */
    uint64_t fatal_seq;          /* once that unit is queued: POLLERR, DQBUF EIO on both queues (one-shot)             */
    uint64_t outerr_seq;         /* that unit's OUTPUT buffer: its DQBUF fails EIO (one-shot; no other error state)    */
    /* V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY(_ENABLE) (V4L2-ADMIT-02): 0 absent (S_CTRL EINVAL, the shipped iris),
     * 1 accepted while OUTPUT is not streaming (EBUSY after; the decode-order iris module), 2 ENABLE accepted but DELAY
     * refused, 3 DELAY internally adjusted to 1, 4 ENABLE internally adjusted to 0, 5 setting DELAY clears ENABLE.
     * S_CTRL never changes its input structure. A sequence whose SPS has pic_order_cnt_type != 2 is output in
     * display order - modelled as every picture held until later input or a drain - unless ENABLE = 1 and DELAY = 0 held
     * at the OUTPUT STREAMON. */
    int      dec_order;
    int      dec_order_fds;      /* nonzero: the controls exist only on the first that many opened fds               */
    int      dec_order_instance; /* nonzero: use this behaviour on fds opened after the device probe                 */
    int      disable_fails_instance; /* 1: refuse ENABLE=0 on instance; 2: accept but leave ENABLE unchanged         */
    int      ctrl_reads_fail_instance; /* G_CTRL fails on instance fds, including withdrawal verification          */
    int      disable_fails_probe;     /* refuse ENABLE=0 on the probe fd after a partial setup                       */
    int      ctrl_reads_fail_probe;   /* probe controls cannot be read; S_CTRL must not be attempted                 */
} v4d_cfg;

typedef struct v4d_stats {
    int      opens, closes;
    int      stops, starts, lasts_emitted, lasts_dequeued, src_events;
    int      src_streamoff_before_last;  /* violations of the resolution-change drain                                  */
    int      pictures, max_out_queued;
    int      ctrl_sets;                  /* accepted S_CTRL of the display-delay controls                              */
    int      ctrl_reads, ctrl_withdraws, ctrl_withdraw_fails, instance_withdraws;
    int      ctrl_while_streaming;       /* S_CTRL of them while OUTPUT streams (refused EBUSY)                        */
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
