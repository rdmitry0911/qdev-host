#!/bin/bash
set -euo pipefail
e=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2210Z
tarfile=/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar
tar -xOf "$tarfile" UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL > "$e/reviewed-executable"
sha256sum "$tarfile" "$e/reviewed-executable" /home/dima/bin/ipsw
/home/dima/bin/ipsw version
exec /home/dima/bin/ipsw macho info --sig "$e/reviewed-executable"
