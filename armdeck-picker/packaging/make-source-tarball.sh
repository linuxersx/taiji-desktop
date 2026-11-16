#!/bin/sh
# Build the self-contained aarch64 source tarball used by the PKGBUILD.
#
#   armdeck-picker/
#     CMakeLists.txt, lv_conf.h, src/, packaging/systemd/
#     third_party/lvgl/   (vendored UI library, no taiji application sources)
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ROOT=$(CDPATH= cd -- "$HERE/.." && pwd)
VERSION=$(sed -n 's/^project(armdeck_picker VERSION \([0-9.]*\).*/\1/p' "$HERE/CMakeLists.txt")
[ -n "$VERSION" ] || { echo "cannot read version from CMakeLists.txt" >&2; exit 1; }

OUT="$HERE/packaging/arch-bin/armdeck-picker-$VERSION-aarch64.tar.gz"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/armdeck-picker.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

STAGE="$TMP/armdeck-picker-$VERSION"
mkdir -p "$STAGE/third_party"
cp -a "$HERE/CMakeLists.txt" "$HERE/lv_conf.h" "$HERE/src" "$STAGE/"
mkdir -p "$STAGE/packaging"
cp -a "$HERE/packaging/systemd" "$STAGE/packaging/"

# Bundled CJK font (OFL). The picker only needs this one asset.
mkdir -p "$STAGE/assets/fonts"
cp -a "$ROOT/assets/fonts/TaijiCJK.ttf" "$STAGE/assets/fonts/"
if [ -f "$ROOT/assets/fonts/OFL.txt" ]; then
  cp -a "$ROOT/assets/fonts/OFL.txt" "$STAGE/assets/fonts/"
fi

# Bundle only what the build needs from LVGL.
mkdir -p "$STAGE/third_party/lvgl"
cp -a "$ROOT/third_party/lvgl/src" "$STAGE/third_party/lvgl/"
cp -a "$ROOT/third_party/lvgl/include" "$STAGE/third_party/lvgl/"
cp -a "$ROOT/third_party/lvgl/lvgl.h" "$ROOT/third_party/lvgl/lv_version.h" \
      "$ROOT/third_party/lvgl/lvgl_private.h" "$ROOT/third_party/lvgl/LICENCE.txt" \
      "$STAGE/third_party/lvgl/"

# Never ship Finder/editor duplicates.
find "$STAGE" -type f -name '* 2.*' -delete

tar -C "$TMP" -czf "$OUT" "armdeck-picker-$VERSION"
SHA=$(sha256sum "$OUT" | awk '{print $1}')
echo "wrote $OUT"
echo "sha256 $SHA"
echo "update sha256sums in packaging/arch-bin/PKGBUILD if it changed"
