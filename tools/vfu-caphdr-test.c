/* vfu-caphdr-test: D-VFU-CAPHDR-EPERM.  The real qdev-host binary + test-v2 plugin serve config-space writes that touch
 * a capability header the way the VFIO reference does: accepted, without effect, without an error.
 *
 * Observed defect: every VM102 boot, QEMU logs `vfio_pci_write_config(vfio-user:...102-wifi0..., 0x41, 0x0, 0x1)
 * failed: Operation not permitted` - a guest 1-byte write of 0 to the Next pointer of the capability at 0x40, refused
 * by the vendored libvfio-user (pci_caps.c pci_cap_access: "disallowed write to header", EPERM).
 *
 * Reference contract: Linux vfio-pci v7.3.5 (linux-stable 988117cc1bb1), drivers/vfio/pci/vfio_pci_config.c:
 *   - a capability header byte is never writable: perms start "All Readable, None Writeable" (alloc_perm_bits :361-375);
 *     PCI_CAP_LIST_NEXT is ALL_VIRT / NO_WRITE for PM :772, PCI Express :953, MSI :1223 (and VPD, PCI-X, AF);
 *     capabilities without a writefn (MSI-X, DSN) drop every write (:1954); vendor-specific capabilities (std :1116,
 *     extended :1123) go raw to the device, whose header is read-only, and their ID/Next (std) and the extended
 *     header dword are read back virtualized (:248-270) - the guest never sees a header byte change;
 *   - a write with no writable bits is dropped and returns count (vfio_default_config_write :201-210); within one
 *     access the permissions apply per byte (:205-245), so the body bytes of an access that also covers header bytes
 *     are handled as they would be alone.
 * Cases (the write widths QEMU's vfio_pci_write_config forwards; MSI capability at 0x40 = test-v2's default):
 *   H1  1 byte 0x00 at 0x41 (the observed write), then 0x5a: accepted, 0x41 unchanged
 *   H2  1 byte at 0x40 (ID): accepted, unchanged
 *   H3  2 bytes at 0x40 (ID + Next): accepted, unchanged
 *   H4c 2 bytes MC | MSIE at 0x42 (body only, positive control): accepted, MSIE set; then MC restored
 *   H4  4 bytes at 0x40 = inverted header + (MC | MSIE): accepted, header unchanged, MC as after H4c
 *   H5  caps=all: every header byte of every capability (std 2, vendor-specific 3, extended 4, vendor-specific
 *       extended 8 bytes), 1-byte writes of the inverted value and full-width header writes: accepted, unchanged
 *   H6  caps=all, PM / PCI Express / vendor-specific: a dword at the capability start (inverted header + the current
 *       body bytes) gives the same reply as the body-only write of those bytes, and leaves the header unchanged
 *   L1  the qdev-host log has no "disallowed write to header" line
 * D-VFU-CAP-CROSS cases (caps=cross: vendor-specific A then B, touching; standard A 0x58 + 4, B 0x5c + 8; extended
 * A 0x100 + 12, B 0x10c + 16).  Reference: Linux vfio-pci v7.3.5 vfio_pci_config_rw_single() chops every access into
 * chunks of no more than one capability (vfio_pci_config.c:1900-1903, vfio_pci_cap_remaining_dword() :1872-1882 stops
 * at the capability's end), so each capability's handler gets only its own bytes and the rest of the access goes to
 * whatever follows; upstream libvfio-user 4db31778cd2a (#933) makes pci_config_space_next_segment() do the same.
 * Each case checks ownership (B's header unchanged: no byte of B reaches A's handler) and the reply / A's bytes (A's
 * body bytes hold the written bytes, the access is accepted: B's header bytes are dropped, D-VFU-CAPHDR-EPERM):
 *   X1  4 bytes at A + 3 (A's last body byte + B's 3 header bytes)
 *   X2  4 bytes at A + 1 (A's Next and length + A's body byte + B's ID): the header-drop path running into B
 *   X3  4 bytes at extended A + 10 (A's last 2 body bytes + B's first 2 extended header bytes)
 * Scope: no VM, KVM or GPU.  It proves the vfio-user server contract, not guest or end-to-end behaviour.  The body
 * rules of the capabilities (D-VFU-CAP-BODY) are not asserted here.  QMAC_TEST_HOST / QMAC_TEST_PLUGIN select another
 * build (RED on main; an aarch64 build through a qemu-aarch64 wrapper).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "vfu_mini_client.h"

#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <time.h>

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

static int64_t millis(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* one config-space write of len (1, 2 or 4) bytes; 0, or -1 with errno = the server's error */
static int wr(uint64_t off, uint32_t len, uint32_t v)
{
    uint8_t buf[sizeof(struct vfio_user_region_access) + 4], rep[sizeof(struct vfio_user_region_access) + 4];
    struct vfio_user_region_access *a = (void *)buf;

    a->offset = off;
    a->region = VFU_PCI_DEV_CFG_REGION_IDX;
    a->count = len;
    memcpy(a->data, &v, len);
    return xfer(VFIO_USER_REGION_WRITE, buf, sizeof(*a) + len, NULL, 0, rep, sizeof(rep));
}

