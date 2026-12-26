/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_usc_wire: reference-contract tests of the uvg-scaler wire layer (production usc_wire.c), no virtqueue, no
 * libvfio-user, no executor.
 *
 * Oracles (independent of the encoder's own constants):
 *   - the decision order and outcomes: S5 VirtualMachine.arm64e 25C56 FUN_1001c7998 (catalog SC-VIO-04/05,
 *     SC-WIRE-T1/T1b/T2), local decompile /srv/project/_l156/ghidra/host_xpc_VirtualMachine_25C56_arm64e/functions/
 *     0x1001c7998_FUN_1001c7998.c;
 *   - type-1 size rule: S3 AppleM2ScalerCSC 26.3 IOSurfaceAcceleratorClient::user_get_capabilities 0xd060c
 *     (*size == 0x288, else 0xe00002c2) reached through S4 ProcessGuestData 0x1a08bce80 selector 0xb;
 *   - the type-2 zeroing byte map: S4 _IOSurfaceAcceleratorParavirtProcessGuestData 0x1a08bce80 (catalog
 *     SC-WIRE-T2c);
 *   - the caps layout: the L156 TSV (SC-CAPS-02, S1 handleGuestToHostQueueEvents 0x7978), read at run time from
 *     scaler-caps-0x288-map.tsv (the L156 TSV sha256 64b7e754...6788 with each line's trailing tab removed:
 *     sed 's/\t$//', sha256 314ae1dc...90e9), decoded by its offsets and widths;
 *   - the advertised values: design §4.5 (policy H-CAPS), stated below by KEY NAME, not by offset.
 * Cases marked [ours] are the design's stated choices where the reference has no answer (holds named).
 *
 * Usage: test_usc_wire [TSV]   (default: scaler-caps-0x288-map.tsv next to the sources)
 */
#define _GNU_SOURCE
#include "usc_wire.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("%s: ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
    checks++;
    failures += !ok;
}

/* ---- a flat guest RAM for the map callback ---- */
#define RAM_BASE 0x40000000ull
#define RAM_LEN  0x10000ull
static uint8_t ram[RAM_LEN];
static void *flat_map(void *ctx, uint64_t gpa, uint64_t len)
{
    (void)ctx;
    if (!len || gpa < RAM_BASE || gpa + len < gpa || gpa + len > RAM_BASE + RAM_LEN) return NULL;
    return ram + (gpa - RAM_BASE);
}

/* ---- the TSV oracle ---- */
typedef struct row { char key[96]; int comm; int width; /* 1, 4, 8 (f64) */ } row;
static row rows[256];
static int nrows;

static int load_tsv(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[512];
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        char *tok[5] = {0};
        int n = 0;
        if (line[0] == '#' || !strncmp(line, "key\t", 4)) continue;
        line[strcspn(line, "\r\n")] = 0;
        for (char *p = line, *s; n < 5; n++) {
            tok[n] = p;
            s = strchr(p, '\t');
            if (!s) { n++; break; }
            *s = 0;
            p = s + 1;
        }
        if (n < 4 || !tok[2] || !*tok[2]) continue;            /* hard-coded keys carry no comm offset */
        if (nrows >= (int)(sizeof rows / sizeof rows[0])) break;
        snprintf(rows[nrows].key, sizeof rows[nrows].key, "%s", tok[0]);
        rows[nrows].comm = (int)strtol(tok[2], NULL, 0);
        rows[nrows].width = !strcmp(tok[3], "u8") ? 1 : !strcmp(tok[3], "u32") ? 4 : !strcmp(tok[3], "f64") ? 8 : 0;
        nrows++;
    }
    fclose(f);
    return nrows;
}

/* The values design §4.5 declares (H-CAPS policy: advertise only what the executor implements), by key.  Every
 * other key with a comm offset is declared 0. */
