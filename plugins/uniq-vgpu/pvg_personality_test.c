/* L153 U1-A (QMetal QMU-GUEST-PERSONALITY-01, coordinator 2026-12-19): the uniq-vgpu plugin declares the eee1 guest
 * personality to QMetal when it creates a Session, and only for device-id=0xeee1.
 *
 * Oracle (independent of this implementation): QMetal main 4a7520464 include/qmu/qmetal_unified.h:
 *   - qmu_guest_personality {abi_magic QMU_GUEST_PERSONALITY_ABI_MAGIC, abi_version QMU_GUEST_PERSONALITY_ABI_VERSION,
 *     struct_size sizeof(qmu_guest_personality), personality QMU_GUEST_PERSONALITY_EEE1 = 0xeee1, reserved 0};
 *   - qmu_create_extended_with_personality(cfg, cb, port_cb, personality): port_cb NULL = qmu_create_extended; only a
 *     Session created with the EEE1 record is offered the host GL trust list (UQTL);
 *   - the stock personality is never declared (qmu_extended_config cannot say which driver the guest runs).
 *   The plugin's device ids (uniq-vgpu.c header): 0xeeee = Apple's driver (x86, or arm64e with guest-page-shift=14),
 *   device-id=0xeee1 = the uniq-vgpu kext.
 *
 * Production path: the actual uniq-vgpu.c is compiled in (as pvg_log_shared_sink_test.c does).  pvg_qmu_vt_bind (the
 * binder setup and every reload target use) binds real stand-in libraries (stub_a64v_lib.c + stub_personality.c, see
 * that file's scope); pvg_create_qmu_session (the one creation both realize and a reload's re-creation make, through
 * pvg_create_session) runs unchanged on the instance pvg_qvt names.  Boundary doubles, explicit in scope: the stand-in
 * libraries, and recorders put in their bound vtables' legacy creation slots (qmu_create_extended,
 * qmu_create_extended_display_ports; the stand-ins' own are no-ops).  No GPU, guest, Session, libmlapi or qdev-host.
 *   PD-01  eee1, the entry exported: it is called once with the EEE1 record (every field), the plugin's config and
 *          callbacks, port_cb NULL; the legacy entries are not called.
 *   PD-01b eee1 with slot frames: port_cb is the plugin's per-port record.
 *   PD-02  eee1, the entry not exported (an older libmlapi): the binder leaves it NULL and the creation is the legacy
 *          one, unchanged (qmu_create_extended; qmu_create_extended_display_ports with slot frames).
 *   PD-03  0xeeee (4 KiB pages) and the arm64 stock personality (0xeeee, 16 KiB pages), the entry exported: never
 *          declared; the legacy creation.
 *   PD-04  reload: a successor library bound after the predecessor (a second instance) gets the same declaration on
 *          the re-creation; the predecessor is not called again.  A successor without the entry: undeclared.
 * Each library is a separate file (unique SONAME). */
#define _GNU_SOURCE
#include "uniq-vgpu.c"

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    failures += !ok;
}

/* recorders for the legacy creation slots */
static unsigned legacy_calls, ports_calls;
static const void *legacy_cfg, *legacy_cb, *ports_port_cb;
static int legacy_token, ports_token;
static qmu_session *rec_create_extended(const qmu_extended_config *cfg, const qmu_extended_callbacks *cb)
{
    legacy_calls++;
    legacy_cfg = cfg;
    legacy_cb = cb;
    return (qmu_session *)(void *)&legacy_token;
}
static qmu_session *rec_create_ports(const qmu_extended_config *cfg, const qmu_extended_callbacks *cb,
                                     const struct qmu_display_port_callbacks *port_cb)
{
    ports_calls++;
    legacy_cfg = cfg;
    legacy_cb = cb;
    ports_port_cb = port_cb;
    return (qmu_session *)(void *)&ports_token;
}

typedef struct {
    void *h;
    struct pvg_qmu_vt vt;
    unsigned *calls;
    qmu_guest_personality *record;
    const void **cfg, **cb, **port_cb;
} Lib;

static const char *dir;
static bool lib_bind(Lib *l, const char *name)
{
    char *p = g_strdup_printf("%s/%s", dir, name);
    const char *miss = NULL;

    memset(l, 0, sizeof(*l));
    l->h = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!l->h || !pvg_qmu_vt_bind(&l->vt, l->h, LM_ID_BASE, &miss)) {
        printf("FAIL setup: %s: %s %s\n", p, l->h ? "missing" : dlerror(), miss ? miss : "");
        g_free(p);
        return false;
    }
    g_free(p);
    l->calls = dlsym(l->h, "stub_personality_calls");
    l->record = dlsym(l->h, "stub_personality_record");
    l->cfg = dlsym(l->h, "stub_personality_cfg");
    l->cb = dlsym(l->h, "stub_personality_cb");
    l->port_cb = dlsym(l->h, "stub_personality_port_cb");
    l->vt.create_extended = rec_create_extended;      /* the stand-in's own is a no-op */
    l->vt.create_extended_display_ports = rec_create_ports;
    return true;
}

static PvgState st;
static qmu_extended_config cfg;
static qmu_extended_callbacks cbs;
static qmu_display_port_callbacks pcb;

