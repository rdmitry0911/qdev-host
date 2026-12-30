#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The macOS builds on which the guest installer accepts a driver: uniq-vgpu-mkbundle takes them from the packed driver and
from the PVGPluginFix of the same package, uniq-vgpu-guest-install and `uniq-vgpu apply` keep to them.

  python3 tests/uniq-vgpu/test_kext_builds.py
  python3 tests/uniq-vgpu/test_kext_builds.py KEXT PLUGIN_FIX "ALLOWED BUILDS" "BUILDS ONLY THE DRIVER KNOWS"   (real binaries)

The kexts are made up (fake_kexts.py), the guest is the one of test_guest_gl_bundle.py. With arguments the reader runs on
real binaries instead; the expected lists are given by the caller, who has them from the sources."""
import json, os, shutil, subprocess, sys, tarfile, tempfile

import fake_kexts as fk
import test_guest_gl_bundle as g

check, UUID = g.check, g.KUUID
MANIFEST = "uniq-vgpu-bundle.json"
OLD = ["25C56", "25E253", "25G342"]                                   # PVGPluginFix's table on main, 2026-12-30


def main():
    tmp = tempfile.mkdtemp(prefix="uniq-vgpu-builds-test-")
    n = [0]

    def fresh(name):
        n[0] += 1
        return os.path.join(tmp, f"{n[0]:02d}-{name}")

    def drv(binary=None, ident="dev.uniqvgpu.driver", name="UniqVGPU"):
        return fk.kext(fresh("driver"), name, ident, fk.driver(UUID) if binary is None else binary)

    def fix(binary=None):
        return fk.kext(fresh("fix"), "PVGPluginFix", "dev.uniqvgpu.PVGPluginFix", fk.plugin(UUID, OLD) if binary is None else binary)

    def sha_of(kext):
        """of the driver in a .kext folder or in the tar made from it"""
        kext = kext[:-4] if kext.endswith(".tar") else kext
        return g.sha_file(os.path.join(kext, "Contents/MacOS", os.path.basename(kext)[:-5]))

    def bundle(kext, plugin_fix, *more, tool=g.MKBUNDLE):
        """(rc, output, kext block or None, folder)"""
        out = fresh("bundle")
        rc, text = g.mkb(tool, out, "--name", "n", "--version", "1", "--kext", kext, "--kext-uuid", UUID, "--kext-sha", sha_of(kext),
                         *(["--plugin-fix", plugin_fix] if plugin_fix else []), *more)
        path = os.path.join(out, MANIFEST)
        return rc, text, json.load(open(path))["kext"] if os.path.exists(path) else None, out

    def tar(path):
        with tarfile.open(path + ".tar", "w") as t:
            t.add(path, arcname="./" + os.path.basename(path))
        return path + ".tar"

    def refused(name, result, text):
        check(name, result[0] != 0 and result[2] is None and text in result[1] and "Traceback" not in result[1], result[1])

    print("[the list is the driver's, less what PVGPluginFix does not have]")
    good = bundle(drv(), fix())
    check("allowed: in both tables, in the driver's order", good[0] == 0 and good[2]["validated_builds"] == OLD, good[1])
    check("the build only the driver knows is named apart, and printed",
          good[2]["builds_without_plugin_fix"] == ["25G450"] and "NOT allowed, no entry in PVGPluginFix: 25G450" in good[1], good[1])
    r = bundle(tar(drv()), tar(fix()))
    check("the same from two tars", r[0] == 0 and r[2]["validated_builds"] == OLD and r[2]["builds_without_plugin_fix"] == ["25G450"], r[1])
    every = bundle(drv(), fix(fk.plugin(UUID, ["25G450", "25C56", "25G342", "25E253"])))
    check("both know every build: all allowed, no second list",
          every[0] == 0 and every[2]["validated_builds"] == [b for b, _ in fk.MAIN] and "builds_without_plugin_fix" not in every[2], every[1])
    r = bundle(drv(), fix(fk.plugin(UUID, OLD + ["25H100"])))
    check("a build only PVGPluginFix knows is in neither list", r[0] == 0 and "25H100" not in json.dumps(r[2]), r[1])
    r = bundle(drv(fk.driver(UUID, [("25C56", 1), ("25E253", 0), ("25G342", 1)])), fix())
    check("a build on which the driver does not start is in neither list",
          r[0] == 0 and r[2]["validated_builds"] == ["25C56", "25G342"] and "builds_without_plugin_fix" not in r[2], r[1])
    r = bundle(drv(fk.driver(UUID, [("25C56", 1)])), fix(fk.plugin(UUID, ["25C56"])))
    check("tables of one row", r[0] == 0 and r[2]["validated_builds"] == ["25C56"], r[1])

    print("[a list from elsewhere that does not match is not packed]")
    typed = lambda *b: [x for y in b for x in ("--kext-build", y)]
    refused("typed list too short", bundle(drv(), fix(), *typed("25C56")), "differs from the packed binaries: 25C56 25E253 25G342")
    refused("typed list with a build the driver does not know", bundle(drv(), fix(), *typed(*OLD, "25H100")), "differs from the packed binaries")
    refused("typed list with the build PVGPluginFix does not know", bundle(drv(), fix(), *typed(*OLD, "25G450")), "differs from the packed binaries")
    r = bundle(drv(), fix(), *typed("25G342", "25C56", "25E253"))
    check("the right list in another order is accepted, and written in the driver's order", r[0] == 0 and r[2]["validated_builds"] == OLD, r[1])
    old = fresh("old.json")
    json.dump({"kext": {"id": "dev.uniqvgpu.driver", "validated_builds": ["25C56"], "builds_without_plugin_fix": ["25X1"], "origin": "o"}}, open(old, "w"))
    r = bundle(drv(), fix(fk.plugin(UUID, [b for b, _ in fk.MAIN])), "--kext-manifest", old)
    check("the lists of an older manifest are derived anew, the rest is kept",
          r[0] == 0 and r[2]["validated_builds"] == [b for b, _ in fk.MAIN] and "builds_without_plugin_fix" not in r[2] and r[2]["origin"] == "o", r[1])

    print("[--check-builds and --set-builds, for scripts that write the manifest themselves]")
    mode = lambda *a: g.mkb(g.MKBUNDLE, *a)
    f_old, f_all = fix(), fix(fk.plugin(UUID, [b for b, _ in fk.MAIN]))
    rc, out = mode("--check-builds", good[3], "--plugin-fix", f_old)
    check("check: an untouched bundle passes", rc == 0 and "macOS builds: 25C56 25E253 25G342" in out, out)
    rc, out = mode("--check-builds", good[3], "--plugin-fix", f_all)
    check("check: the same bundle beside another PVGPluginFix fails", rc != 0 and "the packed binaries say" in out, out)

    def changed(name, change):
        d = fresh("changed")
        shutil.copytree(good[3], d)
        m = json.load(open(os.path.join(d, MANIFEST)))
        change(m["kext"], d)
        json.dump(m, open(os.path.join(d, MANIFEST), "w"))
        rc, out = mode("--check-builds", d, "--plugin-fix", f_old)
        check("check: " + name, rc != 0 and "the packed binaries say" in out and "Traceback" not in out, out)
    changed("a build added by hand fails", lambda k, d: k["validated_builds"].append("25G450"))
    changed("a build taken out by hand fails", lambda k, d: k["validated_builds"].remove("25G342"))
    changed("no list fails", lambda k, d: k.pop("validated_builds"))
    changed("the reason taken out fails", lambda k, d: k.pop("builds_without_plugin_fix"))

    def exchanged(k, d):
        with open(os.path.join(d, k["bundle"], "Contents/MacOS/UniqVGPU"), "wb") as f:
            f.write(fk.driver(UUID, fk.MAIN[:2]))
        k["binary_sha256"] = sha_of(os.path.join(d, k["bundle"]))
    changed("the driver and its sha exchanged for one with another table fails", exchanged)
    m = fresh("m.json")
    json.dump({"schema": "s", "kext": {"validated_builds": ["25C56"], "origin": "o"}, "gl": {"name": "x"}}, open(m, "w"))
    rc, out = mode("--set-builds", m, "--kext", drv(), "--plugin-fix", f_old)
    got = json.load(open(m))
    check("set: writes both lists and nothing else", rc == 0 and got == {
        "schema": "s", "kext": {"validated_builds": OLD, "origin": "o", "builds_without_plugin_fix": ["25G450"]}, "gl": {"name": "x"}}, out)
    before = open(m).read()
    rc, out = mode("--set-builds", m, "--kext", drv(fk.driver(UUID, symbols=False)), "--plugin-fix", f_old)
    check("set: a driver that cannot be read leaves the manifest as it was", rc != 0 and open(m).read() == before, out)

    k_new = drv(fk.driver(UUID, fk.MAIN[:2]))
    for name, kext in (("a folder", k_new), ("a tar", tar(k_new))):
        json.dump({"kext": {"validated_builds": ["25C56"], "binary_sha256": sha_of(drv())}}, open(m, "w"))
        before = open(m).read()
        rc, out = mode("--set-builds", m, "--kext", kext, "--plugin-fix", f_old)
        check(f"set: another driver than the one of binary_sha256 ({name}): stop, the manifest stays as it was",
              rc != 0 and "is not the driver of this manifest" in out and "Traceback" not in out and open(m).read() == before, out)
        json.dump({"kext": {"binary_sha256": sha_of(k_new)}}, open(m, "w"))
        rc, out = mode("--set-builds", m, "--kext", kext, "--plugin-fix", f_old)
        check(f"set: the driver of binary_sha256 ({name}): both lists",
              rc == 0 and json.load(open(m))["kext"] == {"binary_sha256": sha_of(k_new), "validated_builds": ["25C56", "25E253"]}, out)
    refused("a bundle whose --kext-sha is another driver's",
            bundle(drv(), fix(), "--kext-sha", sha_of(k_new)), "is not the driver of this manifest")
    d = fresh("other")
    shutil.copytree(good[3], d)
    with open(os.path.join(d, "kext/UniqVGPU.kext/Contents/MacOS/UniqVGPU"), "ab") as f:
        f.write(b"\0")
    rc, out = mode("--check-builds", d, "--plugin-fix", f_old)
    check("check: another driver with the same table fails", rc != 0 and "is not the driver of this manifest" in out, out)

    print("[what cannot be read is refused, never an empty or a shorter list]")
    refused("no --plugin-fix", bundle(drv(), None), "--plugin-fix is required")
    refused("a graphics driver without a table", bundle(drv(fk.macho(UUID)), fix()), "has no build table")
    refused("a graphics driver without a table, with a typed list", bundle(drv(fk.macho(UUID)), fix(), *typed("25C56")), "has no build table")
    refused("a graphics driver without a table, with the list of an older manifest",
            bundle(drv(fk.macho(UUID)), fix(), "--kext-manifest", old), "has no build table")
    refused("a stripped driver", bundle(drv(fk.driver(UUID, symbols=False)), fix()), "no symbols (stripped)")
    refused("a cut driver", bundle(drv(fk.driver(UUID)[:0x9010]), fix()), "cannot be read")
    refused("not a Mach-O", bundle(drv(b"\x7fELF"), fix()), "not a thin x86_64 Mach-O")
    refused("a universal file", bundle(drv(g.macho_fat([(g.CPU_X86_64, 3, fk.driver(UUID))])), fix()), "not a thin x86_64 Mach-O")
    put = lambda at, b: lambda raw: raw[:at] + b + raw[at + len(b):]
    for name, change in (("a name that is no build", put(0, (fk.TEXT + 1).to_bytes(8, "little"))), ("start_enabled = 2", put(24, b"\2")),
                         ("a bit out of order", put(56, b"\1")), ("another row size", lambda raw: raw[:40] + b"\1" * 8 + raw[40:]),
                         ("something after the last row", lambda raw: raw + b"\1" * 8), ("a name twice", lambda raw: raw[:40] + raw[:8] + raw[48:]),
                         ("no row", lambda raw: b"")):
        refused("driver's table: " + name, bundle(drv(fk.driver(UUID, change=change)), fix()), "the driver's build table")
    refused("PVGPluginFix without a table", bundle(drv(), fix(fk.macho(UUID))), "no table pvgc_builds")
    refused("the driver given as PVGPluginFix", bundle(drv(), drv()), "no table pvgc_builds")
    R = fk.ROW
    for name, change in (("a damaged row in the middle", put(R, b"\0" * 8)), ("a damaged first row", put(0, b"\0" * 8)),
                         ("the last row 8 bytes further on", lambda raw: raw[:2 * R] + b"\7" * 8 + raw[2 * R:-8] + b"\0" * 8),
                         ("rows of different size", lambda raw: raw[:R] + b"\7" * 8 + raw[R:]), ("a damaged last row", put(2 * R, b"\0" * 8)),
                         ("nothing left of the last row's texts", put(2 * R, b"\0" * 24)),
                         ("a name twice", lambda raw: raw[:R] + raw[:8] + raw[R + 8:]), ("no row", lambda raw: b"")):
        refused("PVGPluginFix's table: " + name, bundle(drv(), fix(fk.plugin(UUID, OLD, change=change))), "the build table of PVGPluginFix")
    refused("PVGPluginFix's table: the name damaged in every second row of four", bundle(drv(), fix(fk.plugin(
        UUID, [b for b, _ in fk.MAIN], change=lambda raw: put(3 * R, b"\0" * 8)(put(R, b"\0" * 8)(raw))))), "the build table of PVGPluginFix")
    refused("no build in both tables", bundle(drv(), fix(fk.plugin(UUID, ["25H100"]))), "no macOS build is in both tables")

    print("[the video driver: as the graphics driver; only the one binary from before the table has a typed list]")
    video = lambda b: drv(b, "dev.uniqvgpu.video", "AppleVideoToolboxParavirtualization")
    r = bundle(video(fk.driver(UUID, symbol=fk.VIDEO)), fix())
    check("with a table: as the graphics driver", r[0] == 0 and r[2]["validated_builds"] == OLD, r[1])
    refused("without a table, any other binary: a typed list does not help",
            bundle(video(fk.macho(UUID)), fix(), *typed("25C56", "25G342")), "has no build table")
    refused("the table is there, its symbol is not: a typed list does not help",
            bundle(video(fk.driver(UUID, symbol="_elsewhere")), fix(), *typed("25C56", "25G342")), "has no build table")
    old_video = video(fk.macho(UUID))
    source = open(g.MKBUNDLE).read()
    shipped = "4aaca53977dfaceb1e34e031503f85f9cff6b2451ac3ccdfbbac9de9cdd10a14"
    check("the exception is one binary, named once", source.count(shipped) == 1)
    tool = fresh("mkbundle")      # the shipped binary is not in this repository: a copy of the tool that names the made-up one
    with open(tool, "w") as f:
        f.write(source.replace(shipped, sha_of(old_video)))
    r = bundle(old_video, fix(), *typed("25C56", "25G342"), tool=tool)
    check("the one binary: the typed list, marked as not checked",
          r[0] == 0 and r[2]["validated_builds"] == ["25C56", "25G342"] and "typed list, NOT checked" in r[1], r[1])
    refused("the one binary without a list", bundle(old_video, fix(), tool=tool), "no list was given")

    print("[the installer]")
    root = g.make_root(tmp, "inst")
    g.add_reader_doubles(root)

    def install(where, build, *more, reader="plutil"):
        g.write(os.path.join(root, "usr/bin/sw_vers"), f'#!/bin/sh\ncase "$1" in -buildVersion) echo {build} ;; *) echo 26 ;; esac\n', 0o755)
        g.add_reader_doubles(root, plutil=reader == "plutil")
        calls = os.path.join(root, "calls.log")
        open(calls, "w").close()
        rc, out, log = g.run_install(root, [where, "--no-reboot", "--yes", *more], stub_python=reader != "python3")
        assert f"manifest reader: {reader}" in out or not os.path.isdir(where) or where.endswith(".kext"), out
        return rc, out, log
    ext = os.path.join(root, "Library/Extensions")
    for reader in ("plutil", "python3", "grep"):
        rc, out, log = install(good[3], "25G450", reader=reader)
        check(f"a build only the driver knows: stop with the reason, nothing changed (reader {reader})",
              rc == 2 and "STOP-IF: the driver knows macOS build 25G450, but the PVGPluginFix of this package has no entry for it: the Dock "
              "and window repair would be missing. Nothing was changed." in out and "kmutil" not in log and not os.listdir(ext), out + log)
    rc, out, log = install(good[3], "25H100")
    check("a build nobody knows: the general stop, nothing changed",
          rc == 2 and "build 25H100 not in validated set (25C56 25E253 25G342)" in out and "kmutil" not in log and not os.listdir(ext), out)
    rc, out, _ = install(good[3], "25G450", "--dry-run", "--force-build")
    check("--force-build goes on, and the dry run says that the build was not checked",
          rc == 0 and "checks passed (id, sha, uuid, SIP; build not checked: --force-build); no changes" in out, out)
    rc, out, _ = install(good[3], "25C56", "--dry-run")
    check("a dry run that compared everything says so", rc == 0 and "checks passed (id, sha, uuid, build, SIP); no changes" in out, out)
    csrutil = os.path.join(root, "usr/bin/csrutil")
    before = open(csrutil).read()
    g.write(csrutil, "#!/bin/sh\necho 'Kext Signing: enabled'\n", 0o755)
    rc, out, _ = install(good[3], "25C56", "--dry-run")
    check("Kext Signing enabled and --yes: the dry run does not call SIP passed",
          rc == 0 and "checks passed (id, sha, uuid, build; Kext Signing is enabled, accepted by --yes); no changes" in out, out)
    g.write(csrutil, before, 0o755)
    nolist = fresh("nolist")
    shutil.copytree(good[3], nolist)
    m = json.load(open(os.path.join(nolist, MANIFEST)))
    del m["kext"]["validated_builds"], m["kext"]["builds_without_plugin_fix"]
    json.dump(m, open(os.path.join(nolist, MANIFEST), "w"), indent=2)
    rc, out, log = install(nolist, "25C56")
    check("a manifest without a list: stop, nothing changed", rc == 2 and "does not say for which macOS builds" in out and not os.listdir(ext), out)
    rc, out, _ = install(nolist, "25C56", "--dry-run", "--force-build")
    check("a manifest without a list, --force-build: goes on", rc == 0, out)
    for build in OLD:
        rc, out, log = install(good[3], build)
        check(f"{build}: installed", rc == 0 and f"build {build} in validated set" in out and os.listdir(ext) == ["UniqVGPU.kext"], out)

    print("[uniq-vgpu apply: only the kext goes to the guest, the lists go with it]")
    from importlib.machinery import SourceFileLoader
    from importlib.util import module_from_spec, spec_from_loader
    sys.dont_write_bytecode = True
    loader = SourceFileLoader("uniq_vgpu", os.path.join(g.BIN_DIR, "uniq-vgpu"))
    tool = module_from_spec(spec_from_loader("uniq_vgpu", loader))
    sys.modules["uniq_vgpu"] = tool
    loader.exec_module(tool)
    sent = []

    class Channel:
        def push(self, a, b): pass

        def exec(self, cmd, timeout): sent.append(cmd); return 0, "", ""
    tool._push_and_install_guest(Channel(), "/x/UniqVGPU.kext", good[2], type("A", (), {"guest_reboot": False}))
    check("the command in the guest has both lists", "--builds '25C56 25E253 25G342' --builds-no-fix 25G450" in sent[0], sent)
    bare = os.path.join(good[3], "kext", "UniqVGPU.kext")
    opts = ["--builds", " ".join(OLD), "--builds-no-fix", "25G450"]
    rc, out, _ = install(bare, "25G450", "--dry-run", *opts)
    check("the bare kext with the lists, 25G450: stop with the reason", rc == 2 and "has no entry for it" in out, out)
    rc, out, _ = install(bare, "25G342", "--dry-run", *opts)
    check("the bare kext with the lists, 25G342: goes on", rc == 0 and "build 25G342 in validated set" in out, out)
    for alone in (["--builds", ""], ["--builds-no-fix", "25G450"]):
        rc, out, _ = install(bare, "25G450", "--dry-run", *alone)
        check(f"the bare kext with {alone[0]} alone, no build allowed: stop", rc == 2 and "does not say for which macOS builds" in out, out)
    rc, out, _ = install(bare, "25H100", "--dry-run")
    check("the bare kext without any option: goes on as before, and the dry run names what was not checked", rc == 0 and
          "checks passed (id, SIP; sha not checked: none given; uuid not checked: none given; build not checked: no list given)" in out, out)
    check("apply with a manifest without a list says so", tool._builds_gate({}) == " --builds '' --builds-no-fix ''", tool._builds_gate({}))
    rc, out, _ = install(bare, "25G342", "--dry-run", "--builds", "", "--builds-no-fix", "")
    check("the bare kext with an empty list: stop", rc == 2 and "does not say for which macOS builds" in out, out)
    shutil.rmtree(tmp, ignore_errors=True)


def real(kext, plugin_fix, allowed, only_driver):
    m = os.path.join(tempfile.mkdtemp(prefix="uniq-vgpu-builds-real-"), "m.json")
    json.dump({"kext": {}}, open(m, "w"))
    rc, out = g.mkb(g.MKBUNDLE, "--set-builds", m, "--kext", kext, "--plugin-fix", plugin_fix)
    k = json.load(open(m))["kext"]
    check("real binaries: " + out.strip(), rc == 0 and k.get("validated_builds") == allowed.split()
          and k.get("builds_without_plugin_fix", []) == only_driver.split(), k)
    shutil.rmtree(os.path.dirname(m))


if __name__ == "__main__":
    real(*sys.argv[1:]) if len(sys.argv) == 5 else main()
    print(f"\nRESULT: {g.PASS} passed, {g.FAIL} failed")
    sys.exit(1 if g.FAIL else 0)