static const struct { const char *key; uint64_t v; } declared[] = {
    /* H-CAPS: ScalerVersion = 0 until a real host chip's value is chosen (no consumer found in S4/S6) */
    { "IOSurfaceAcceleratorScalerVersion", 0 },
    /* BGRA8 only (H-FMT) */
    { "IOSurfaceAcceleratorFormatInARGB8888", 1 },
    { "IOSurfaceAcceleratorFormatOutARGB8888", 1 },
    { "IOSurfaceAcceleratorCapabilitiesMinSourceWidth", 16 },
    { "IOSurfaceAcceleratorCapabilitiesMinSourceHeight", 16 },
    { "IOSurfaceAcceleratorCapabilitiesMinAseSourceWidth", 16 },
    { "IOSurfaceAcceleratorCapabilitiesMinAseSourceHeight", 16 },
    { "IOSurfaceAcceleratorCapabilitiesMaxSourceWidth", 16384 },
    { "IOSurfaceAcceleratorCapabilitiesMaxSourceHeight", 16384 },
    { "IOSurfaceAcceleratorCapabilitiesMinDestWidth", 4 },
    { "IOSurfaceAcceleratorCapabilitiesMinDestHeight", 4 },
    { "IOSurfaceAcceleratorCapabilitiesMaxDestWidth", 8192 },
    { "IOSurfaceAcceleratorCapabilitiesMaxDestHeight", 8192 },
    /* integer factors, as the real-chip table S3 __ZL23scalerPropertiesExtents @0x338c8 encodes them (its first
     * seven entries: 4/4/4/4); the executor's tested range 0.25..4 (design §6.3) */
    { "IOSurfaceAcceleratorCapabilitiesMaxHUpscale", 4 },
    { "IOSurfaceAcceleratorCapabilitiesMaxHDownscale", 4 },
    { "IOSurfaceAcceleratorCapabilitiesMaxVUpscale", 4 },
    { "IOSurfaceAcceleratorCapabilitiesMaxVDownscale", 4 },
};

static uint64_t declared_value(const char *key)
{
    for (size_t i = 0; i < sizeof declared / sizeof declared[0]; i++)
        if (!strcmp(declared[i].key, key)) return declared[i].v;
    return 0;
}

static uint64_t blob_get(const uint8_t *b, const row *r)
{
    uint64_t v = 0;
    memcpy(&v, b + r->comm, (size_t)r->width);   /* LE host */
    return v;
}

static const row *find_row(const char *key)
{
    for (int i = 0; i < nrows; i++)
        if (!strcmp(rows[i].key, key)) return &rows[i];
    return NULL;
}

