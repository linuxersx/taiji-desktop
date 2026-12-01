# taiji-compositor — Phase 1

A small wlroots 0.20 compositor intended to eventually replace sway for the
Taiji device. Phase 1 was the minimal nested proof of concept. **Phase 2a**
adds layer-shell, viewporter/fractional scale, xdg-decoration, workspaces,
fullscreen, an IPC control socket, and runs Taiji kiosk + taiji-osd + the
overview animations nested. It is still a normal Wayland client of an
existing compositor: no DRM/session code, no install, and never touching the
running sway/Taiji session.

See [PHASE2A.md](PHASE2A.md) for Phase 2a commands, evidence and the list of
remaining DRM/fullscreen gaps.

The implementation is based on wlroots 0.20.2's TinyWL, split into modules so
layer-shell, workspaces/IPC, DRM and in-process Taiji hosting can be added
without rewriting the core.

## Layout

```
compositor/
├── meson.build
├── include/taiji-compositor/
│   ├── server.h        core state, backend/renderer/scene, phase-2 hooks
│   ├── view.h          xdg-shell toplevel ("view") abstraction
│   ├── output.h        output + scene output
│   ├── input.h         seat, keyboard, pointer, touch
│   └── xdg_shell.h
├── src/
│   ├── main.c          CLI/env config
│   ├── server.c        backend, GLES2 renderer, allocator, scene, signals,
│   │                   startup client, clean shutdown
│   ├── output.c        output layout + wlr_scene output + frame commit
│   ├── input.c         xkb keyboard, cursor, click-to-focus, touch,
│   │                   virtual keyboard/pointer
│   ├── view.c          workspaces, focus, hit testing, fullscreen, move/resize
│   ├── xdg_shell.c     xdg toplevel/popup lifecycle
│   ├── layer_shell.c   layer-shell surfaces + exclusive zones
│   └── ipc.c           control socket (workspace/focus/query/scale)
├── tools/input_probe.c scripted pointer/keyboard injection client
├── tools/taiji_ctl.c   control-socket CLI
├── protocols/          virtual-keyboard + virtual-pointer XML (wlroots)
├── scripts/            build, deploy, phase1 and phase2 test helpers
├── artifacts/          Phase 1 screenshots and logs
└── dist/               aarch64 binaries produced by the build script
```

## Dependencies

Build container (`taiji-arch-build`, aarch64 Arch) only needs:

```sh
pacman -S --needed wlroots0.20 wayland-protocols meson ninja
```

No `pacman -Syu`, no container rebuild. The resulting binary links
`/usr/lib/libwlroots-0.20.so`, which is the same 0.20.2 version present on the
device. Runtime needs on the device: `wayland`, `libxkbcommon`, `mesa`
(GLES2/freedreno), and for the tests `grim` and `weston-terminal`, all already
installed.

Note: the container's `/work` is a bind mount of this host project. The build
script therefore works in `/tmp/taiji-compositor-build`, never `/work`, so a
cleanup cannot delete host sources.

## Build and deploy

```sh
compositor/scripts/build-in-container.sh
compositor/scripts/deploy.sh          # pushes to /tmp/taiji-* only
```

Equivalent manual build:

```sh
tar -C compositor --exclude=./dist --exclude=./artifacts -cf - . |
  docker exec -i taiji-arch-build tar -xf - -C /tmp/taiji-compositor-build
docker exec taiji-arch-build sh -c \
  'cd /tmp/taiji-compositor-build && meson setup build --buildtype=release && ninja -C build'
docker cp taiji-arch-build:/tmp/taiji-compositor-build/build/taiji-compositor dist/
adb -s ayn-odin-3 push dist/taiji-compositor /tmp/taiji-compositor
```

## Nested usage (standard Wayland client)

`WLR_BACKENDS=wayland` makes wlroots create an xdg-shell toplevel in the
**parent** compositor. Only standard Wayland/xdg-shell is used. There is no
sway IPC, no `SWAYSOCK`, no layer-shell requirement and no foreign-toplevel
dependency in the code.

### Inside the running sway session

```sh
adb -s ayn-odin-3 shell 'runuser -u armdeck -- env \
  XDG_RUNTIME_DIR=/run/user/1000 WAYLAND_DISPLAY=wayland-1 \
  WLR_BACKENDS=wayland WLR_RENDERER=gles2 \
  /tmp/taiji-compositor -S wayland-taiji -s weston-terminal'
```

The compositor's own socket is `wayland-taiji`. The startup client gets that
value in `WAYLAND_DISPLAY`; the compositor process keeps `wayland-1` for its
nested backend connection.

### Inside KDE Plasma / KWin

KWin is not installed on this device, so this path was not executed here.
The exact command from a Plasma terminal is:

```sh
WLR_BACKENDS=wayland WLR_RENDERER=gles2 \
  XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-0} \
  ./taiji-compositor -S wayland-taiji -s weston-terminal
```

Do not hardcode `wayland-0` in a script; inherit `WAYLAND_DISPLAY` from the
Plasma session. KWin supports the linux-dmabuf feedback that the GLES2
Wayland backend needs. If a parent offers no dmabuf (e.g. Weston with the
pixman renderer), use `WLR_RENDERER=pixman` for the nested compositor.

### Inside Weston (non-sway portability check)

This is the parent used for the captured evidence:

```sh
XDG_RUNTIME_DIR=/run/user/1000 weston --backend=headless \
  --width=1400 --height=900 --renderer=pixman --no-config -S wayland-weston-phase1 &

XDG_RUNTIME_DIR=/run/user/1000 WAYLAND_DISPLAY=wayland-weston-phase1 \
  WLR_BACKENDS=wayland WLR_RENDERER=pixman \
  /tmp/taiji-compositor -S wayland-taiji -s weston-terminal
```

