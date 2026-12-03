#!/bin/sh
# No-VM, no-DRM smoke of qdev-host's "kms" control verb surface (UD-2 D1): starts qdev-host with the test-v2 plugin
# and a control socket, sends the verb lines, prints one reply per line.  It opens no DRM device: the attach target is
# a path that does not exist.  The semantic cases are native (tools/kms-attach-test.c); this only proves the verb is
# wired into qdev-host's control dispatch.   tools/test-kms-verb.sh [QDEV_HOST_BINARY]
set -eu
HOST=${1:-./qdev-host}
RUN=$(mktemp -d "${TMPDIR:-/tmp}/qdev-kms-verb.XXXXXX")
trap 'kill $PID 2>/dev/null || true; rm -rf "$RUN"' EXIT
timeout 20 "$HOST" --plugin plugins/test-v2/test-v2.so --socket "$RUN/dev.sock" --control "$RUN/ctl.sock" \
    >"$RUN/host.log" 2>&1 &
PID=$!
i=0; while [ ! -S "$RUN/ctl.sock" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
python3 -I - "$RUN/ctl.sock" <<'EOF'
import socket, sys
for line in ("kms status", "kms monitor", "kms attach /nonexistent/dri/card9:DP-1", "kms detach", "kms frobnicate",
             "uiinfo 800 600"):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.settimeout(5); s.connect(sys.argv[1])
    s.sendall((line + "\n").encode()); buf = b""
    while b"\n" not in buf:
        c = s.recv(4096)
        if not c: break
        buf += c
    print(f"> {line}\n< {buf.decode(errors='replace').strip()}")
    s.close()
EOF
kill $PID 2>/dev/null || true
wait $PID 2>/dev/null || true
grep -i 'kms' "$RUN/host.log" | sed 's/^/host: /' || true