static void test_caps(const char *tsv)
{
    uint8_t blob[USC_CAPS_LEN], blob2[USC_CAPS_LEN];
    uint8_t expect_nz[USC_CAPS_LEN] = {0};   /* bytes some key declares non-zero */
    bool all_ok = true, nz_ok = true, conflict = false;
    int n = load_tsv(tsv);

    check(n >= 120, "T-CAPS-0: TSV oracle %s loaded (%d keys with a comm offset)", tsv, n);
    if (n <= 0) return;
    memset(blob, 0xa5, sizeof blob);
    usc_caps_encode(blob);
    memset(blob2, 0x5a, sizeof blob2);
    usc_caps_encode(blob2);
    check(!memcmp(blob, blob2, sizeof blob), "T-CAPS-0: the encoder writes every one of the 0x288 bytes (independent of the buffer's prior contents)");

    for (int i = 0; i < nrows; i++) {
        const row *r = &rows[i];
        uint64_t want = declared_value(r->key), got;
        if (r->width == 0 || r->comm < 0 || r->comm + r->width > (int)USC_CAPS_LEN) {
            check(false, "T-CAPS-1: TSV row %s has a usable width/offset", r->key);
            continue;
        }
        got = blob_get(blob, r);
        if (got != want) {
            all_ok = false;
            printf("  key %s comm 0x%x width %d: got %#llx want %#llx\n", r->key, r->comm, r->width,
                   (unsigned long long)got, (unsigned long long)want);
        }
        if (want) for (int k = 0; k < r->width; k++) expect_nz[r->comm + k] = 1;
        /* keys that share an offset (In/Out formats, Min W/H) must be declared alike */
        for (int j = 0; j < i; j++)
            if (rows[j].comm == r->comm && rows[j].width == r->width && declared_value(rows[j].key) != want) {
                conflict = true;
                printf("  declared %s and %s share comm 0x%x with different values\n", rows[j].key, r->key, r->comm);
            }
    }
    check(all_ok, "T-CAPS-1: every TSV key decodes (TSV offset/width) to the value design §4.5 declares");
    check(!conflict, "T-CAPS-1: the declared table is consistent for keys that share an offset");
    for (unsigned k = 0; k < USC_CAPS_LEN; k++)
        if (!expect_nz[k] && blob[k]) { nz_ok = false; printf("  byte 0x%x = %#x, not covered by a declared key\n", k, blob[k]); }
    check(nz_ok, "T-CAPS-1: every byte no declared key covers is 0 (comm+0 SOC id included)");

    /* T-CAPS-2: values that must override QuartzCore's defaults are >= 1 and cover a 4K / 5K mirror */
    {
        const char *must[] = { "IOSurfaceAcceleratorCapabilitiesMinSourceWidth", "IOSurfaceAcceleratorCapabilitiesMaxSourceWidth",
                               "IOSurfaceAcceleratorCapabilitiesMaxSourceHeight", "IOSurfaceAcceleratorCapabilitiesMinDestWidth",
                               "IOSurfaceAcceleratorCapabilitiesMaxDestWidth", "IOSurfaceAcceleratorCapabilitiesMaxDestHeight",
                               "IOSurfaceAcceleratorCapabilitiesMaxHUpscale", "IOSurfaceAcceleratorCapabilitiesMaxHDownscale",
                               "IOSurfaceAcceleratorCapabilitiesMaxVUpscale", "IOSurfaceAcceleratorCapabilitiesMaxVDownscale" };
        bool ok = true;
        for (size_t i = 0; i < sizeof must / sizeof must[0]; i++) {
            const row *r = find_row(must[i]);
            if (!r || blob_get(blob, r) < 1) { ok = false; printf("  %s < 1 or missing\n", must[i]); }
        }
        check(ok, "T-CAPS-2: Min/Max source/dest and the scale limits are >= 1 (QuartzCore SC-CAPS-03 keeps its default below 1)");
        const row *mw = find_row("IOSurfaceAcceleratorCapabilitiesMaxDestWidth"), *mh = find_row("IOSurfaceAcceleratorCapabilitiesMaxDestHeight");
        const row *sw = find_row("IOSurfaceAcceleratorCapabilitiesMaxSourceWidth"), *sh = find_row("IOSurfaceAcceleratorCapabilitiesMaxSourceHeight");
        check(mw && mh && sw && sh && blob_get(blob, mw) >= 5120 && blob_get(blob, mh) >= 2880 &&
              blob_get(blob, sw) >= 5120 && blob_get(blob, sh) >= 2880,
              "T-CAPS-2: max source and dest cover 3840x2160 and 5120x2880 (QuartzCore's MaxDst default 4096 would not)");
    }
    /* T-CAPS-3: no HDR / comm API / histogram / film grain / MMR / interchange / directional / enhancement / VRA */
    {
        const char *zero[] = { "IOSurfaceAcceleratorCapabilitiesHDR", "HDREnable", "IOSurfaceAcceleratorCommApi",
                               "kSurfaceAcceleratorCapabilitiesHistogram", "IOSurfaceAcceleratorCapabilitiesFilmGrain",
                               "IOSurfaceAcceleratorCapabilitiesMMR", "IOSurfaceAcceleratorCapabilitiesInterchangeCompression",
                               "IOSurfaceAcceleratorCapabilitiesDirectionalScaling", "IOSurfaceAcceleratorCapabilitiesEnhancement",
                               "VraScaling" };
        bool ok = true;
        for (size_t i = 0; i < sizeof zero / sizeof zero[0]; i++) {
            const row *r = find_row(zero[i]);
            if (!r || blob_get(blob, r) != 0) { ok = false; printf("  %s non-zero or missing\n", zero[i]); }
        }
        check(ok, "T-CAPS-3: HDR (0x184) / HDREnable / CommApi (0x1b2) / Histogram / FilmGrain / MMR / Interchange / "
                  "DirectionalScaling / Enhancement / VRA are 0 (so hasCommParams stays 0, SC-WIRE-T2e)");
        check(blob[0x184] == 0 && blob[0x1b2] == 0, "T-CAPS-3: comm+0x184 (HDR, HDREnable) and comm+0x1b2 (CommApi) bytes are 0");
    }
}

/* ---- the decision (S5 FUN_1001c7998 order) ---- */
static uint8_t req[0x700];
static void set_type(uint32_t t) { memset(req, 0, sizeof req); usc_st32(req, t); }

static void expect(const char *what, uint64_t L, uint64_t W, usc_action act, const char *reason)
{
    usc_decision d = usc_decide(req, L, W);
    bool ok = d.act == act && (act != USC_ACT_RESET || (d.reason && reason && !strcmp(d.reason, reason)));
    check(ok, "%s: L %#llx W %#llx -> %s%s%s (got act %d reason %s)", what, (unsigned long long)L, (unsigned long long)W,
          act == USC_ACT_RESET ? "needs-reset \"" : act == USC_ACT_CAPS ? "caps" : act == USC_ACT_TRANSFORM ? "transform" : "echo",
          act == USC_ACT_RESET ? reason : "", act == USC_ACT_RESET ? "\"" : "", d.act, d.reason ? d.reason : "-");
}

