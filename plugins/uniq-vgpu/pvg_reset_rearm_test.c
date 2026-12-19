/* pvg_reset_rearm_test - D-QDEV-RESET-FAILED-REARM: pvg_reset after a QMetal device reset that fails.
 *
 * Item spec: /srv/project/_l162/D-QDEV-RESET-FAILED-REARM.md (lane L162, from the QMetal R3 r3 audit
 * AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261219T182449Z).  The contract under test, for VFU_RESET_DEVICE and
 * VFU_RESET_PCI_FLR when qmu_session_reset_for_device_reset returns a failure other than QMU_NOT_SUPPORTED:
 *   - the reset is refused to its caller: pvg_reset returns -1 with errno EIO.  libvfio-user (third_party, the pinned
 *     copy) answers VFIO_USER_DEVICE_RESET with that errno (libvfio-user.c device_reset 912-922, handle_request
 *     1387-1389 and 1411-1416) and fails an FLR's config-space write with it (pci_caps.c 329-336); QEMU's vfio-user
 *     client (v10.1.2 and the local 10.2.50 tree, the same code) prints "reset reply error" and goes on with
 *     vfio_pci_post_reset (hw/vfio-user/device.c 72-74, pci.c vfio_user_pci_reset), or reports the failed config write
 *     and goes on (hw/vfio/pci.c vfio_pci_write_config): no abort, retry or wedge;
 *   - the firmware PCI identity is not re-armed (config space keeps the device ids);
 *   - guest MMIO stays refused (pvg_mmio_admit: reads all-ones, writes dropped, the Session's MMIO entries not called);
 *   - one terminal "[reset][ERROR] DEVICE_RESET_LIFECYCLE ... phase=device_unavailable" line per refused reset;
 *   - a further reset of the same device is refused the same way, without calling the Session's reset again.
 * Reference (spec section 3): -[PGDevice reset] cannot fail (host decompile ParavirtualizedGraphics-host-lc.c
 * 50724-50743); the closest reference terminal is a refusal to the caller with nothing served (25G83 -[_PGDevice
 * willResume...] 0x22c75ba18, "Host device fails to provide requested capabilities.").
 * Cases R-1 device reset, R-2 FLR, R-3 a repeated reset, R-4 no reset entry point, R-5 a stopped device.
 * Controls: P-1 QMU_OK (re-armed, MMIO admitted, no terminal line); P-2 QMU_NOT_SUPPORTED, the native_eeee_source
 * hold (today's behaviour: re-armed with the "reset unqualified" line); P-3 the recovery by a successor Session.
 *
 * Doubles (their scope): the libmlapi entries of a test vtable (pvg_qvt): the device reset, mmio_read/mmio_write and
 * host-work acquire/invoke/release.  libvfio-user is the real library: one context with a PCI config space, never
 * attached (its socket is in the given directory; vfu_destroy_ctx removes it).  No GPU, Session, guest or QEMU.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "uniq-vgpu.c"

static unsigned rr_checks, rr_failures;
static void rr_check(bool ok, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void rr_check(bool ok, const char *fmt, ...)
{
    va_list ap;

    rr_checks++;
    if (!ok) rr_failures++;
    printf("%s ", ok ? "PASS" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

/* ---- the libmlapi doubles ---- */
static qmu_status stub_status;
static unsigned stub_resets, stub_reads, stub_writes, stub_acquires, stub_releases;
static int work_token, session_token;
static qmu_status stub_reset(qmu_session *d)
{
    (void)d;
    stub_resets++;
    return stub_status;
}
static uint64_t stub_mmio_read(qmu_session *d, uint32_t off, unsigned size)
{
    (void)d; (void)size;
    stub_reads++;
    return 0x5a5a0000u | off;
}
static void stub_mmio_write(qmu_session *d, uint32_t off, uint64_t v, unsigned size)
{
    (void)d; (void)off; (void)v; (void)size;
    stub_writes++;
}
static qmu_session_work *stub_acquire(qmu_session *d)
{
    (void)d;
    stub_acquires++;
    return (qmu_session_work *)(void *)&work_token;
}
static void stub_invoke(qmu_session_work *w, void (*fn)(void *), void *opaque)
{
    (void)w;
    fn(opaque);
}
static void stub_release(qmu_session_work *w)
{
    (void)w;
    stub_releases++;
}