static uint32_t rdc(uint64_t off, uint32_t len)
{
    return rd(VFU_PCI_DEV_CFG_REGION_IDX, off, len);
}

static const char *reply(int r, int err)
{
    return r == 0 ? "ok" : strerror(err);
}

/* ---- the default fixture: MSI at 0x40 ---- */
static void cases_msi(const char *name)
{
    uint32_t hdr = rdc(0x40, 2), mc0 = rdc(0x42, 2), mc_c, got;
    uint8_t next = (uint8_t)(hdr >> 8);
    int r, err;

    check((hdr & 0xff) == PCI_CAP_ID_MSI && rdc(PCI_CAPABILITY_LIST, 1) == 0x40,
          "%s: fixture: MSI capability at 0x40 (header 0x%04x)", name, hdr);

    r = wr(0x41, 1, 0x00);
    err = errno;
    got = rdc(0x41, 1);
    check(r == 0 && got == next, "H1 %s: 1-byte write 0x00 to 0x41 (MSI Next) accepted (reply %s), reads 0x%02x (want 0x%02x)",
          name, reply(r, err), got, next);
    r = wr(0x41, 1, 0x5a);
    err = errno;
    got = rdc(0x41, 1);
    check(r == 0 && got == next, "H1 %s: 1-byte write 0x5a to 0x41 accepted (reply %s), reads 0x%02x (want 0x%02x)",
          name, reply(r, err), got, next);

    r = wr(0x40, 1, 0xff);
    err = errno;
    got = rdc(0x40, 1);
    check(r == 0 && got == PCI_CAP_ID_MSI, "H2 %s: 1-byte write 0xff to 0x40 (MSI ID) accepted (reply %s), reads 0x%02x",
          name, reply(r, err), got);

    r = wr(0x40, 2, ~hdr & 0xffff);
    err = errno;
    got = rdc(0x40, 2);
    check(r == 0 && got == hdr, "H3 %s: 2-byte write 0x%04x to 0x40 (ID + Next) accepted (reply %s), reads 0x%04x (want 0x%04x)",
          name, ~hdr & 0xffff, reply(r, err), got, hdr);

    r = wr(0x42, 2, mc0 | PCI_MSI_FLAGS_ENABLE);
    err = errno;
    mc_c = rdc(0x42, 2);
    check(r == 0 && (mc_c & PCI_MSI_FLAGS_ENABLE), "H4c %s: body-only 2-byte write MC 0x%04x at 0x42 accepted (reply %s), "
          "MC reads 0x%04x (MSI Enable set)", name, mc0 | PCI_MSI_FLAGS_ENABLE, reply(r, err), mc_c);
    r = wr(0x42, 2, mc0);
    err = errno;
    got = rdc(0x42, 2);
    check(r == 0 && got == mc0, "H4c %s: MC restored to 0x%04x (reply %s, reads 0x%04x)", name, mc0, reply(r, err), got);

    r = wr(0x40, 4, (~hdr & 0xffff) | (mc0 | PCI_MSI_FLAGS_ENABLE) << 16);
    err = errno;
    got = rdc(0x40, 4);
    check(r == 0 && (got & 0xffff) == hdr && got >> 16 == mc_c,
          "H4 %s: 4-byte write at 0x40 (inverted header + MC | MSIE) accepted (reply %s), reads 0x%08x "
          "(want header 0x%04x, MC 0x%04x as after H4c)", name, reply(r, err), got, hdr, mc_c);
}

/* ---- caps=all: every capability kind ---- */
struct cap {
    const char *kind;
    unsigned id, off, hdr;   /* hdr: libvfio-user's header size for this kind */
    bool ext;
};

