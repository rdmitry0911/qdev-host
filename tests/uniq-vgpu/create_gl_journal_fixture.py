#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Create inputs for the native journal test using existing scoped doubles.

This program sets up inputs only; all semantic assertions are in the compiled
test. The doubles are not evidence of real macOS, the GPU, or guest parity.
"""
import importlib.util
import os
import subprocess
import sys

spec = importlib.util.spec_from_file_location("gl_fixture", os.path.join(os.path.dirname(__file__), "test_guest_gl_bundle.py"))
fx = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fx)


def main(base, tags):
    src = os.path.join(base, "src")
    os.makedirs(src)
    gl, glsha = fx.make_gl(src)
    inst = os.path.join(src, "installer.sh")
    ipsw = os.path.join(src, "ipsw")
    fx.write(inst, fx.REVIEWED_B2, 0o755)
    fx.write(ipsw, fx.FAKE_IPSW, 0o755)
    old_payload = b"\xcf\xfa\xed\xfe OLD UniqVGPUGL build N"
    _, oldcd = fx.fake_cdhash(old_payload)
    _, newcd = fx.fake_cdhash(fx.GL_PAYLOAD)
    trust = os.path.join(src, "trust.txt")
    fx.write(trust, f"{oldcd} gl\n{newcd} gl\n")
    package = os.path.join(base, "package")
    rc, output = fx.mkb(fx.MKBUNDLE, package, "--name", "test", "--version", "1", "--gl-bundle", gl,
                        "--gl-sha", glsha, "--gl-installer", inst, "--gl-trust", trust,
                        env=dict(os.environ, IPSW=ipsw, PYTHONDONTWRITEBYTECODE="1"))
    if rc:
        raise RuntimeError(f"fixture mkbundle rc {rc}: {output}")
    for tag in tags:
        root = fx.make_root(base, tag)
        oldgl, oldsha = fx.make_gl(os.path.join(root, "seed-src"), old_payload)
        env = dict(os.environ, UNIQVGPU_GUEST_TEST_ROOT=root, FAKE_CALLS=os.path.join(root, "seed.log"))
        env.pop("UNIQVGPU_GL_TRUST", None)
        seed = subprocess.run(["/bin/bash", os.path.join(root, "pathbin/gl-installer-double"),
                               "install", "UniqVGPUGL", oldgl, oldsha],
                              capture_output=True, text=True, env=env)
        if seed.returncode:
            raise RuntimeError(f"fixture seed {tag} rc {seed.returncode}: {seed.stdout} {seed.stderr}")
    fx.write(os.path.join(base, "fixture.txt"), f"{oldcd[:16]}\n{newcd[:16]}\n{oldcd}01000000{newcd}01000000\n")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("usage: create_gl_journal_fixture.py DIRECTORY [TAG...]")
    default_tags = ("pending-dir", "pending-symlink", "state-dir", "state-symlink",
                    "remove-fail-from", "remove-fail-to", "remove-noop-from", "remove-noop-to",
                    "remove-gone-from", "remove-gone-to")
    main(sys.argv[1], sys.argv[2:] or default_tags)