static struct pvg_qmu_vt vt;
static vfu_ctx_t *ctx;

enum { FW_VID = 0x106b, FW_DID = 0xeeee, DEV_VID = 0x106b, DEV_DID = 0xeee1 };
enum { PROBE_REG = 0x1004 };   /* any register but the IOSFC ones (pvg_mmio_write_call's present commands) */

/* A device that booted once: its firmware identity is configured and was ended by the guest's first BAR0 access, so
 * config space shows the device ids and fw_identity_armed is false (spec R-1's precondition). */
static PvgState *fresh(qmu_status status)
{
    PvgState *s = g_new0(PvgState, 1);

    pthread_mutex_init(&s->irq_lock, NULL);
    pthread_mutex_init(&s->backing_lock, NULL);
    pthread_mutex_init(&s->present_lock, NULL);
    pthread_mutex_init(&s->log_lock, NULL);
    pthread_cond_init(&s->log_cond, NULL);
    s->log_started = true;   /* the device log queue keeps the lines (no log thread drains it here) */
    s->qmu_dev = (qmu_session *)(void *)&session_token;
    s->vfu = ctx;
    s->fw_identity = true;
    s->fw_vendor_id = FW_VID;
    s->fw_device_id = FW_DID;
    s->pci_vendor_id = DEV_VID;
    s->pci_device_id = DEV_DID;
    s->fw_identity_armed = false;
    pvg_apply_pci_ids(s, ctx);
    stub_status = status;
    stub_resets = stub_reads = stub_writes = stub_acquires = stub_releases = 0;
    return s;
}

static unsigned log_count(PvgState *s, const char *needle)
{
    unsigned n = 0;

    pthread_mutex_lock(&s->log_lock);
    for (PvgLogEntry *e = s->log_head; e; e = e->next) n += strstr(e->text, needle) != NULL;
    pthread_mutex_unlock(&s->log_lock);
    return n;
}

typedef struct {
    int rc, err;
    bool armed;
    uint16_t vid, did;
    uint32_t value;
    unsigned reads, writes, resets, unavailable;
} Outcome;

/* pvg_reset(TYPE), then one guest MMIO read and write as the guest's next boot would make them */
static Outcome reset_then_mmio(PvgState *s, vfu_reset_type_t type)
{
    vfu_pci_config_space_t *cs = vfu_pci_get_config_space(ctx);
    Outcome o = { 0 };
    unsigned r0, w0;

    errno = 0;
    o.rc = pvg_reset(s, type);
    o.err = errno;
    o.armed = s->fw_identity_armed;
    o.vid = cs->hdr.id.vid;
    o.did = cs->hdr.id.did;
    r0 = stub_reads;
    w0 = stub_writes;
    o.value = pvg_mmio_read(s, PROBE_REG);
    pvg_mmio_write(s, PROBE_REG, 1);
    o.reads = stub_reads - r0;
    o.writes = stub_writes - w0;
    o.resets = stub_resets;
    o.unavailable = log_count(s, "phase=device_unavailable");
    return o;
}

/* R-1 / R-2: a failed QMetal reset on a device reset or an FLR */
static void refused(const char *id, vfu_reset_type_t type, const char *what)
{
    PvgState *s = fresh(QMU_ERROR);
    Outcome o = reset_then_mmio(s, type);

    rr_check(o.resets == 1, "%s %s, QMU_ERROR: the Session's reset was called once (got %u)", id, what, o.resets);
    rr_check(o.rc == -1 && o.err == EIO, "%s %s, QMU_ERROR: refused to the reset caller, -1 errno EIO (got %d errno %d)",
             id, what, o.rc, o.err);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID,
             "%s %s, QMU_ERROR: the firmware identity is not re-armed (armed=%d, config space %04x:%04x)", id, what,
             o.armed, o.vid, o.did);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0,
             "%s %s, QMU_ERROR: guest MMIO refused (read 0x%08x, Session mmio_read %u / mmio_write %u calls)", id, what,
             o.value, o.reads, o.writes);
    rr_check(o.unavailable == 1, "%s %s, QMU_ERROR: one phase=device_unavailable line (got %u)", id, what,
             o.unavailable);
}

