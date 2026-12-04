#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""CLI path identity with parent symlinks and '..'; ipsw is a scoped double."""
import hashlib
import os
import pathlib
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
BIN = pathlib.Path(os.environ.get("UNIQVGPU_BIN_DIR") or HERE.parent.parent / "bin")


class BundlePathTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="gl-bundle-alias-")
        self.addCleanup(self.tmp.cleanup)
        self.root = pathlib.Path(self.tmp.name)
        self.physical = self.root / "physical"
        (self.physical / "child").mkdir(parents=True)
        (self.root / "route").symlink_to(self.physical / "child", target_is_directory=True)
        header = struct.pack("<IIIIIIII", 0xfeedfacf, 0x01000007, 0, 8, 0, 0, 0, 0)
        for base, tag in ((self.physical, b"A"), (self.root, b"B")):
            exe = base / "UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL"
            exe.parent.mkdir(parents=True)
            exe.write_bytes(header + tag)
            with tarfile.open(base / "gl.tar", "w") as archive:
                archive.add(base / "UniqVGPUGL.bundle", arcname="UniqVGPUGL.bundle")
        self.actual = self.physical / "UniqVGPUGL.bundle"
        # Do not resolve this path in Python: the program must resolve exactly
        # the caller's spelling through the filesystem.
        self.alias = self.root / "route/../UniqVGPUGL.bundle"
        self.assertTrue(os.path.samefile(self.alias, self.actual))
        self.assertFalse(os.path.samefile(self.alias, self.root / "UniqVGPUGL.bundle"))
        inspector = self.root / "ipsw-double"
        inspector.write_text('#!/usr/bin/env python3\nimport sys\nx=open(sys.argv[-1],"rb").read()[-1:]\n'
                             'print("CDHash: " + ("a" if x==b"A" else "b")*40)\n')
        inspector.chmod(0o755)
        self.env = dict(os.environ, IPSW=str(inspector), PYTHONDONTWRITEBYTECODE="1")

    def invoke(self, name, *args):
        return subprocess.run([sys.executable, str(BIN / name), *map(str, args)],
                              env=self.env, text=True, capture_output=True, timeout=15)

    def test_trust_writer_inspects_the_resolved_bundle(self):
        out = self.root / "trust.txt"
        p = self.invoke("uniq-vgpu-gl-trust", out, "--gl", self.alias)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("a" * 40 + " gl\n", out.read_text())
        self.assertNotIn("b" * 40 + " gl\n", out.read_text())

    def test_packager_reads_the_resolved_bundle(self):
        exe = self.actual / "Contents/MacOS/UniqVGPUGL"
        sha = hashlib.sha256(exe.read_bytes()).hexdigest()
        installer = self.root / "installer"
        installer.write_text("placeholder\n")
        out = self.root / "package"
        p = self.invoke("uniq-vgpu-mkbundle", out, "--name", "test", "--version", "1",
                        "--gl-bundle", self.alias, "--gl-sha", sha, "--gl-installer", installer)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertTrue((out / "gl/UniqVGPUGL.bundle.tar").is_file())

    def test_writer_and_packager_read_the_resolved_archive(self):
        alias = self.root / "route/../gl.tar"
        self.assertTrue(os.path.samefile(alias, self.physical / "gl.tar"))
        out = self.root / "archive-trust.txt"
        p = self.invoke("uniq-vgpu-gl-trust", out, "--gl", alias)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("a" * 40 + " gl\n", out.read_text())
        sha = hashlib.sha256((self.actual / "Contents/MacOS/UniqVGPUGL").read_bytes()).hexdigest()
        installer = self.root / "archive-installer"
        installer.write_text("placeholder\n")
        package = self.root / "archive-package"
        p = self.invoke("uniq-vgpu-mkbundle", package, "--name", "test", "--version", "1",
                        "--gl-bundle", alias, "--gl-sha", sha, "--gl-installer", installer)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertTrue((package / "gl/UniqVGPUGL.bundle.tar").is_file())

    def test_packager_writes_to_the_resolved_output_directory(self):
        exe = self.actual / "Contents/MacOS/UniqVGPUGL"
        sha = hashlib.sha256(exe.read_bytes()).hexdigest()
        installer = self.root / "installer"
        installer.write_text("placeholder\n")
        output = self.root / "route/../package-output"
        p = self.invoke("uniq-vgpu-mkbundle", output, "--name", "test", "--version", "1",
                        "--gl-bundle", self.actual, "--gl-sha", sha, "--gl-installer", installer)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertTrue((self.physical / "package-output/uniq-vgpu-bundle.json").is_file())
        self.assertFalse((self.root / "package-output").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
