#!/bin/sh
# Increment the Taiji build number and keep the package pkgrel in sync.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
FILE="$ROOT/BUILD_NUMBER"
[ -f "$FILE" ] || echo 1 > "$FILE"
N=$(cat "$FILE" 2>/dev/null || echo 0)
case "$N" in (*[!0-9]*|'') N=0 ;; esac
# Strip leading zeros so 051 is decimal 51, not octal 41.
N="${N#0}"; [ -n "$N" ] || N=0
N=$((N + 1))
# Keep the 001-style zero padding: 001 -> 002 -> ... -> 999.
printf '%03d\n' "$N" > "$FILE"
PKG="$ROOT/packaging/arch-bin/PKGBUILD"
if [ -f "$PKG" ]; then
    sed -i.bak "s/^pkgrel=.*/pkgrel=$N/" "$PKG" && rm -f "$PKG.bak"
    if [ -f "$ROOT/packaging/arch-bin/.SRCINFO" ]; then
        sed -i.bak "s/^\([[:space:]]*\)pkgrel = .*/\1pkgrel = $N/" \
            "$ROOT/packaging/arch-bin/.SRCINFO" && rm -f "$ROOT/packaging/arch-bin/.SRCINFO.bak"
    fi
fi
printf '%s\n' "$N"
