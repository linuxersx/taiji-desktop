#!/bin/sh
# Deploy the phase 2a binaries/helpers to /tmp on the device. Nothing is installed into
# /usr/bin and no service/session file is touched.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SERIAL=${DEVICE:-ayn-odin-3}
ADB=${ADB:-adb}

"$ADB" -s "$SERIAL" push "$ROOT/dist/taiji-compositor" /tmp/taiji-compositor
"$ADB" -s "$SERIAL" push "$ROOT/dist/taiji-input-probe" /tmp/taiji-input-probe
"$ADB" -s "$SERIAL" push "$ROOT/dist/taiji-compositor-ctl" /tmp/taiji-compositor-ctl
"$ADB" -s "$SERIAL" shell 'mkdir -p /tmp/taiji-phase2/bin'
"$ADB" -s "$SERIAL" push "$ROOT/scripts/phase2/swaymsg" /tmp/taiji-phase2/bin/swaymsg
"$ADB" -s "$SERIAL" push "$ROOT/scripts/phase2/fake-sway-socket.sh" /tmp/taiji-phase2/bin/fake-sway-socket.sh
"$ADB" -s "$SERIAL" shell 'chmod 755 /tmp/taiji-compositor /tmp/taiji-input-probe /tmp/taiji-compositor-ctl /tmp/taiji-phase2/bin/*'
echo "deployed to /tmp on $SERIAL"