static void test_decide(void)
{
    set_type(USC_TYPE_CAPS);
    expect("T-ERR-1 readable 0", 0, 0x20, USC_ACT_RESET, "Invalid buffer size");
    expect("T-ERR-1 readable 0, writable 0", 0, 0, USC_ACT_RESET, "Invalid buffer size");
    expect("T-ERR-1 readable 7", 7, 7, USC_ACT_RESET, "Invalid header");
    expect("T-ERR-1 order: writable < readable is tested before the header size", 4, 2, USC_ACT_RESET, "Write buffer too small");
    expect("T-ERR-1 writable 0x1f against readable 0x20", 0x20, 0x1f, USC_ACT_RESET, "Write buffer too small");
    expect("T-WIRE-1 type 1, 0x20/0x20", 0x20, 0x20, USC_ACT_CAPS, NULL);
    expect("T-WIRE-1 type 1, writable larger than readable", 0x20, 0x1000, USC_ACT_CAPS, NULL);
    expect("T-ERR-1 type 1, readable 0x21", 0x21, 0x21, USC_ACT_RESET, "Invalid capabilities request");
    expect("T-ERR-1 type 1, readable 0x1f", 0x1f, 0x20, USC_ACT_RESET, "Invalid capabilities request");
    expect("T-ERR-1 type 1, readable 8 (header only)", 8, 8, USC_ACT_RESET, "Invalid capabilities request");
    set_type(USC_TYPE_TRANSFORM);
    expect("T-WIRE-2 type 2, 0x610/0x610", 0x610, 0x610, USC_ACT_TRANSFORM, NULL);
    expect("T-ERR-1 type 2, readable 0x60f", 0x60f, 0x610, USC_ACT_RESET, "Invalid transform request");
    expect("T-ERR-1 type 2, readable 0x611", 0x611, 0x611, USC_ACT_RESET, "Invalid transform request");
    expect("T-ERR-1 type 2, writable 0x60f", 0x610, 0x60f, USC_ACT_RESET, "Write buffer too small");
    for (uint32_t t = 0; t < 6; t++) {
        if (t == 1 || t == 2) continue;
        set_type(t);
        usc_decision d = usc_decide(req, 0x40, 0x40);
        check(d.act == USC_ACT_ECHO && d.type == t, "T-WIRE-3 unknown type %u (L 0x40): echoed (\"Invalid payload type: %%u\"), no reset", t);
    }
    set_type(0xffffffffu);
    {
        usc_decision d = usc_decide(req, 8, 8);
        check(d.act == USC_ACT_ECHO && d.type == 0xffffffffu, "T-WIRE-3 unknown type 0xffffffff with the header only: echoed");
    }
}

/* ---- type 1 ---- */
static void t1_req(uint64_t gpa, uint64_t size, uint64_t slot)
{
    memset(req, 0, USC_T1_LEN);
    usc_st32(req, USC_TYPE_CAPS);
    usc_st32(req + 4, 0x12345678u);           /* the guest sends 0; anything here is overwritten */
    usc_st64(req + USC_T1_GPA_OFF, gpa);
    usc_st64(req + USC_T1_HOSTPTR_OFF, slot);
    usc_st64(req + USC_T1_SIZE_OFF, size);
}

static bool all_bytes(const uint8_t *p, size_t n, uint8_t v)
{
    for (size_t i = 0; i < n; i++) if (p[i] != v) return false;
    return true;
}

