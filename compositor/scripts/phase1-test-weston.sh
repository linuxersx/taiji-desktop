#!/bin/sh
# Reproduce the Phase 1 nested evidence without touching the running sway/Taiji
# session:
#   parent compositor: Weston headless (a non-sway, non-wlroots Wayland server)
#   child:             taiji-compositor with WLR_BACKENDS=wayland
#   client:            weston-terminal, plus scripted pointer/keyboard input
#   capture:           grim inside the child (wlr-screencopy)
#
# Requires dist/ binaries deployed by scripts/deploy.sh.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SERIAL=${DEVICE:-ayn-odin-3}
ADB=${ADB:-adb}
RUNTIME=/run/user/1000
WESTON_SOCKET=wayland-weston-phase1
COMPOSITOR_SOCKET=wayland-taiji

cleanup() {
	"$ADB" -s "$SERIAL" shell '
		for p in $(pgrep -f "^/tmp/taiji-compositor"); do kill -TERM "$p"; done
		for p in $(pgrep -f "^weston --backend=headless"); do kill -TERM "$p"; done
	' >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

cleanup
"$ADB" -s "$SERIAL" shell "rm -f $RUNTIME/$WESTON_SOCKET* $RUNTIME/$COMPOSITOR_SOCKET* /tmp/taiji-weston.log /tmp/weston-phase1.log"

echo "== starting Weston headless (parent, pixman) =="
"$ADB" -s "$SERIAL" shell "setsid runuser -u armdeck -- env XDG_RUNTIME_DIR=$RUNTIME \
	weston --backend=headless --width=1400 --height=900 --renderer=pixman \
	--no-config -S $WESTON_SOCKET --log=/tmp/weston-phase1.log \
	>/tmp/weston-phase1.out 2>&1 < /dev/null & sleep 1"

i=0
until "$ADB" -s "$SERIAL" shell "test -S $RUNTIME/$WESTON_SOCKET"; do
	i=$((i + 1))
	[ "$i" -lt 30 ] || { echo "Weston did not start" >&2; exit 1; }
	sleep 1
done

echo "== starting taiji-compositor nested in Weston =="
"$ADB" -s "$SERIAL" shell "setsid runuser -u armdeck -- env XDG_RUNTIME_DIR=$RUNTIME \
	WAYLAND_DISPLAY=$WESTON_SOCKET WLR_BACKENDS=wayland WLR_RENDERER=pixman \
	/tmp/taiji-compositor -w app -S $COMPOSITOR_SOCKET -s weston-terminal \
	>/tmp/taiji-weston.log 2>&1 < /dev/null & sleep 1"

i=0
until "$ADB" -s "$SERIAL" shell "test -S $RUNTIME/$COMPOSITOR_SOCKET"; do
	i=$((i + 1))
	[ "$i" -lt 30 ] || { echo "compositor did not start" >&2; exit 1; }
	sleep 1
done
sleep 2

echo "== screenshot before input =="
"$ADB" -s "$SERIAL" shell "runuser -u armdeck -- env XDG_RUNTIME_DIR=$RUNTIME \
	WAYLAND_DISPLAY=$COMPOSITOR_SOCKET timeout 15 grim /tmp/phase1-before.png"

echo "== scripted pointer click + keyboard typing =="
"$ADB" -s "$SERIAL" shell "runuser -u armdeck -- env XDG_RUNTIME_DIR=$RUNTIME \
	WAYLAND_DISPLAY=$COMPOSITOR_SOCKET /tmp/taiji-input-probe \
	--text 'echo PHASE1_KEY_OK' --click 0.40 0.40 2>&1 | tee /tmp/phase1-probe.log"
sleep 1

echo "== screenshot after input =="
"$ADB" -s "$SERIAL" shell "runuser -u armdeck -- env XDG_RUNTIME_DIR=$RUNTIME \
	WAYLAND_DISPLAY=$COMPOSITOR_SOCKET timeout 15 grim /tmp/phase1-after.png"

mkdir -p "$ROOT/artifacts/logs"
"$ADB" -s "$SERIAL" pull /tmp/phase1-before.png "$ROOT/artifacts/phase1-before.png"
"$ADB" -s "$SERIAL" pull /tmp/phase1-after.png "$ROOT/artifacts/phase1-after.png"
"$ADB" -s "$SERIAL" pull /tmp/taiji-weston.log "$ROOT/artifacts/logs/nested-weston-compositor.log"
"$ADB" -s "$SERIAL" pull /tmp/phase1-probe.log "$ROOT/artifacts/logs/input-probe.log"

echo "== done; artifacts in compositor/artifacts =="
