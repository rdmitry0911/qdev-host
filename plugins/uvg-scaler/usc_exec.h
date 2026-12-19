/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * usc_exec.h - the uvg-scaler device's client of the scaler executor (design §4.3, §4.6: channel debt D-SC-2).
 *
 * The executor (block B2: QMetal qmu_scaler_*, reached through the uniq-vgpu plugin's `scaler-sock=` listener)
 * performs a type-2 transform on the paravirt mapping IDs' surfaces.  This client is production code; the native
 * tests drive it against a boundary double that is only the socket peer (never GPU or E2E evidence).
 *
 * Channel USC1: an AF_UNIX SOCK_SEQPACKET connection to the executor's listener; one record per message, every
 * field little-endian, packed:
 *   request  (client -> executor), 0x1c8 bytes:
 *       u32 magic 'USC1' (0x31435355);  u32 len = 0x1c8;  u64 seq;  u32 src_id;  u32 dst_id;  u8 tsd[0x1b0]
 *   response (executor -> client), 0x14 bytes:
 *       u32 magic 'USC1';  u32 len = 0x14;  u64 seq (the request's);  i32 status (an IOReturn, 0 = done)
 * Rules:
 *   - seq starts at 1 on every connection and increases by 1 per request sent;
 *   - at most ONE request is outstanding per connection (VZ SC-VZ-02: one transform at a time); the executor runs
 *     requests in their order and answers every one it received, also one the client has stopped waiting for;
 *   - the client waits at most the answer bound (USC_EXEC_ANSWER_MS, design T_ans) per request: no answer in time
 *     -> 0xe00002d6 to the guest, and the request stays outstanding: the next request first drains its answer
 *     (within its own bound; an answer still missing -> 0xe00002d6 again, nothing more is sent);
 *   - a closed connection, a refused connect or a malformed record (magic, len, or a seq other than the
 *     outstanding one) -> 0xe00002d8 to the guest; the connection is closed and the next request makes one
 *     non-blocking connect attempt.  No device reset follows (design §4.3 (4)).
 *   - the tsd is the processed TSD (usc_prepare_transform): the guest-local fields are zeroed; the executor never
 *     interprets the guest surface IDs, async references or shared-event ports (SC-WIRE-T2d).
 */
#ifndef USC_EXEC_H
#define USC_EXEC_H

#include <stdint.h>

#include "usc_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

#define USC_EXEC_MAGIC      0x31435355u   /* "USC1" in memory order */
#define USC_EXEC_ANSWER_MS  250           /* T_ans (design §4.3 (b)) */

#pragma pack(push, 1)
typedef struct usc_exec_req {
    uint32_t magic;
    uint32_t len;
    uint64_t seq;
    uint32_t src_id;
    uint32_t dst_id;
    uint8_t  tsd[USC_TSD_LEN];
} usc_exec_req;
typedef struct usc_exec_rsp {
    uint32_t magic;
    uint32_t len;
    uint64_t seq;
    int32_t  status;
} usc_exec_rsp;
#pragma pack(pop)
_Static_assert(sizeof(usc_exec_req) == 0x1c8, "USC1 request record is 0x1c8 bytes");
_Static_assert(sizeof(usc_exec_rsp) == 0x14, "USC1 response record is 0x14 bytes");

typedef struct usc_exec {
    char     path[108];      /* sun_path of the executor's listener */
    int      fd;             /* -1: not connected */
    uint64_t next_seq;       /* the seq of the next request on this connection */
    uint64_t outstanding;    /* the seq of an unanswered request the client stopped waiting for (0: none) */
    /* counters (backend report / tests) */
    uint64_t sent, answered, timeouts, not_ready, protocol_errors, disconnects, connects, drained;
} usc_exec;

/* 0, or -EINVAL for an empty path or one longer than sun_path. */
int usc_exec_init(usc_exec *x, const char *path);

/* Connect, retrying until wait_ms elapsed (0: one attempt).  0, or -errno of the last attempt. */
int usc_exec_connect(usc_exec *x, int wait_ms);

/* Is a connection open? */
int usc_exec_connected(const usc_exec *x);

/* One transform: the request record from t, the answer status.  Bounded by answer_ms (USC_EXEC_ANSWER_MS in the
 * device).  Never blocks longer; never sends while another request is outstanding. */
uint32_t usc_exec_call(usc_exec *x, const usc_transform *t, int answer_ms);

void usc_exec_close(usc_exec *x);

#ifdef __cplusplus
}
#endif

#endif /* USC_EXEC_H */
