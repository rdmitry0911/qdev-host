/* pvg-scaler.h - the scaler executor's listener (D-MIRROR-PANEL-FREEZE block B2, lane L158; apple-virgl design
 * /srv/project/_l156/20261219-L156-ARM64-PARAVIRT-SCALER-DESIGN.md 4.3, 4.6; channel debt D-SC-2).
 *
 * The uvg-scaler device process (block B1) asks the executor to perform a type-2 transform on two IOSurfaceParavirt
 * mapping IDs' surfaces.  Channel USC1: an AF_UNIX SOCK_SEQPACKET listener at the plugin arg scaler-sock=PATH; one
 * record per message, every field little-endian, packed:
 *   request  (client -> executor), 0x1c8 bytes:
 *       u32 magic 'USC1' (0x31435355);  u32 len = 0x1c8;  u64 seq;  u32 src_id;  u32 dst_id;  u8 tsd[0x1b0]
 *   response (executor -> client), 0x14 bytes:
 *       u32 magic 'USC1';  u32 len = 0x14;  u64 seq (the request's);  i32 status (an IOReturn, 0 = done)
 *   hello    (client -> executor), 0x18 bytes, the handshake (uvg-scaler usc_exec.h, the channel's spec):
 *       u32 magic 'USC1';  u32 len = 0x18;  u64 seq = 0;  u32 version = 1;  u32 flags = 0
 * A record's kind is its len, equal to the datagram's size: 0x18 hello, 0x1c8 request.
 * Executor rules (this file):
 *   - the handshake (design 4.3 (3): the device is offered only while transforms can be served): a hello is answered
 *     with its seq and the ready callback's status: 0 READY (the connection then carries requests) or 0xe00002d8
 *     NOT_READY, after which the connection is closed; a hello with a seq other than 0 is a malformed record
 *     (0xe00002c2 with its seq; the ready callback is not asked), version != 1 answers 0xe00002c7 and flags != 0
 *     answers 0xe00002c2, each closing it.  A request before a READY hello on its connection answers 0xe00002c2 and closes
 *     it (a client without the handshake fails closed).  A hello on a READY connection is answered again;
 *   - one connection is served at a time; its requests run one at a time, in their order, and every request
 *     received is answered (one outstanding request per connection, VZ SC-VZ-02; the client never sends a second
 *     before the first's answer, and one it sends anyway waits in the socket);
 *   - a malformed request (datagram size, magic or len) is answered with 0xe00002c2 (its seq when the datagram holds
 *     one, else 0), reported in the device log, and the connection is closed: the stream is no longer USC1;
 *   - the transform itself is the exec callback's (uniq-vgpu.c: the Session's qmu_scaler_execute_v1), and so is its
 *     answer (pvg_scaler_answer, sent inside the callback's custody); the hello's readiness is the ready
 *     callback's (uniq-vgpu.c: a live Session, the export bound, host work admitted).
 * The file has no QMetal or plugin-state dependency, so the native test drives it with a stub executor.
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#ifndef PVG_SCALER_H
#define PVG_SCALER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PVG_SCALER_MAGIC           0x31435355u   /* "USC1" in memory order */
#define PVG_SCALER_TSD_SIZE         0x1b0u
#define PVG_SCALER_REQUEST_SIZE     0x1c8u
#define PVG_SCALER_RESPONSE_SIZE    0x14u
#define PVG_SCALER_OK               0
#define PVG_SCALER_BAD_ARGUMENT     ((int32_t)0xe00002c2u)   /* kIOReturnBadArgument */
#define PVG_SCALER_NOT_READY        ((int32_t)0xe00002d8u)   /* kIOReturnNotReady */

#define PVG_SCALER_UNSUPPORTED     ((int32_t)0xe00002c7u)   /* kIOReturnUnsupported */
#define PVG_SCALER_HELLO_SIZE      0x18u
#define PVG_SCALER_VERSION         1u

/* The answer to the request in execution (rework of audit decision 20261219T135556Z finding 2).  The exec callback
 * sends it, exactly once, with pvg_scaler_answer, at the point where its custody of the request still holds:
 * uniq-vgpu.c answers before it releases the request's root host work and gate slot, so an orderly exit (the stop
 * phase's quiesce waits for that Work, then qdev-host _exits) cannot come between the executor's return and the
 * answer.  The send never waits for the peer (MSG_DONTWAIT): a full or closed socket is an answer error, and the
 * connection is closed.  true: sent.  A second call for the same request sends nothing and returns false. */
typedef struct PvgScalerAnswer PvgScalerAnswer;
bool pvg_scaler_answer(PvgScalerAnswer *a, int32_t status);

/* The transform: src/dst mapping IDs and the 0x1b0-byte processed TSD; answered through `answer` (above).  One that
 * returns without answering is answered 0xe00002d8 by the listener (reported [ERROR]): every request is answered. */
typedef void (*pvg_scaler_exec_fn)(void *opaque, uint32_t src_id, uint32_t dst_id, const uint8_t *tsd,
                                   size_t tsd_size, PvgScalerAnswer *answer);
/* A hello: PVG_SCALER_OK when transforms can be served now, else PVG_SCALER_NOT_READY. */
typedef int32_t (*pvg_scaler_ready_fn)(void *opaque);
/* One device-log line (no trailing newline). */
typedef void (*pvg_scaler_log_fn)(void *opaque, const char *line);

typedef struct PvgScaler PvgScaler;

typedef struct PvgScalerStats {
    uint64_t connections;   /* accepted */
    uint64_t requests;      /* well-formed requests executed */
    uint64_t malformed;     /* malformed records, unusable hellos included (each closed its connection) */
    uint64_t answer_errors; /* answers that could not be sent */
    uint64_t hellos;        /* hellos answered */
    uint64_t not_ready;     /* hellos the ready callback answered other than READY (each closed its connection) */
    uint64_t no_hello;      /* requests before a READY hello (each answered 0xe00002c2, closed its connection) */
    uint64_t unanswered;    /* requests the exec callback returned without answering (answered 0xe00002d8) */
} PvgScalerStats;

/* Bind and listen at `path`, start the listener thread.  A stale socket file at the path (no listener behind it) is
 * replaced; a live listener there is -EADDRINUSE, any other file -EEXIST (left untouched); a path that does not fit
 * sun_path -ENAMETOOLONG.  0 and *out, or -errno. */
int pvg_scaler_start(const char *path, pvg_scaler_exec_fn exec, pvg_scaler_ready_fn ready, pvg_scaler_log_fn log,
                     void *opaque, PvgScaler **out);

/* Stop, bounded by bound_ms: the socket file is removed at once (if it is still the one bound: no new client), and
 * the listener accepts nothing more.  0: the thread ended within the bound (after answering the request in execution,
 * if any), the connection and listener are closed and x is freed.  -ETIMEDOUT: a request was still in execution at
 * the bound; the thread keeps its connection, the exec callback answers that request (pvg_scaler_answer) before it
 * returns, then the thread closes everything and frees x itself (the caller must not use x again either way).  The
 * exec callback's custody of what the request holds is the callback's: stop never interrupts it.  NULL is ignored
 * (0). */
int pvg_scaler_stop(PvgScaler *x, int bound_ms);

void pvg_scaler_stats(PvgScaler *x, PvgScalerStats *out);

#endif /* PVG_SCALER_H */
