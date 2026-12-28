#!/bin/sh
# Bump the Taiji semantic version (MAJOR.MINOR.PATCH) and sync packaging.
# Usage: ./scripts/bump-version.sh [patch|minor|major]   (default: patch)
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
PART=${1:-patch}
CMAKE="$ROOT/CMakeLists.txt"
CUR=$(sed -n 's/^project(taiji_desktop VERSION \([0-9][0-9.]*\).*/\1/p' "$CMAKE" | head -n 1)
[ -n "$CUR" ] || { echo "Cannot find project version in $CMAKE" >&2; exit 1; }

OLD_IFS=$IFS
IFS=.
# shellcheck disable=SC2086
set -- $CUR
IFS=$OLD_IFS
MAJOR=${1:-1}; MINOR=${2:-0}; PATCH=${3:-0}
case "$MAJOR$MINOR$PATCH" in (*[!0-9]*|'') echo "Invalid version: $CUR" >&2; exit 1 ;; esac

case "$PART" in
  patch) PATCH=$((PATCH + 1)) ;;
  minor) MINOR=$((MINOR + 1)); PATCH=0 ;;
  major) MAJOR=$((MAJOR + 1)); MINOR=0; PATCH=0 ;;
  *) echo "Usage: $0 [patch|minor|major]" >&2; exit 2 ;;
esac
NEW="$MAJOR.$MINOR.$PATCH"

sed -i.bak "s/^project(taiji_desktop VERSION [0-9][0-9.]*/project(taiji_desktop VERSION $NEW/" "$CMAKE"
rm -f "$CMAKE.bak"

for f in src/main/updater.c src/main/ui_settings.c; do
  if [ -f "$ROOT/$f" ]; then
    sed -i.bak "s/^#define TAIJI_VERSION \"[0-9][0-9.]*\"/#define TAIJI_VERSION \"$NEW\"/" "$ROOT/$f"
    rm -f "$ROOT/$f.bak"
  fi
done

PKG="$ROOT/packaging/arch-bin/PKGBUILD"
if [ -f "$PKG" ]; then
  sed -i.bak -e "s/^pkgver=.*/pkgver=$NEW/" -e "s/^pkgrel=.*/pkgrel=1/" "$PKG"
  rm -f "$PKG.bak"
fi

SRCINFO="$ROOT/packaging/arch-bin/.SRCINFO"
if [ -f "$SRCINFO" ]; then
  sed -i.bak \
    -e "s/^\([[:space:]]*\)pkgver = .*/\1pkgver = $NEW/" \
    -e "s/^\([[:space:]]*\)pkgrel = .*/\1pkgrel = 1/" \
    -e "s/^\([[:space:]]*\)source = taiji-.*-aarch64\.tar\.gz/\1source = taiji-$NEW-aarch64.tar.gz/" \
    "$SRCINFO"
  rm -f "$SRCINFO.bak"
fi

printf '%s\n' "$NEW"