/* R-3: a further reset of the device the failed reset left unavailable */
static void refused_again(void)
{
    PvgState *s = fresh(QMU_ERROR);
    Outcome first = reset_then_mmio(s, VFU_RESET_DEVICE);
    Outcome o = reset_then_mmio(s, VFU_RESET_DEVICE);

    rr_check(first.rc == -1 && o.rc == -1 && o.err == EIO,
             "R-3 a second device reset: refused again, -1 errno EIO (got %d, then %d errno %d)", first.rc, o.rc, o.err);
    rr_check(o.resets == 1, "R-3 the Session's reset is not called again on the unavailable device (calls %u)",
             o.resets);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID,
             "R-3 still not re-armed (armed=%d, config space %04x:%04x)", o.armed, o.vid, o.did);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0,
             "R-3 guest MMIO still refused (read 0x%08x, Session mmio_read %u / mmio_write %u calls)", o.value, o.reads,
             o.writes);
    rr_check(o.unavailable == 2, "R-3 a phase=device_unavailable line for each refused reset (got %u)", o.unavailable);
}

/* R-4: a libmlapi without qmu_session_reset_for_device_reset (the PGDevice reset cannot be applied: the old epoch
 * stays and the guest's next boot stalls at its first host wait) - refused like a failed reset */
static void refused_no_entry(void)
{
    PvgState *s = fresh(QMU_OK);
    Outcome o;

    vt.session_reset_for_device_reset = NULL;
    o = reset_then_mmio(s, VFU_RESET_DEVICE);
    vt.session_reset_for_device_reset = stub_reset;
    rr_check(o.rc == -1 && o.err == EIO, "R-4 no reset entry point: refused, -1 errno EIO (got %d errno %d)", o.rc,
             o.err);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID,
             "R-4 no reset entry point: not re-armed (armed=%d, config space %04x:%04x)", o.armed, o.vid, o.did);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0 && o.unavailable == 1,
             "R-4 no reset entry point: guest MMIO refused (read 0x%08x, %u/%u calls), one phase=device_unavailable "
             "line (%u)", o.value, o.reads, o.writes, o.unavailable);
}

/* R-5: a reset of a device after its stop phase (the client connection was lost and a new client connected: "a new
 * client gets a dead device") - refused, no Session call, no re-arm */
static void refused_stopped(void)
{
    PvgState *s = fresh(QMU_OK);
    Outcome o;

    s->retired = true;
    o = reset_then_mmio(s, VFU_RESET_DEVICE);
    rr_check(o.rc == -1 && o.err == EIO && o.resets == 0,
             "R-5 stopped device: refused, -1 errno EIO, no Session reset call (got %d errno %d, %u calls)", o.rc,
             o.err, o.resets);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID,
             "R-5 stopped device: not re-armed (armed=%d, config space %04x:%04x)", o.armed, o.vid, o.did);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0 && o.unavailable == 1,
             "R-5 stopped device: guest MMIO refused (read 0x%08x, %u/%u calls), one phase=device_unavailable line "
             "(%u)", o.value, o.reads, o.writes, o.unavailable);
}

/* P-3: the recovery - a successor Session (pvg_create_session's install step, pvg_session_installed) makes the
 * device a refused reset left unavailable serve again; the guest's next reset, served by it, re-arms the identity */
