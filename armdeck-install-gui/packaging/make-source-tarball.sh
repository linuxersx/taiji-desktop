#!/bin/sh
# Self-contained source tarball for the armdeck-install-gui package.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=$(sed -n 's/^project(armdeck_install_gui VERSION \([0-9][0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
[ -n "$VERSION" ] || VERSION=0.1.0
OUT="$ROOT/packaging/arch-bin/armdeck-install-gui-$VERSION.tar.gz"
STAGE=$(mktemp -d "${TMPDIR:-/tmp}/armdeck-install-gui.XXXXXX")
trap 'rm -rf "$STAGE"' EXIT INT TERM
mkdir -p "$STAGE/armdeck-install-gui-$VERSION"
cp -a "$ROOT/CMakeLists.txt" "$ROOT/src" "$ROOT/packaging" "$STAGE/armdeck-install-gui-$VERSION/"
rm -rf "$STAGE/armdeck-install-gui-$VERSION/packaging/arch-bin/"*.pkg.tar.zst \
       "$STAGE/armdeck-install-gui-$VERSION/packaging/arch-bin/"*.tar.gz
( cd "$STAGE" && tar -czf "$OUT" "armdeck-install-gui-$VERSION" )
echo "wrote $OUT"
if command -v sha256sum >/dev/null 2>&1; then sha256sum "$OUT"; else shasum -a 256 "$OUT"; fi