static int discover(struct cap *c, int max)
{
    int n = 0;

    for (unsigned p = rdc(PCI_CAPABILITY_LIST, 1), hops = 0; p && n < max && hops < 48; hops++) {
        unsigned id = rdc(p, 1);

        c[n] = (struct cap){ .kind = id == PCI_CAP_ID_MSI ? "MSI" : id == PCI_CAP_ID_PM ? "PM" :
                                     id == PCI_CAP_ID_EXP ? "PCI Express" : id == PCI_CAP_ID_VNDR ? "vendor-specific" : "?",
                             .id = id, .off = p, .hdr = id == PCI_CAP_ID_VNDR ? 3 : 2 };
        n++;
        p = rdc(p + 1, 1);
    }
    for (unsigned p = 0x100, hops = 0; p && n < max && hops < 48; hops++) {
        uint32_t h = rdc(p, 4);
        unsigned id = h & 0xffff;

        if (!id) {
            break;
        }
        c[n] = (struct cap){ .kind = id == PCI_EXT_CAP_ID_DSN ? "Device Serial Number" :
                                     id == PCI_EXT_CAP_ID_VNDR ? "vendor-specific extended" : "?",
                             .id = id, .off = p, .hdr = id == PCI_EXT_CAP_ID_VNDR ? 8 : 4, .ext = true };
        n++;
        p = h >> 20;
    }
    return n;
}

static bool header_unchanged(const struct cap *c, const uint8_t *before, uint8_t *now)
{
    bool same = true;

    for (unsigned i = 0; i < c->hdr; i++) {
        now[i] = (uint8_t)rdc(c->off + i, 1);
        same &= now[i] == before[i];
    }
    return same;
}

static void cases_all(const char *name)
{
    struct cap c[8];
    int n = discover(c, 8), r, err;
    static const unsigned want[] = { PCI_CAP_ID_MSI, PCI_CAP_ID_PM, PCI_CAP_ID_EXP, PCI_CAP_ID_VNDR,
                                     PCI_EXT_CAP_ID_DSN, PCI_EXT_CAP_ID_VNDR };
    bool fixture = n == 6;

    for (int i = 0; fixture && i < n; i++) {
        fixture = c[i].id == want[i];
    }
    check(fixture, "%s: fixture: MSI, PM, PCI Express, vendor-specific, DSN, vendor-specific extended (%d found)", name, n);
    if (!fixture) {
        return;
    }

    /* H5: every header byte, then the full-width header writes */
    for (int k = 0; k < n; k++) {
        uint8_t before[8], now[8];
        unsigned bad = 0, refused = 0, first_err = 0;

        for (unsigned i = 0; i < c[k].hdr; i++) {
            before[i] = (uint8_t)rdc(c[k].off + i, 1);
        }
        for (unsigned i = 0; i < c[k].hdr; i++) {
            r = wr(c[k].off + i, 1, (uint8_t)~before[i]);
            if (r < 0) {
                refused++;
                first_err = first_err ? first_err : (unsigned)errno;
            }
            bad += rdc(c[k].off + i, 1) != before[i];
        }
        check(!refused && !bad && header_unchanged(&c[k], before, now),
              "H5 %s: %s at 0x%03x: %u one-byte header writes accepted (%u refused%s%s), %u bytes changed", name,
              c[k].kind, c[k].off, c[k].hdr, refused, refused ? ", first: " : "", refused ? strerror((int)first_err) : "",
              bad);
        for (unsigned at = 0; at < c[k].hdr; at += c[k].ext ? 4 : 2) {
            unsigned w = c[k].ext ? 4 : 2;
            uint32_t v = 0;

            if (at + w > c[k].hdr) {
                break;   /* a write past the header (vendor-specific +2) is H6's case */
            }
            memcpy(&v, before + at, w);
            r = wr(c[k].off + at, w, ~v & (w == 4 ? 0xffffffffu : 0xffffu));
            err = errno;
            check(r == 0 && header_unchanged(&c[k], before, now),
                  "H5 %s: %s at 0x%03x: %u-byte header write at +%u accepted (reply %s), header unchanged", name,
                  c[k].kind, c[k].off, w, at, reply(r, err));
        }
    }

    /* H6: header + body in one dword, against the body-only write of the same bytes */
    for (int k = 0; k < n; k++) {
        uint8_t before[8], now[8];
        unsigned body_at, body_len;
        uint32_t cur, body, after_body;
        int rb, eb, rs, es;

        if (c[k].ext || c[k].id == PCI_CAP_ID_MSI) {
            continue;   /* extended headers fill the whole dword (H5); MSI is H4 */
        }
        body_at = c[k].hdr;
        body_len = 4 - c[k].hdr;
        cur = rdc(c[k].off, 4);
        for (unsigned i = 0; i < c[k].hdr; i++) {
            before[i] = (uint8_t)(cur >> (8 * i));
        }
        body = cur >> (8 * body_at);
        rb = wr(c[k].off + body_at, body_len, body);
        eb = errno;
        after_body = rdc(c[k].off, 4);
        rs = wr(c[k].off, 4, (~cur & ((1u << (8 * c[k].hdr)) - 1)) | (body << (8 * body_at)));
        es = errno;
        check((rs == 0) == (rb == 0) && (rs == 0 || es == eb) && header_unchanged(&c[k], before, now) &&
              rdc(c[k].off, 4) == after_body,
              "H6 %s: %s at 0x%03x: dword at +0 (inverted header + current body) replies %s like the body-only "
              "%u-byte write at +%u (%s), header unchanged, capability dword 0x%08x (want 0x%08x)", name, c[k].kind,
              c[k].off, reply(rs, es), body_len, body_at, reply(rb, eb), rdc(c[k].off, 4), after_body);
    }
}

