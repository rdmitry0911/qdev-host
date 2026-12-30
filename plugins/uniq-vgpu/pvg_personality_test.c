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
 * Each library is a separate file (unique SONAME).
 *
 * MA-01..03 (MAPPER-BRIDGE-FULL-IS-SILENT; QMetal MAPPER-ADMIT-01, qmetal_unified.h qmu_set_mapper_admit): every new
 * Session gets the plugin's answer to "is there a place for this surface?", from the same creation call.  Oracle: 0
 * exactly for a surface that pvg_mapper_publish cannot put into the bridge region that the video process reads.  The
 * region is a real shm object of this test's own name (PVG_MAPPER_BRIDGE_SHM). */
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

typedef int (*AdmitFn)(void *, const qmu_mapper_surface_pub *);

/* does the video process find the surface after the plugin published it? */
static bool video_finds(const pvg_mapper_bridge *v, const qmu_mapper_surface_pub *pub)
{
    static pvg_bridge_resolved r;

    pvg_mapper_publish(NULL, pub);
    return pvg_mapper_bridge_lookup(v, pub->mapping_id, &r) == 0 && r.width == pub->width &&
           r.page_count == pub->page_count && r.gpa_pages[pub->page_count - 1] == pub->gpa_pages[pub->page_count - 1];
}

static void mapper_admission(AdmitFn admit, const char *shm)
{
    static uint64_t pages[12150];
    qmu_mapper_surface_pub pub = { .pixel_format = 0x34323076 /* '420v' */, .width = 1920, .height = 1080,
                                   .plane_count = 2, .page_count = 760, .page_size = 4096, .gpa_pages = pages };
    struct stat sb;
    bool all = true, zero;
    int fd = shm_open(shm, O_CREAT | O_RDWR, 0600);
    uint32_t junk[1024];

    /* what a plugin of the 64-slot layout left behind: its version, and slots at other places */
    for (size_t i = 0; i < G_N_ELEMENTS(junk); i++) junk[i] = 1;
    for (int i = 0; i < 1024; i++) if (pwrite(fd, junk, sizeof(junk), (off_t)i * 4096) < 0) all = false;
    for (size_t i = 0; i < G_N_ELEMENTS(pages); i++) pages[i] = 0x100000000ull + i * 4096;
    for (uint32_t id = 1; id <= 100; id++) {
        pub.mapping_id = id;
        all = all && admit(NULL, &pub);
        pvg_mapper_publish(NULL, &pub);
    }
    const pvg_mapper_bridge *v = mmap(NULL, pvg_mapper_bridge_bytes(), PROT_READ, MAP_SHARED, fd, 0);
    zero = v != MAP_FAILED && pvg_mapper_bridge_valid(v);
    for (uint32_t id = 1; zero && id <= 100; id++) zero = pvg_bridge_find(v, id) == (int)id;
    check(all && zero, "MA-01 100 surfaces at a time: each is admitted and the video process finds each");
    for (uint32_t id = 101; zero && id < 200; id++) zero = pvg_bridge_find(v, id) == -1;
    check(zero && fstat(fd, &sb) == 0 && (uint64_t)sb.st_blocks * 512 < 100ull * 16384 + 1048576,
          "MA-01 the old region's content is gone, and memory is used only for the slots in use");

    pub.mapping_id = 7000;
    check(admit(NULL, &pub) && video_finds(v, &pub), "MA-02 number 7000: admitted and found");
    pub.mapping_id = 7001;
    pub.width = 7680;
    pub.height = 4320;
    pub.page_count = 12150;
    check(!admit(NULL, &pub) && !video_finds(v, &pub), "MA-02 7680x4320 '420v': not admitted, and indeed not found");
    pub.pixel_format = 0x42475241;   /* BGRA: only the GPU uses it, the video process never writes into it */
    check(admit(NULL, &pub), "MA-02 the same size in BGRA: admitted");
    check(!admit(NULL, NULL), "MA-02 no record: not admitted");
    if (v != MAP_FAILED) munmap((void *)v, pvg_mapper_bridge_bytes());
    close(fd);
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
    char shm[64];
    snprintf(shm, sizeof(shm), "/pvg-personality-test-%d", (int)getpid());
    setenv("PVG_MAPPER_BRIDGE_SHM", shm, 1);
    if (!lib_bind(&a, "pd_pred.so") || !lib_bind(&b, "pd_succ.so") || !lib_bind(&n, "pd_old.so")) {
        return 1;
    }
    check(a.calls && b.calls && !dlsym(n.h, "qmu_create_extended_with_personality"),
          "fixture: pd_pred/pd_succ export qmu_create_extended_with_personality, pd_old does not");
    cfg.abi_magic = QMU_EXTENDED_CONFIG_ABI_MAGIC;
    cbs.abi_magic = QMU_EXTENDED_CALLBACKS_ABI_MAGIC;

    /* PD-01 */
    AdmitFn *a_admit = dlsym(a.h, "stub_mapper_admit");
    void **a_admit_session = dlsym(a.h, "stub_mapper_admit_session");
    void *dev = create_on(&a, 0xeee1, 12, false);
    check(*a_admit && *a_admit_session == dev, "MA-03 the new Session gets the plugin's mapper admission");
    if (*a_admit) mapper_admission(*a_admit, shm);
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
    AdmitFn *b_admit = dlsym(b.h, "stub_mapper_admit");
    dev = create_on(&b, 0xeee1, 12, false);
    check(*b_admit && *b_admit == *a_admit, "MA-03 reload: the successor's Session gets it too");
    check(*b.calls == 1 && record_is_eee1(b.record) && *b.cfg == &cfg && *b.port_cb == NULL &&
          dev == (void *)b.calls && *a.calls == pred_before && legacy_calls == 0,
          "PD-04 reload: the successor instance's re-creation declares the same EEE1 record; the predecessor is not "
          "called");
    const unsigned succ_before = *b.calls;
    dev = create_on(&n, 0xeee1, 12, false);
    check(legacy_calls == 1 && dev == (void *)&legacy_token && *b.calls == succ_before,
          "PD-04 reload to a successor without the entry: undeclared (the legacy creation)");

    *a_admit = NULL;
    create_on(&a, 0xeeee, 14, false);
    check(*a_admit != NULL, "MA-03 the arm64 stock personality, through the legacy creation: gets it too");
    shm_unlink(shm);
    printf("pvg_personality_test: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