static void test_caps_request(void)
{
    uint8_t blob[USC_CAPS_LEN];
    const uint64_t gpa = RAM_BASE + 0x1000;
    usc_caps_encode(blob);

    memset(ram, 0xcc, sizeof ram);
    t1_req(gpa, USC_CAPS_LEN, 0x1122334455667788ull);
    int rc = usc_serve_caps(req, flat_map, NULL);
    check(rc == 0 && usc_ld32(req + 4) == USC_IORET_SUCCESS, "T-WIRE-1 type 1: served, status 0 at +4");
    check(!memcmp(ram + 0x1000, blob, USC_CAPS_LEN), "T-WIRE-1 type 1: exactly the caps blob at the GPA");
    check(all_bytes(ram, 0x1000, 0xcc) && all_bytes(ram + 0x1000 + USC_CAPS_LEN, RAM_LEN - 0x1000 - USC_CAPS_LEN, 0xcc),
          "T-WIRE-1 type 1: nothing outside [GPA, GPA+0x288) is written");
    check(usc_ld64(req + USC_T1_HOSTPTR_OFF) == 0, "T-WIRE-1 type 1: +0x10 host-pointer slot echoed as 0 (DV-SC-1, VZ writes its host pointer)");
    check(usc_ld32(req) == 1 && usc_ld64(req + USC_T1_GPA_OFF) == gpa && usc_ld64(req + USC_T1_SIZE_OFF) == USC_CAPS_LEN,
          "T-WIRE-1 type 1: type, GPA and size echoed unchanged");

    /* GPA at the very end of guest RAM still fits */
    memset(ram, 0xcc, sizeof ram);
    t1_req(RAM_BASE + RAM_LEN - USC_CAPS_LEN, USC_CAPS_LEN, 0);
    check(usc_serve_caps(req, flat_map, NULL) == 0 && !memcmp(ram + RAM_LEN - USC_CAPS_LEN, blob, USC_CAPS_LEN),
          "T-WIRE-1 type 1: a caps area ending at the end of guest RAM is served");

    /* size != 0x288 with a mapped range: S3 user_get_capabilities refuses with 0xe00002c2, nothing written, echoed */
    const uint64_t sizes[] = { 0x287, 0x289, 0x100, 0x1000 };
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        memset(ram, 0xcc, sizeof ram);
        t1_req(gpa, sizes[i], 0);
        rc = usc_serve_caps(req, flat_map, NULL);
        check(rc == 0 && usc_ld32(req + 4) == USC_IORET_BAD_ARGUMENT && all_bytes(ram, RAM_LEN, 0xcc),
              "T-ERR-2 type 1 size %#llx (mapped): status 0xe00002c2 (S3 0xd060c), no guest write, no reset",
              (unsigned long long)sizes[i]);
    }
    /* GPA range not in guest RAM: "Invalid capabilities address" -> needs-reset */
    t1_req(RAM_BASE - 0x1000, USC_CAPS_LEN, 0);
    check(usc_serve_caps(req, flat_map, NULL) < 0, "T-ERR-2 type 1 GPA below guest RAM: needs-reset");
    t1_req(RAM_BASE + RAM_LEN - 0x100, USC_CAPS_LEN, 0);
    check(usc_serve_caps(req, flat_map, NULL) < 0, "T-ERR-2 type 1 caps area crossing the end of guest RAM: needs-reset");
    t1_req(gpa, 0x100000000ull, 0);
    check(usc_serve_caps(req, flat_map, NULL) < 0, "T-ERR-2 type 1 size 4 GiB (not mapped): needs-reset");
    t1_req(gpa, 0, 0);
    check(usc_serve_caps(req, flat_map, NULL) < 0, "T-ERR-2 type 1 size 0: needs-reset [ours: VZ's mapper on length 0 is not recovered]");
    t1_req(0xfffffffffffff000ull, USC_CAPS_LEN, 0);
    check(usc_serve_caps(req, flat_map, NULL) < 0, "T-ERR-2 type 1 GPA + size wrapping 2^64: needs-reset");
}

/* ---- type 2 ---- */
static void t2_req(uint64_t src, uint64_t dst, uint8_t has_comm)
{
    for (unsigned i = 0; i < USC_T2_LEN; i++) req[i] = (uint8_t)(0x40 + (i * 7) % 0xbf) | 1;   /* no zero byte */
    usc_st32(req, USC_TYPE_TRANSFORM);
    usc_st32(req + 4, 0);
    usc_st64(req + USC_T2_SRC_ID_OFF, src);
    usc_st64(req + USC_T2_DST_ID_OFF, dst);
    req[USC_T2_HAS_COMM_OFF] = has_comm;
}

/* the TSD byte ranges S4 ProcessGuestData 0x1a08bce80 zeroes (request ints [4..9] only when TSD+8 != 0, [0x20],
 * [0x22..0x26], [0x28..0x2b]) plus TSD+0/+4 (VZ writes the HOST IOSurface IDs there, S5 0x1001c7b80/8c; we have
 * none: DV-SC-2, 0).  TSD offset = request offset - 8. */
static bool zeroed_tsd(unsigned off, bool async)
{
    if (off < 8) return true;                       /* TSD+0/+4 */
    if (off >= 0x08 && off < 0x20) return async;   /* async callback/refcon/arg, only when TSD+8 != 0 */
    if (off >= 0x78 && off < 0x7c) return true;    /* SharedEventSrcRef port */
    if (off >= 0x80 && off < 0x94) return true;    /* SrcWait, SrcSignal, DstRef port */
    if (off >= 0x98 && off < 0xa8) return true;    /* DstWait, DstSignal */
    return false;
}

