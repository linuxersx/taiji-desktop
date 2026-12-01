#!/bin/sh
# Keep a dummy sway IPC socket present for Taiji helpers that only do a
# capability check (`[ -S "$XDG_RUNTIME_DIR"/sway-ipc.* ]'). The actual
# commands are routed by scripts/phase2/swaymsg to taiji-compositor-ctl.
set -eu

RUNTIME="${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR required}"
SOCKET="${TAIJI_FAKE_SWAYSOCK:-$RUNTIME/sway-ipc.0.taiji-compositor.sock}"
rm -f "$SOCKET"

exec python3 - "$SOCKET" <<'PY'
import os, socket, sys, time
path = sys.argv[1]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(path)
s.listen(8)
while True:
    time.sleep(3600)
PY