### Headless smoke test

```sh
WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman \
  /tmp/taiji-compositor -n -S wayland-taiji-headless
```

## Input test tool

`taiji-input-probe` is a separate standard Wayland client. It uses the
wlroots virtual-keyboard and virtual-pointer protocols, which this compositor
exports:

```sh
WAYLAND_DISPLAY=wayland-taiji XDG_RUNTIME_DIR=/run/user/1000 \
  /tmp/taiji-input-probe --text 'echo PHASE1_KEY_OK' --click 0.40 0.40
```

`--click X Y` takes normalized output coordinates. The probe first clicks
(focus follows click), then types the text and presses Enter. `--no-click` and
`--no-keys` are available.

## Reproducible tests

```sh
compositor/scripts/phase1-test-sway.sh    # nested in the existing sway, GLES2
compositor/scripts/phase1-test-weston.sh  # nested in non-sway Weston + screenshots
```

Both scripts start only `/tmp/taiji-compositor` and a test client, and use an
EXIT trap to stop those exact processes. They never restart sway, Taiji,
taiji-osd, switch workspaces or write system files.

## Phase 1 evidence

- `artifacts/phase1-before.png` — nested output, weston-terminal mapped.
- `artifacts/phase1-after.png` — after scripted pointer click + keyboard
  typing of `echo PHASE1_KEY_OK`; the command output is visible.
- `artifacts/phase1-taiji-client.png` — `/usr/bin/taiji --windowed` running as
  a normal Wayland client inside this compositor (fresh isolated HOME).
- `artifacts/logs/nested-weston-compositor.log` — Weston-parent run.
- `artifacts/logs/nested-sway-compositor.log` — sway-parent run with GLES2
  (`freedreno`, Adreno 830) and key events reaching the focused surface.
- `artifacts/logs/taiji-as-client.log` — Taiji client startup log.

Why the screenshots come from the Weston-parent run: the device's current sway
workspace is completely covered by the existing fullscreen `mpv` launched by
Taiji (`taiji-run-app`). The nested sway window is a normal client but sits
behind it. Switching workspaces, raising windows or changing sway would have
modified the live session, which this phase forbids. The Weston headless run
is still a real non-sway Wayland parent, and `grim` connects to
`wayland-taiji`, so the capture is the nested compositor's own output.

Screenshots use `wlr-screencopy` + `xdg-output`; both are exported by the
compositor. Phase 2a adds a configurable repaint timer so nested screencopy
also works when the parent window is static or occluded.

## What works in Phase 1

- `wlr_backend_autocreate` with `WLR_BACKENDS=wayland` / `headless`.
- `wlr_renderer_autocreate` GLES2 under sway (Adreno/freedreno) and pixman
  under a software Weston parent.
- allocator, output layout, `wlr_scene` output, background rect.
- xdg-shell toplevel map/unmap, initial 720x460 floating configure,
  click/keyboard focus, activate/deactivate, Super+Q close, Super+Escape quit,
  Super+Tab/F1 focus cycle, client-side move/resize requests, xdg popups.
- seat with pointer, xkbcommon keyboard, touch event plumbing, clipboard/
  primary selection, cursor image handling.
- virtual keyboard and virtual pointer (used by the test probe).
- clean SIGINT/SIGTERM shutdown; child process and socket are cleaned up.
- Taiji runs as an ordinary windowed Wayland client. It logs a missing
  `wp_viewporter` and disables display scaling; rendering otherwise works.

## Gaps / Phase 2b

Phase 2a adds layer-shell, viewporter/fractional scale, xdg-decoration,
workspaces, fullscreen and the control socket; see `PHASE2A.md`. Remaining
before the DRM/fullscreen switch:

- **DRM/fullscreen/session**: no libinput/DRM backend selection, seatd/logind
  ownership, VT switching, suspend or output hotplug policy. Everything still
  runs nested.
- **Session integration**: `taiji-wayland-session` still execs
  `sway -c /etc/taiji/sway.conf`; the installed overview/return/scale/capture
  helpers still speak swaymsg. A test-only shim maps the subset used here to
  the control socket; production needs a `taiji-wm` abstraction with custom
  IPC / swaymsg / no-op (Plasma) branches.
- **OSD volume source**: the layer-shell OSD is verified, but in the isolated
  audio-less test it shows its 50% default rather than the real sink volume.
- **Protocols/scaling**: no viewporter issue remains for the OSD, but
  non-fractional clients (weston-terminal) render at their own scale; server
  side decorations are not implemented (client-side fallback only); no
  output-management, gamma, idle, presentation-time or explicit sync.
- **Input devices**: no libinput configuration (tap-to-click, touch mapping,
  controller/hotkey integration); touch cancel tracking is stubbed.
- **XWayland**: not started.
- **Taiji integration**: still a separate SDL client, not in-process LVGL/GPU
  embedding. First-run/setup state must be supplied by the real session.
- **Performance**: the nested 30 Hz repaint timer is a workaround for static
  parents; a DRM backend should use normal frame events.
- **Multi-output / persistence / config**: single auto-arranged output and
  hard-coded defaults only.

## Safety notes

Runtime files: `/tmp/taiji-compositor`, `/tmp/taiji-input-probe`, logs and
test screenshots in `/tmp`. Sockets are created under `/run/user/1000` with
the `wayland-taiji` name and removed on clean exit. No package, BUILD_NUMBER,
system config, sway config or user service was changed.
