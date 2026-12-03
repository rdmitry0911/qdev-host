#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Set up the native installer's old/B2 interface inputs; no assertions here."""
import importlib.util
import os
import subprocess
import sys

spec = importlib.util.spec_from_file_location("gl_fixture", os.path.join(os.path.dirname(__file__), "test_guest_gl_bundle.py"))
fx = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fx)


def main(base, old, paired):
    src = os.path.join(base, "src")
    os.makedirs(src)
    gl, glsha = fx.make_gl(src)
    ipsw = os.path.join(src, "ipsw")
    fx.write(ipsw, fx.FAKE_IPSW, 0o755)
    old_payload = b"\xcf\xfa\xed\xfe OLD UniqVGPUGL build N"
    _, oldcd = fx.fake_cdhash(old_payload)
    _, newcd = fx.fake_cdhash(fx.GL_PAYLOAD)
    trust = os.path.join(src, "trust.txt")
    fx.write(trust, f"{oldcd} gl\n{newcd} gl\n")
    for label, script in (("old", old), ("paired", paired)):
        rc, output = fx.mkb(fx.MKBUNDLE, os.path.join(base, "package-" + label), "--name", "test", "--version", "1",
                            "--gl-bundle", gl, "--gl-sha", glsha, "--gl-installer", script, "--gl-trust", trust,
                            env=dict(os.environ, IPSW=ipsw, PYTHONDONTWRITEBYTECODE="1"))
        if rc:
            raise RuntimeError(f"fixture mkbundle {label} rc {rc}: {output}")
    seed_script = os.path.join(src, "seed-installer.sh")
    fx.write(seed_script, fx.FAKE_GL_INSTALLER, 0o755)
    for tag in ("old", "old-dry", "paired", "rollback", "rollback-dry"):
        root = fx.make_root(base, tag)
        oldgl, oldsha = fx.make_gl(os.path.join(root, "seed-src"), old_payload)
        env = dict(os.environ, UNIQVGPU_GUEST_TEST_ROOT=root, FAKE_CALLS=os.path.join(root, "seed.log"))
        env.pop("UNIQVGPU_GL_TRUST", None)
        seed = subprocess.run(["/bin/bash", seed_script, "install", "UniqVGPUGL", oldgl, oldsha],
                              capture_output=True, text=True, env=env)
        if seed.returncode:
            raise RuntimeError(f"fixture seed {tag} rc {seed.returncode}: {seed.stdout} {seed.stderr}")
        doubles = {
            "ditto": '#!/bin/sh\necho "ditto $*" >> "$FAKE_CALLS"\nmkdir -p "$2" && cp -a "$1"/. "$2"/\n',
            "chown": "#!/bin/sh\nexit 0\n",
            "stat": '#!/bin/sh\nif [ "$1" = -f ]; then echo root:wheel; else exec /usr/bin/stat "$@"; fi\n',
            "shasum": '#!/bin/bash\nexec /usr/bin/sha256sum "${@: -1}"\n',
            "codesign": fx.DOUBLES["usr/bin/codesign"],
            "mv": '#!/bin/sh\ncase "$1" in -fh|-hf) shift; exec /bin/mv -Tf "$@";; *) exec /bin/mv "$@";; esac\n',
        }
        for name, body in doubles.items():
            fx.write(os.path.join(root, "pathbin", name), body, 0o755)
        shell = os.path.join(root, "bin", "bash")
        os.unlink(shell)
        fx.write(shell, '#!/bin/sh\necho "child-bash $*" >> "$FAKE_CALLS"\nexec /bin/bash "$@"\n', 0o755)
    fx.write(os.path.join(base, "fixture.txt"), f"{oldcd[:16]}\n{newcd[:16]}\n{oldcd}01000000{newcd}01000000\n")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        raise SystemExit("usage: create_gl_installer_fixture.py DIRECTORY OLD_SCRIPT B2_SCRIPT")
    main(*sys.argv[1:])