static void successor(void)
{
    static int successor_token;
    PvgState *s = fresh(QMU_ERROR);
    Outcome refusedo = reset_then_mmio(s, VFU_RESET_DEVICE);
    Outcome o;
    uint32_t value;
    unsigned r0;

    s->qmu_dev = (qmu_session *)(void *)&successor_token;
    pvg_session_installed(s);
    r0 = stub_reads;
    value = pvg_mmio_read(s, PROBE_REG);
    rr_check(refusedo.rc == -1 && value == (0x5a5a0000u | PROBE_REG) && stub_reads - r0 == 1 &&
                 log_count(s, "phase=device_available") == 1,
             "P-3 a successor Session after a refused reset: guest MMIO admitted (read 0x%08x, %u calls), one "
             "phase=device_available line (%u)", value, stub_reads - r0, log_count(s, "phase=device_available"));
    stub_status = QMU_OK;
    o = reset_then_mmio(s, VFU_RESET_DEVICE);
    rr_check(o.rc == 0 && o.resets == 2 && o.armed && o.vid == FW_VID && o.did == FW_DID && o.unavailable == 1,
             "P-3 the next reset, served: 0 (got %d), Session reset calls %u, re-armed (armed=%d, %04x:%04x), no "
             "further phase=device_unavailable line (%u in all)", o.rc, o.resets, o.armed, o.vid, o.did,
             o.unavailable);
    pvg_session_installed(s);
    rr_check(log_count(s, "phase=device_available") == 1,
             "P-3 a Session install on an available device logs nothing (phase=device_available lines %u)",
             log_count(s, "phase=device_available"));
}

/* P-1 / P-2: a reset that succeeds, and the native_eeee_source hold */
static void served(const char *id, qmu_status status, const char *what, const char *line)
{
    PvgState *s = fresh(status);
    Outcome o = reset_then_mmio(s, VFU_RESET_DEVICE);

    rr_check(o.rc == 0, "%s %s: pvg_reset returns 0 (got %d)", id, what, o.rc);
    rr_check(o.armed && o.vid == FW_VID && o.did == FW_DID,
             "%s %s: the firmware identity is re-armed (armed=%d, config space %04x:%04x)", id, what, o.armed, o.vid,
             o.did);
    rr_check(o.value == (0x5a5a0000u | PROBE_REG) && o.reads == 1 && o.writes == 1,
             "%s %s: guest MMIO admitted (read 0x%08x, Session mmio_read %u / mmio_write %u calls)", id, what, o.value,
             o.reads, o.writes);
    rr_check(o.unavailable == 0 && log_count(s, line) == 1,
             "%s %s: no phase=device_unavailable line (%u), the line '%s' (%u)", id, what, o.unavailable, line,
             log_count(s, line));
}

int main(int argc, char **argv)
{
    char path[PATH_MAX];

    if (argc < 2) {
        fprintf(stderr, "usage: %s <scratch dir (the vfio-user context's socket)>\n", argv[0]);
        return 2;
    }
    snprintf(path, sizeof path, "%s/reset-rearm-%d.sock", argv[1], (int)getpid());
    ctx = vfu_create_ctx(VFU_TRANS_SOCK, path, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx || vfu_pci_init(ctx, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0) {
        printf("FAIL setup: a libvfio-user context at %s: %s\n", path, strerror(errno));
        return 2;
    }
    vt.session_reset_for_device_reset = stub_reset;
    vt.mmio_read = stub_mmio_read;
    vt.mmio_write = stub_mmio_write;
    vt.session_acquire_host_work = stub_acquire;
    vt.session_invoke_host_work = stub_invoke;
    vt.session_release_host_work = stub_release;
    pvg_qvt = &vt;

    refused("R-1", VFU_RESET_DEVICE, "device reset");
    refused("R-2", VFU_RESET_PCI_FLR, "FLR");
    refused_again();
    refused_no_entry();
    refused_stopped();
    successor();
    served("P-1", QMU_OK, "QMU_OK", "phase=qmu_reset_complete");
    served("P-2", QMU_NOT_SUPPORTED, "QMU_NOT_SUPPORTED (native_eeee_source hold)",
           "(native_eeee_source session: reset unqualified)");
    rr_check(stub_acquires == stub_releases, "host work: every acquired root released (%u acquired, %u released)",
             stub_acquires, stub_releases);

    vfu_destroy_ctx(ctx);   /* removes its socket */
    printf("pvg_reset_rearm_test: %u checks, %u failed\n", rr_checks, rr_failures);
    return rr_failures ? 1 : 0;
}
