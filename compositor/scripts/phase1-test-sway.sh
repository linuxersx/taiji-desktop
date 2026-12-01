#!/bin/sh
# Run taiji-compositor nested inside the *existing* sway session, without
# changing sway, its config, workspaces or the running Taiji instance.
# The nested output is normally occluded by the fullscreen mpv/Taiji surface,
# so visual evidence is captured by phase1-test-weston.sh instead; this script
# proves the sway nested path + GLES2 renderer + scripted input delivery.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SERIAL=${DEVICE:-ayn-odin-3}
ADB=${ADB:-adb}
RUNTIME=/run/user/1000
PARENT_DISPLAY=${PARENT_DISPLAY:-wayland-1}
COMPOSITOR_SOCKET=wayland-taiji

cleanup() {
	"$ADB" -s "$SERIAL" shell '
		for p in $(pgrep -f "^/tmp/taiji-compositor"); do kill -TERM "$p"; done
	' >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

cleanup
"$ADB" -s "$SERIAL" shell "rm -f $RUNTIME/$COMPOSITOR_SOCKET* /tmp/taiji-sway.log"

echo "== starting compositor nested in sway ($PARENT_DISPLAY, GLES2) =="
"$ADB" -s "$SERIAL" shell "setsid runuser -u armdeck -- env XDG_RUNTIME_DIR=$RUNTIME \
	WAYLAND_DISPLAY=$PARENT_DISPLAY WLR_BACKENDS=wayland WLR_RENDERER=gles2 \
	/tmp/taiji-compositor -w app -d -S $COMPOSITOR_SOCKET -s weston-terminal \
	>/tmp/taiji-sway.log 2>&1 < /dev/null & sleep 1"

i=0
until "$ADB" -s "$SERIAL" shell "test -S $RUNTIME/$COMPOSITOR_SOCKET"; do
	i=$((i + 1))
	[ "$i" -lt 30 ] || { echo "compositor did not start" >&2; exit 1; }
	sleep 1
done
sleep 3

echo "== scripted pointer click + keyboard typing =="
"$ADB" -s "$SERIAL" shell "runuser -u armdeck -- env XDG_RUNTIME_DIR=$RUNTIME \
	WAYLAND_DISPLAY=$COMPOSITOR_SOCKET /tmp/taiji-input-probe \
	--text 'echo SWAY_NESTED_OK' --click 0.40 0.40 2>&1 | tee /tmp/phase1-sway-probe.log"

mkdir -p "$ROOT/artifacts/logs"
"$ADB" -s "$SERIAL" pull /tmp/taiji-sway.log "$ROOT/artifacts/logs/nested-sway-compositor.log"
"$ADB" -s "$SERIAL" pull /tmp/phase1-sway-probe.log "$ROOT/artifacts/logs/input-probe-sway.log"

echo "== done; nested processes will be stopped by EXIT trap =="
