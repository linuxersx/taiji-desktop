#!/bin/sh
# Build the aarch64 compositor inside the Arch container and copy the binaries
# back to ./dist. Only wlroots0.20, wayland-protocols, meson and ninja are
# required in the container (see README.md).
#
# IMPORTANT: the container's /work is a bind mount of the host project. Builds
# use /tmp so no host source is ever deleted or overwritten.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
CONTAINER=${CONTAINER:-taiji-arch-build}
DEST=/tmp/taiji-compositor-build

if ! docker inspect "$CONTAINER" >/dev/null 2>&1; then
	echo "container '$CONTAINER' not found" >&2
	exit 1
fi

docker exec -i "$CONTAINER" sh -c "rm -rf '$DEST' && mkdir -p '$DEST'"
tar -C "$ROOT" \
	--exclude=./build --exclude=./dist --exclude=./artifacts \
	-cf - . | docker exec -i "$CONTAINER" tar -xf - -C "$DEST"

docker exec "$CONTAINER" sh -c \
	"cd '$DEST' && meson setup build --buildtype=release && ninja -C build"

mkdir -p "$ROOT/dist"
docker cp "$CONTAINER:$DEST/build/taiji-compositor" "$ROOT/dist/"
docker cp "$CONTAINER:$DEST/build/taiji-input-probe" "$ROOT/dist/"
docker cp "$CONTAINER:$DEST/build/taiji-compositor-ctl" "$ROOT/dist/"

echo "built:"
file "$ROOT/dist/taiji-compositor" "$ROOT/dist/taiji-input-probe" \
	"$ROOT/dist/taiji-compositor-ctl"