static void test_transform(void)
{
    static uint8_t before[USC_T2_LEN];
    usc_transform t;
    uint32_t st;

    for (int async = 1; async >= 0; async--) {
        t2_req(17, 8191, 0);
        if (!async) memset(req + USC_T2_TSD_OFF + 8, 0, 8);   /* TSD+8 (async callback) == 0 */
        memcpy(before, req, USC_T2_LEN);
        memset(&t, 0xee, sizeof t);
        st = usc_prepare_transform(req, &t);
        check(st == USC_IORET_SUCCESS && t.src_id == 17 && t.dst_id == 8191,
              "T-WIRE-2 mapping IDs from +0x1b8 / +0x1c0 (%u, %u)%s", t.src_id, t.dst_id, async ? "" : " (no async ref)");
        bool map_ok = true, tsd_ok = !memcmp(t.tsd, req + USC_T2_TSD_OFF, USC_TSD_LEN);
        for (unsigned i = 0; i < USC_T2_LEN; i++) {
            bool in_tsd = i >= USC_T2_TSD_OFF && i < USC_T2_TSD_OFF + USC_TSD_LEN;
            bool z = in_tsd && zeroed_tsd(i - USC_T2_TSD_OFF, async);
            uint8_t want = z ? 0 : before[i];
            if (req[i] != want) { map_ok = false; printf("  req[0x%x] = %#x want %#x\n", i, req[i], want); }
        }
        check(map_ok, "T-WIRE-3 zeroing byte map = S4 ProcessGuestData (+TSD+0/+4, DV-SC-2)%s; every other byte unchanged",
              async ? ", async ref zeroed (TSD+8 != 0)" : ", async ref kept (TSD+8 == 0, S4 conditional)");
        check(tsd_ok, "T-WIRE-3 the executor's TSD equals the processed request's TSD");
    }
    /* hasCommParams: VZ tests the byte == 1 (S5 `(char)piVar7[0x182] == '\x01'`) */
    t2_req(1, 2, 2);
    check(usc_prepare_transform(req, &t) == USC_IORET_SUCCESS, "T-WIRE-2 hasCommParams byte 2: not comm params (S5 tests == 1)");
    t2_req(1, 2, 1);
    memcpy(before, req, USC_T2_LEN);
    st = usc_prepare_transform(req, &t);
    usc_st32(before + 4, USC_IORET_UNSUPPORTED);
    check(st == USC_IORET_UNSUPPORTED && !memcmp(req, before, USC_T2_LEN),
          "T-WIRE-2 hasCommParams == 1: 0xe00002c7 at +4, nothing else changed [ours, debt; unreachable with HDREnable 0]");
    /* mapping IDs outside 1..8191 [ours, H-VZ-NIL] */
    const uint64_t bad[][2] = { { 0, 5 }, { 5, 0 }, { 8192, 5 }, { 5, 8192 }, { 0x100000001ull, 5 }, { 5, 0xffffffffffffffffull } };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        t2_req(bad[i][0], bad[i][1], 0);
        memcpy(before, req, USC_T2_LEN);
        st = usc_prepare_transform(req, &t);
        usc_st32(before + 4, USC_IORET_BAD_ARGUMENT);
        check(st == USC_IORET_BAD_ARGUMENT && !memcmp(req, before, USC_T2_LEN),
              "T-WIRE-2 mapping IDs %#llx/%#llx: 0xe00002c2 at +4, nothing else changed [ours, H-VZ-NIL]",
              (unsigned long long)bad[i][0], (unsigned long long)bad[i][1]);
    }
    t2_req(1, 1, 0);
    check(usc_prepare_transform(req, &t) == USC_IORET_SUCCESS && t.src_id == 1 && t.dst_id == 1,
          "T-WIRE-2 mapping IDs 1/1 (boundary, src == dst) accepted");
    usc_set_status(req, 0xe00002d6u);
    check(usc_ld32(req + 4) == 0xe00002d6u && usc_ld32(req) == USC_TYPE_TRANSFORM, "usc_set_status writes +4 only");
}

int main(int argc, char **argv)
{
    const char *tsv = argc > 1 ? argv[1] : "scaler-caps-0x288-map.tsv";
    test_caps(tsv);
    test_decide();
    test_caps_request();
    test_transform();
    printf("test_usc_wire: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
