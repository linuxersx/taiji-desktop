# Phase 2a — hosting Taiji nested

Phase 2a keeps the no-DRM/no-session rule. Everything below runs as a nested
Wayland client under an existing parent compositor (sway or Weston); the live
sway/Taiji session is never stopped or reconfigured.

## Implemented

- `zwlr_layer_shell_v1` v4 with all four layers, anchors, margins, desired
  size, exclusive zone, keyboard-interactivity handling and output selection.
  Layer surfaces stay above all workspaces and do not steal keyboard focus
  when `keyboard_interactivity=none` (the OSD case).
- `wp_viewporter`, `wp_fractional_scale_v1`, `zxdg_output_manager_v1` and
  runtime output scale changes (via IPC). `wlr_scene` handles viewport source
  boxes and fractional-scale preferred values.
- `zxdg_decoration_manager_v1`; clients are asked for client-side decorations,
  with the reply deferred until the xdg surface is initialized (avoids the
  protocol-valid early request assertion).
- Workspaces `taiji`, `app`, `taiji-transition` as separate scene trees.
  Toplevels are assigned by app-id/title (`taiji` vs everything else), hidden
  with their workspace, and fullscreen toplevels are sized to the logical
  output box.
- Focus follows map/click inside the active workspace; layer surfaces only get
  keyboard focus when they request it.
- Control socket + `taiji-compositor-ctl`:
  `workspace`, `focus`, `fullscreen`, `query focused`, `query windows`,
  `get_tree`, `get_outputs`, `set-output-scale`, `workspaces`, `ping`.
- Test-only `scripts/phase2/swaymsg` shim translates the swaymsg subset used
  by Taiji's existing helpers (`workspace`, `output scale`, `get_tree`,
  `get_outputs`, `[con_id=..] focus`, `fullscreen`) to the control socket.
  `scripts/phase2/fake-sway-socket.sh` keeps a dummy `sway-ipc.*` so helpers
  that only test `[ -S ... ]` take that path. The real sway socket is never
  used: the nested session gets an isolated `XDG_RUNTIME_DIR`.
- A 30 Hz repaint timer (`TAIJI_REPAINT_HZ`, default 30) keeps the nested output
  producing frames when the parent is static/occluded. This makes nested
  `grim`/screencopy reliable; set `TAIJI_REPAINT_HZ=0` to go back to pure
  frame-event rendering (DRM phase).

## Running a nested Taiji session

Use an isolated runtime directory so the nested Taiji, OSD and state cannot
collide with `/run/user/1000/taiji`:

```sh
# parent compositor: existing sway socket wayland-1 or Weston socket
R=/tmp/taiji-p2-run
H=/tmp/taiji-p2-home
rm -rf "$R" "$H"
mkdir -p "$R" "$H/.config/taiji"
ln -s /run/user/1000/wayland-weston-phase1 "$R/wayland-weston-phase1"  # or wayland-1
cp -a /home/armdeck/.config/taiji/. "$H/.config/taiji/"
chown -R armdeck:armdeck "$R" "$H"
chmod 700 "$R"

setpriv --reuid=armdeck --regid=armdeck --init-groups env \
  HOME="$H" XDG_RUNTIME_DIR="$R" XDG_CONFIG_HOME="$H/.config" \
  XDG_CACHE_HOME="$H/.cache" XDG_DATA_HOME="$H/.local/share" \
  XDG_SESSION_TYPE=wayland TAIJI_SESSION_MODE=wayland \
  SDL_VIDEODRIVER=wayland WAYLAND_DISPLAY=wayland-weston-phase1 \
  WLR_BACKENDS=wayland WLR_RENDERER=pixman \
  /tmp/taiji-compositor -w taiji -r 1.0 -S wayland-taiji \
  -s '/usr/bin/taiji --kiosk' >/tmp/taiji-p2.log 2>&1 &

setpriv --reuid=armdeck --regid=armdeck --init-groups env \
  HOME="$H" XDG_RUNTIME_DIR="$R" XDG_CONFIG_HOME="$H/.config" \
  XDG_CACHE_HOME="$H/.cache" XDG_DATA_HOME="$H/.local/share" \
  WAYLAND_DISPLAY=wayland-taiji /usr/libexec/taiji/taiji-osd \
  >/tmp/taiji-osd-p2.log 2>&1 &
```