/* one creation as pvg_create_session makes it, on the instance l */
static void *create_on(Lib *l, uint32_t device_id, uint32_t page_shift, bool slot_frames)
{
    struct pvg_create_args a = { &st, &cfg, &cbs, &pcb };

    st.pci_device_id = device_id;
    st.guest_page_shift = page_shift;
    st.slot_frames = slot_frames;
    legacy_calls = ports_calls = 0;
    legacy_cfg = legacy_cb = ports_port_cb = NULL;
    pvg_qvt = &l->vt;
    return pvg_create_qmu_session(&a);
}

static bool record_is_eee1(const qmu_guest_personality *r)
{
    return r->abi_magic == QMU_GUEST_PERSONALITY_ABI_MAGIC && r->abi_version == QMU_GUEST_PERSONALITY_ABI_VERSION &&
           r->struct_size == sizeof(qmu_guest_personality) && r->personality == QMU_GUEST_PERSONALITY_EEE1 &&
           r->personality == 0xeee1u && r->reserved == 0;
}

int main(int argc, char **argv)
{
    Lib a, b, n;
    char what[256];

    if (argc < 2) {
        fprintf(stderr, "usage: %s <fixture dir>\n", argv[0]);
        return 2;
    }
    dir = argv[1];
    if (!lib_bind(&a, "pd_pred.so") || !lib_bind(&b, "pd_succ.so") || !lib_bind(&n, "pd_old.so")) {
        return 1;
    }
    check(a.calls && b.calls && !dlsym(n.h, "qmu_create_extended_with_personality"),
          "fixture: pd_pred/pd_succ export qmu_create_extended_with_personality, pd_old does not");
    cfg.abi_magic = QMU_EXTENDED_CONFIG_ABI_MAGIC;
    cbs.abi_magic = QMU_EXTENDED_CALLBACKS_ABI_MAGIC;

    /* PD-01 */
    void *dev = create_on(&a, 0xeee1, 12, false);
    check(*a.calls == 1 && dev == (void *)a.calls, "PD-01 eee1: qmu_create_extended_with_personality called once, its "
          "Session returned");
    check(record_is_eee1(a.record), "PD-01 eee1: the record is {QMU_GUEST_PERSONALITY_ABI_MAGIC, version 1, "
          "sizeof(qmu_guest_personality), QMU_GUEST_PERSONALITY_EEE1 = 0xeee1, reserved 0}");
    check(*a.cfg == &cfg && *a.cb == &cbs && *a.port_cb == NULL,
          "PD-01 eee1: the plugin's config and callbacks; port_cb NULL without slot frames");
    check(legacy_calls == 0 && ports_calls == 0, "PD-01 eee1: the legacy creation entries are not called");

    /* PD-01b */
    dev = create_on(&a, 0xeee1, 12, true);
    check(*a.calls == 2 && *a.port_cb == &pcb && record_is_eee1(a.record) && legacy_calls == 0 && ports_calls == 0,
          "PD-01b eee1 with slot frames: declared, port_cb = the plugin's per-port record");

    /* PD-02 */
    /* PD-02: pd_old was bound by pvg_qmu_vt_bind above (the bind succeeds without the optional export) */
    dev = create_on(&n, 0xeee1, 12, false);
    check(legacy_calls == 1 && ports_calls == 0 && dev == (void *)&legacy_token && legacy_cfg == &cfg &&
          legacy_cb == &cbs, "PD-02 eee1 without the entry: qmu_create_extended (config and callbacks unchanged)");
    dev = create_on(&n, 0xeee1, 12, true);
    check(ports_calls == 1 && legacy_calls == 0 && ports_port_cb == &pcb && dev == (void *)&ports_token,
          "PD-02 eee1 with slot frames without the entry: qmu_create_extended_display_ports, as before");

    /* PD-03 */
    const struct { uint32_t id, shift; bool slots; const char *name; } stock[] = {
        { 0xeeee, 12, false, "0xeeee (Apple's x86 driver)" },
        { 0xeeee, 12, true, "0xeeee with slot frames" },
        { 0xeeee, 14, false, "the arm64 stock personality (0xeeee, guest-page-shift=14)" },
        { 0x1234, 12, false, "another device id (0x1234)" },
    };
    for (size_t i = 0; i < G_N_ELEMENTS(stock); i++) {
        const unsigned before = *a.calls;
        create_on(&a, stock[i].id, stock[i].shift, stock[i].slots);
        snprintf(what, sizeof(what), "PD-03 %s: never declared (the entry is exported); the legacy creation",
                 stock[i].name);
        check(*a.calls == before && (stock[i].slots ? ports_calls == 1 && legacy_calls == 0
                                                     : legacy_calls == 1 && ports_calls == 0), what);
    }

    /* PD-04 */
    const unsigned pred_before = *a.calls;
    dev = create_on(&b, 0xeee1, 12, false);
    check(*b.calls == 1 && record_is_eee1(b.record) && *b.cfg == &cfg && *b.port_cb == NULL &&
          dev == (void *)b.calls && *a.calls == pred_before && legacy_calls == 0,
          "PD-04 reload: the successor instance's re-creation declares the same EEE1 record; the predecessor is not "
          "called");
    const unsigned succ_before = *b.calls;
    dev = create_on(&n, 0xeee1, 12, false);
    check(legacy_calls == 1 && dev == (void *)&legacy_token && *b.calls == succ_before,
          "PD-04 reload to a successor without the entry: undeclared (the legacy creation)");

    printf("pvg_personality_test: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
