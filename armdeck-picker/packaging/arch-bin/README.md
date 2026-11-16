# armdeck-picker — Arch Linux ARM package

Standalone package for the pre-SDDM session picker. It has no dependency on
`taiji-bin` and installs only:

```
/usr/bin/armdeck-picker
/usr/lib/systemd/system/armdeck-picker.service
/usr/lib/systemd/system-preset/90-armdeck-picker.preset
/usr/share/armdeck-picker/TaijiCJK.ttf
/usr/share/licenses/armdeck-picker/OFL.txt
/usr/share/doc/armdeck-picker/README
```

The bundled CJK font guarantees Chinese session names render even when no
system Noto CJK font is installed.

The service is **not enabled** by the package and the preset keeps it disabled.

## Build with makepkg (aarch64 container)

The build must run as a non-root user. In the existing `taiji-arch-build`
container, sdl2, cmake and base-devel are already installed.

```sh
# On the host: refresh the source tarball (includes vendored LVGL)
armdeck-picker/packaging/make-source-tarball.sh

# Build inside the container as the unprivileged builder user
docker exec taiji-arch-build sh -c '
  rm -rf /tmp/armdeck-picker-build
  cp -a /work/armdeck-picker/packaging/arch-bin /tmp/armdeck-picker-build
  chown -R builder:builder /tmp/armdeck-picker-build
  su builder -c "cd /tmp/armdeck-picker-build && PKGEXT=.pkg.tar.zst makepkg -f"
'
cp /tmp/.../armdeck-picker-0.1.0-6-aarch64.pkg.tar.zst .
```

Exact command used for the checked-in package:

```sh
# host
./armdeck-picker/packaging/make-source-tarball.sh

# container
docker exec taiji-arch-build sh -c '
  rm -rf /tmp/ap-build && mkdir -p /tmp/ap-build &&
  cp /work/armdeck-picker/packaging/arch-bin/PKGBUILD \
     /work/armdeck-picker/packaging/arch-bin/armdeck-picker.install \
     /work/armdeck-picker/packaging/arch-bin/armdeck-picker-0.1.0-aarch64.tar.gz \
     /tmp/ap-build/ &&
  chown -R builder:builder /tmp/ap-build &&
  su builder -c "cd /tmp/ap-build && PKGEXT=.pkg.tar.zst makepkg -f"
'
docker cp taiji-arch-build:/tmp/ap-build/armdeck-picker-0.1.0-6-aarch64.pkg.tar.zst \
  armdeck-picker/packaging/arch-bin/
```

## Install / enable / disable

```sh
sudo pacman -U armdeck-picker-0.1.0-6-aarch64.pkg.tar.zst

# Enable only after verifying the SDDM session and target user.
sudo systemctl enable armdeck-picker.service

# Disable / recover a non-booting desktop
sudo systemctl disable armdeck-picker.service
sudo rm -f /etc/sddm.conf.d/10-armdeck-autologin.conf
```

The target user defaults to the first regular account; override it with
`User=<name>` in `/etc/armdeck-picker.conf`, or with `TAIJI_PICKER_USER`.

## Manual build of the standalone tree

```sh
cmake -S armdeck-picker -B armdeck-picker/build -DCMAKE_BUILD_TYPE=Release
cmake --build armdeck-picker/build -j$(nproc)
```

Run windowed for development:

```sh
TAIJI_PICKER_WINDOWED=1 TAIJI_PICKER_CONF_DIR=/tmp/picker-test \
  SDL_VIDEODRIVER=x11 armdeck-picker/build/armdeck-picker
```
