#!/usr/bin/env python3
"""Disposable CPU-only observation: two bundle paths resolve to distinct bytes."""
import hashlib
import os
import pathlib
import struct
import subprocess
import tempfile

root = pathlib.Path(tempfile.mkdtemp(prefix="bundle-alias-"))
try:
    physical = root / "physical"
    (physical / "child").mkdir(parents=True)
    (root / "route").symlink_to(physical / "child", target_is_directory=True)
    # Both files have independently qualified thin x86_64 Mach-O headers.
    header = struct.pack("<IIIIIIII", 0xfeedfacf, 0x01000007, 0, 8, 0, 0, 0, 0)
    for base, tag in ((physical, b"A"), (root, b"B")):
        exe = base / "UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(header + tag)
    alias = root / "route/../UniqVGPUGL.bundle"
    actual = physical / "UniqVGPUGL.bundle"
    normalized = root / "UniqVGPUGL.bundle"
    assert os.path.samefile(alias, actual) and not os.path.samefile(alias, normalized)
    inspector = root / "ipsw-double"
    inspector.write_text('#!/usr/bin/env python3\nimport sys\nx=open(sys.argv[-1],"rb").read()[-1:]\nprint("CDHash: " + ("a" if x==b"A" else "b")*40)\n')
    inspector.chmod(0o755)
    env = dict(os.environ, IPSW=str(inspector), PYTHONDONTWRITEBYTECODE="1")
    trust = root / "trust.txt"
    tree = pathlib.Path("/srv/project/_audit_ud1_gl_pair_r2_20261203T2132Z")
    p = subprocess.run([str(tree / "bin/uniq-vgpu-gl-trust"), str(trust), "--gl", str(alias)], env=env,
                       text=True, capture_output=True, timeout=10)
    content = trust.read_text() if trust.exists() else "<missing>"
    print("actual alias target ends with A; lexical abspath target ends with B")
    print("trust_writer_rc:", p.returncode)
    print("trust_writer_output:", p.stdout.strip(), p.stderr.strip())
    print("trust_file:", repr(content))
    actual_sha = hashlib.sha256((actual / "Contents/MacOS/UniqVGPUGL").read_bytes()).hexdigest()
    installer = root / "installer"
    installer.write_text("placeholder\n")
    q = subprocess.run([str(tree / "bin/uniq-vgpu-mkbundle"), str(root / "package"), "--name", "test",
                        "--version", "1", "--gl-bundle", str(alias), "--gl-sha", actual_sha,
                        "--gl-installer", str(installer)], env=env, text=True, capture_output=True, timeout=10)
    print("packager_rc_for_actual_sha:", q.returncode)
    print("packager_output:", q.stdout.strip(), q.stderr.strip())
    assert p.returncode == 0 and "b" * 40 in content and q.returncode != 0 and "--gl-sha mismatch" in q.stderr
finally:
    import shutil
    shutil.rmtree(root)