/* ---- caps=cross: an access that starts in capability A and runs into capability B (D-VFU-CAP-CROSS) ---- */
static void hexbytes(char *out, const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        sprintf(out + 3 * i, i + 1 < n ? "%02x " : "%02x", p[i]);
    }
}

/* one 4-byte write of v at `at`, inside capability a (hdr bytes of header) and running into capability b (b_hdr) */
static void case_cross(const char *name, const char *id, const struct cap *a, const struct cap *b,
                       const uint8_t *before, unsigned at, const uint8_t v[4])
{
    uint8_t got[8], want[4], now[4];
    char s_before[32], s_got[32], s_want[16], s_now[16];
    unsigned a_bytes = b->off - at, a_body = 0;
    bool a_ok = true, same;
    uint32_t val;
    int r, err;

    for (unsigned i = 0; i < a_bytes; i++) {
        bool body = at + i >= a->off + a->hdr;

        want[i] = body ? v[i] : (uint8_t)rdc(at + i, 1);   /* A's header bytes stay as they are */
        a_body += body;
    }
    memcpy(&val, v, 4);
    r = wr(at, 4, val);
    err = errno;
    for (unsigned i = 0; i < a_bytes; i++) {
        now[i] = (uint8_t)rdc(at + i, 1);
        a_ok &= now[i] == want[i];
    }
    same = header_unchanged(b, before, got);
    hexbytes(s_before, before, b->hdr);
    hexbytes(s_got, got, b->hdr);
    hexbytes(s_want, want, a_bytes);
    hexbytes(s_now, now, a_bytes);
    check(same, "%s %s: 4-byte write 0x%08x at 0x%03x (%u byte(s) of A at 0x%03x, %u of B at 0x%03x): B's header "
          "unchanged (reads %s, fixture %s)", id, name, val, at, a_bytes, a->off, 4 - a_bytes, b->off, s_got, s_before);
    check(r == 0 && a_ok, "%s %s: the same write is accepted (reply %s) and A's %u body byte(s) hold the written bytes, "
          "its header bytes unchanged (A bytes at 0x%03x read %s, want %s)", id, name, reply(r, err), a_body, at, s_now,
          s_want);
}