Under sway use `WAYLAND_DISPLAY=wayland-1`,
`ln -s /run/user/1000/wayland-1 "$R/wayland-1"` and
`WLR_RENDERER=gles2` (verified: `GL renderer: Adreno (TM) 830`).

Screenshot the nested output (works even when the parent has the nested window
occluded, thanks to the repaint timer):

```sh
env XDG_RUNTIME_DIR="$R" WAYLAND_DISPLAY=wayland-taiji \
  grim /tmp/phase2-home.png
```

IPC examples:

```sh
/tmp/taiji-compositor-ctl --socket "$R/taiji-compositor.sock" workspaces
/tmp/taiji-compositor-ctl --socket "$R/taiji-compositor.sock" workspace app
/tmp/taiji-compositor-ctl --socket "$R/taiji-compositor.sock" focus 1234
/tmp/taiji-compositor-ctl --socket "$R/taiji-compositor.sock" query focused
/tmp/taiji-compositor-ctl --socket "$R/taiji-compositor.sock" get_outputs
/tmp/taiji-compositor-ctl --socket "$R/taiji-compositor.sock" set-output-scale 1.5
```

## Testing Taiji helpers without changing them

Deploy helpers with `scripts/deploy.sh`. In the isolated session:

```sh
B=/tmp/taiji-phase2/bin
export PATH="$B:$PATH"
export TAIJI_COMPOSITOR_SOCKET="$R/taiji-compositor.sock"
export XDG_RUNTIME_DIR="$R"
export WAYLAND_DISPLAY=wayland-taiji
export HOME="$H" XDG_CONFIG_HOME="$H/.config"
export TAIJI_SESSION_MODE=wayland

env XDG_RUNTIME_DIR="$R" "$B/fake-sway-socket.sh" &
/usr/libexec/taiji/taiji-run-app testapp auto pause weston-terminal
# switch/focus/fullscreen the app via taiji-compositor-ctl
/usr/libexec/taiji/taiji-overview
/usr/libexec/taiji/taiji-overview-close
```

The shim only handles the swaymsg calls these helpers make. A future session
integration should replace the shim with a small `taiji-wm` abstraction:
`TAIJI_COMPOSITOR_SOCKET` -> this IPC, `SWAYSOCK` -> swaymsg, otherwise no-op
(Plasma).

## Evidence

`artifacts/phase2/` contains the contact sheet and individual captures:

- Taiji kiosk fullscreen in the nested compositor.
- Taiji kiosk nested under sway with GLES2/Adreno.
- Layer-shell volume OSD (white card is the copied theme; `keyboard=0`).
- app workspace with keyboard/pointer delivered to weston-terminal
  (`echo SWAY_P2_INPUT_OK`).
- Overview page, full-screen cover, shrink animation (OSD log:
  `gpu cover 853x480`, `gpu shrink -> 226,132 403x220 320ms`).
- Task-open zoom (`zoom full` in OSD log).
- Return to Taiji home after `taiji-overview-close` (scale restored to 1.0).

Logs in `artifacts/phase2/logs/` include:

- `nested-sway-compositor.log` — GLES2, layer, workspace, virtual input.
- `nested-weston-compositor.log` — Weston parent, Taiji kiosk.
- `taiji-osd-*.log` — cover/shrink/zoom messages.
- `ipc-transcript.txt` — control socket query outputs.

## Remaining gaps for Phase 2b (DRM/fullscreen switch)

- DRM/libinput backend, seatd/logind session ownership, VT switch, suspend,
  output hotplug and mode selection.
- A real session script and workspace policy not based on a test shim; the
  installed `taiji-session-loop`/`sway.conf` still start sway and its
  layer-shell/workspace assumptions.
- Server-side decorations (currently client-side fallback), viewporter-based
  scaling polish for non-fractional clients, and XWayland.
- OSD volume source: in the isolated audio-less test it renders its 50%
  default; production must connect it to the real volume source.
- Touch cancel tracking, libinput device configuration, controller/hotkey
  integration.
- Performance: the 30 Hz repaint timer is a nested robustness measure; a DRM
  backend should use normal frame events.
