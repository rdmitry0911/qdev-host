#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# uniq-vgpu-gpumon.app in a macOS guest (pve/uniq-vgpu-gpumon), no reboot:
#   sudo ./install.sh install | remove | status
set -euo pipefail
me=$(cd "$(dirname "$0")" && pwd)
APP=/Applications/uniq-vgpu-gpumon.app
AGENT=/Library/LaunchAgents/org.uniq-vgpu.gpumon.plist
LABEL=org.uniq-vgpu.gpumon
PORT=/dev/cu.org.uniq-vgpu.gpumon
[ "${1:-}" = status ] || [ "$(id -u)" = 0 ] || { echo "run it with sudo" >&2; exit 1; }
user=$(stat -f %u /dev/console)
[ "$user" != 0 ] || user=
stop() { [ -z "$user" ] || launchctl bootout "gui/$user/$LABEL" 2>/dev/null || true; }
case ${1:-} in
install)
    src=$me/uniq-vgpu-gpumon.app; [ -d "$src" ] || src=$me/build/uniq-vgpu-gpumon.app
    [ -d "$src" ] || { echo "no uniq-vgpu-gpumon.app next to this script" >&2; exit 1; }
    stop
    rm -rf "$APP"
    ditto "$src" "$APP"
    chown -R root:wheel "$APP"
    install -o root -g wheel -m 644 "$me/org.uniq-vgpu.gpumon.plist" "$AGENT"
    if [ -n "$user" ]; then
        for i in 1 2 3 4 5; do launchctl bootstrap "gui/$user" "$AGENT" 2>/dev/null && break; sleep 1; done
        launchctl print "gui/$user/$LABEL" >/dev/null && echo "uniq-vgpu-gpumon is in the menu bar"
    else
        echo "uniq-vgpu-gpumon starts at the next login"
    fi
    [ -e "$PORT" ] || echo "note: $PORT is not there yet (the host adds it when uniq-vgpu-gpumon runs there)" ;;
remove)
    stop
    rm -rf "$APP"
    rm -f "$AGENT"
    echo "uniq-vgpu-gpumon removed" ;;
status)
    ls -ld "$APP" "$AGENT" "$PORT" 2>&1 || true
    [ -z "$user" ] || launchctl print "gui/$user/$LABEL" 2>/dev/null | grep -E "state|pid" || echo "agent not loaded" ;;
*) sed -n '3,4p' "$0"; exit 2 ;;
esac