static void cases_cross(const char *name)
{
    struct cap c[8];
    int n = discover(c, 8);
    bool fixture = n == 5 && c[0].id == PCI_CAP_ID_MSI && c[1].id == PCI_CAP_ID_VNDR && c[1].off == 0x58 &&
                   c[2].id == PCI_CAP_ID_VNDR && c[2].off == 0x5c && c[3].id == PCI_EXT_CAP_ID_VNDR &&
                   c[3].off == 0x100 && c[4].id == PCI_EXT_CAP_ID_VNDR && c[4].off == 0x10c &&
                   rdc(0x5a, 1) == 4 && rdc(0x5e, 1) == 8 && (rdc(0x106, 2) >> 4) == 12 && (rdc(0x112, 2) >> 4) == 16;
    uint8_t v[4], b_std[8], b_ext[8];

    check(fixture, "%s: fixture: MSI 0x40, vendor-specific 0x58 (4) + 0x5c (8), extended vendor-specific 0x100 (12) + "
          "0x10c (16) (%d found)", name, n);
    if (!fixture) {
        return;
    }
    /* B's headers as set up, before any write; the written bytes: A's body bytes get new values, header bytes the
     * inverse of the fixture's (A: 09 5c 04 a3, B: 09 00 08 ..; extended B: 0b 00 01 00 ..), so a header byte that a
     * handler stores shows.  X2 runs first: a run that fails X1 changes B's header, which would hide X2's own change. */
    for (unsigned i = 0; i < 8; i++) {
        b_std[i] = (uint8_t)rdc(0x5c + i, 1);
        b_ext[i] = (uint8_t)rdc(0x10c + i, 1);
    }
    memcpy(v, (uint8_t[]){ 0xa3, 0xfb, 0xd0, 0xf6 }, 4);
    case_cross(name, "X2", &c[1], &c[2], b_std, 0x59, v);
    memcpy(v, (uint8_t[]){ 0xc0, 0xf6, 0xff, 0xf7 }, 4);
    case_cross(name, "X1", &c[1], &c[2], b_std, 0x5b, v);
    memcpy(v, (uint8_t[]){ 0xe0, 0xe1, 0xf4, 0xff }, 4);
    case_cross(name, "X3", &c[3], &c[4], b_ext, 0x10a, v);
}

/* one qdev-host + test-v2 with plugin args `args`, the cases in `body` */
static void run_case(const char *name, const char *host_abs, const char *plugin_abs, const char *dir, const char *args,
                     void (*body)(const char *))
{
    char dev[108], log[108], line[1024];
    int status = 0, bad_hdr = 0;
    int64_t end;
    pid_t pid;
    FILE *f;

    snprintf(dev, sizeof(dev), "%s/dev-%s.sock", dir, name);
    snprintf(log, sizeof(log), "%s/host-%s.log", dir, name);
    pid = fork();
    if (pid == 0) {
        int fd = open(log, O_CREAT | O_WRONLY | O_TRUNC, 0600);

        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
        }
        execl(host_abs, host_abs, "--plugin", plugin_abs, "--plugin-args", args, "--socket", dev, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        perror("fork");
        exit(2);
    }
    end = millis() + 30000;   /* an aarch64 build under qemu-aarch64 user mode starts slowly */
    while (access(dev, F_OK) != 0 && millis() < end) {
        usleep(10000);
    }
    vfu_mini_connect(dev);
    body(name);
    close(sock);
    sock = -1;
    kill(pid, SIGTERM);
    end = millis() + 10000;
    while (waitpid(pid, &status, WNOHANG) != pid) {
        if (millis() > end) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            break;
        }
        usleep(20000);
    }
    f = fopen(log, "r");
    while (f && fgets(line, sizeof(line), f)) {
        bad_hdr += strstr(line, "disallowed write to header") != NULL;
    }
    if (f) {
        fclose(f);
    }
    check(f != NULL && bad_hdr == 0, "L1 %s: qdev-host log has no \"disallowed write to header\" line (%d)", name, bad_hdr);
    if (getenv("QMAC_TEST_KEEP_LOG")) {
        printf("  host log kept: %s\n", log);
    } else {
        unlink(log);
    }
    unlink(dev);
}

int main(void)
{
    const char *host = getenv("QMAC_TEST_HOST") ? getenv("QMAC_TEST_HOST") : "./qdev-host";
    const char *plugin = getenv("QMAC_TEST_PLUGIN") ? getenv("QMAC_TEST_PLUGIN") : "plugins/test-v2/test-v2.so";
    char host_abs[PATH_MAX], plugin_abs[PATH_MAX], dir[] = "/tmp/qmac-caphdr.XXXXXX";

    if (!realpath(host, host_abs) || !realpath(plugin, plugin_abs) || !mkdtemp(dir)) {
        perror("test inputs");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    run_case("msi", host_abs, plugin_abs, dir, "fps=0", cases_msi);
    run_case("all-caps", host_abs, plugin_abs, dir, "fps=0,caps=all", cases_all);
    run_case("cross", host_abs, plugin_abs, dir, "fps=0,caps=cross", cases_cross);
    if (!getenv("QMAC_TEST_KEEP_LOG")) {
        rmdir(dir);
    }
    printf("vfu-caphdr-test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
