#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# uniq-vgpu-gpumon.app in a macOS guest (pve/uniq-vgpu-gpumon), no reboot:
#   sudo ./install.sh install | remove | status
# 0.4 (GPUMON-BROKER-01): the LaunchDaemon org.uniq-vgpu.gpumond (root, the app bundle's uniq-vgpu-gpumond) owns the port
# and serves every user on /var/run/org.uniq-vgpu.gpumon.sock; the LaunchAgent org.uniq-vgpu.gpumon (the menu) runs in
# EVERY logged-in GUI session, started here for the sessions already open and by launchd at each later login.
set -euo pipefail
me=$(cd "$(dirname "$0")" && pwd)
APP=/Applications/uniq-vgpu-gpumon.app
AGENT=/Library/LaunchAgents/org.uniq-vgpu.gpumon.plist
DAEMON=/Library/LaunchDaemons/org.uniq-vgpu.gpumond.plist
LABEL=org.uniq-vgpu.gpumon
DLABEL=org.uniq-vgpu.gpumond
PORT=/dev/cu.org.uniq-vgpu.gpumon
SOCK=/var/run/org.uniq-vgpu.gpumon.sock
[ "${1:-}" = status ] || [ "$(id -u)" = 0 ] || { echo "run it with sudo" >&2; exit 1; }
# every GUI session: the uid of each loginwindow (fast user switching keeps several), not only the console's
sessions() { ps -axo uid=,comm= | awk '$2 ~ /loginwindow$/ && $1 != 0 {print $1}' | sort -u; }
agents_stop() { for u in $(sessions); do launchctl bootout "gui/$u/$LABEL" 2>/dev/null || true; done; }
daemon_stop() { launchctl bootout "system/$DLABEL" 2>/dev/null || true; }
case ${1:-} in
install)
    src=$me/uniq-vgpu-gpumon.app; [ -d "$src" ] || src=$me/build/uniq-vgpu-gpumon.app
    [ -d "$src" ] || { echo "no uniq-vgpu-gpumon.app next to this script" >&2; exit 1; }
    [ -x "$src/Contents/MacOS/uniq-vgpu-gpumond" ] || { echo "$src has no uniq-vgpu-gpumond" >&2; exit 1; }
    agents_stop
    daemon_stop
    rm -rf "$APP"
    ditto "$src" "$APP"
    chown -R root:wheel "$APP"
    install -o root -g wheel -m 644 "$me/org.uniq-vgpu.gpumond.plist" "$DAEMON"
    install -o root -g wheel -m 644 "$me/org.uniq-vgpu.gpumon.plist" "$AGENT"
    for i in 1 2 3 4 5; do launchctl bootstrap system "$DAEMON" 2>/dev/null && break; sleep 1; done
    launchctl print "system/$DLABEL" >/dev/null || { echo "the daemon $DLABEL did not load" >&2; exit 1; }
    for i in $(seq 20); do [ -S "$SOCK" ] && break; sleep 0.25; done
    [ -S "$SOCK" ] || { echo "the daemon gives no $SOCK" >&2; exit 1; }
    echo "$DLABEL serves $SOCK"
    n=0
    for u in $(sessions); do
        for i in 1 2 3 4 5; do launchctl bootstrap "gui/$u" "$AGENT" 2>/dev/null && break; sleep 1; done
        launchctl print "gui/$u/$LABEL" >/dev/null && { echo "uniq-vgpu-gpumon is in the menu bar of uid $u"; n=$((n + 1)); }
    done
    [ "$n" != 0 ] || echo "uniq-vgpu-gpumon starts at the next login"
    [ -e "$PORT" ] || echo "note: $PORT is not there yet (the host adds it when uniq-vgpu-gpumon runs there)" ;;
remove)
    agents_stop
    daemon_stop
    rm -rf "$APP"
    rm -f "$AGENT" "$DAEMON"
    echo "uniq-vgpu-gpumon removed" ;;
status)
    ls -ld "$APP" "$AGENT" "$DAEMON" "$SOCK" "$PORT" 2>&1 || true
    launchctl print "system/$DLABEL" 2>/dev/null | grep -E "^\s*(state|pid) =" || echo "daemon not loaded"
    for u in $(sessions); do
        echo "uid $u: $(launchctl print "gui/$u/$LABEL" 2>/dev/null | grep -E '^\s*(state|pid) =' | tr -s ' \t\n' ' ' || true)"
    done ;;
*) sed -n '3,4p' "$0"; exit 2 ;;
esac
