# App-settings dialog (MODAL_APP) — current state

## Architecture

The editor is **not** drawn inside the app window. It is its own layer-shell
client:

| Piece | File | Role |
| --- | --- | --- |
| `taiji-dialog` | `src/main/dialog_overlay.c` | layer client (`namespace taiji-dialog`); builds the sheet + rows with the shared kit |
| state channel | `dialog.sock` (`$XDG_RUNTIME_DIR/taiji`) | app sends `show<RS>title<RS>sel<RS>w<RS>h<RS>label<US>value…`; `hide` |
| backdrop | `compositor/src/blur.c` | captures the live scene behind the layer and runs the liquid-glass shader at composite time |
| app side | `app.c` `ui_apps.c` `ui.c` | publishes state, keeps the in-window sheet only as an input/state model |

The compositor recipe for `taiji-dialog` is **byte-for-byte the control
centre's**: same capture, same `BLUR_LOGICAL_RADIUS`, same corner radius (30),
same panel tint (62), same `uik_glass_card` rows. If one changes, both change.

The page stays **live and visible** while the editor is open (`MODAL_APP` is
handled like `MODAL_CONTROL`): no page hide, no page texture capture. The
compositor blurs the real page, so the sheet frosts app icons/covers instead of
just the wallpaper.

## Root causes fixed in this round

1. **Surface dropped on open.** `show_panel()` committed, then `present()`
   committed again before the configure arrived; the compositor discarded the
   stale sequence. Now exactly one commit per state change (same as
   `taiji-control`); `configure` arrives immediately.
2. **Dialog reappeared after close.** A `show` datagram racing the `hide`
   remapped the layer. The overlay drops `show` for 300 ms after a hide.
3. **ESC could not close it.** The cancel key was consumed by the in-app sheet
   underneath (e.g. the search modal). `app_input()` now gives cancel/B to
   `MODAL_APP` first, then the control centre.
4. **All home glass vanished.** `backdrop_draw()` painted an opaque wallpaper
   copy into the LVGL overlay. The presenter draws the glass quads *under*
   that overlay, so the copy covered every glass rect. The copy is only drawn
   when neither the compositor wallpaper nor presenter glass is available.
5. **Dialog showed only wallpaper.** The page was hidden while the editor was
   open, so the compositor had nothing to frost. Fixed with (4) above: page
   stays live.
6. **Dialog material differed from the control centre.** The compositor used
   2.1× frost and radius 34 for the dialog, and the client used panel tint 40.
   All three now match the control centre.
7. **Blue second frame around the selected row.** Selection is now the same
   flowing rainbow ring as every other surface (same palette/shader math,
   composited into the shm buffer in `dialog_overlay.c`). The row body is the
   plain `uik_glass_card`; only label brightness changes.
8. **Footer clipped.** Rows started 12 px below the computed top, and the
   client ignored the compositor's configure size. The offset is gone and the
   client now adopts the configured size (`apply_size()`), rebuilding the
   display/shm buffers when it changes.

## Build & deploy (Docker `taiji-payload-env`)

```sh
# app + dialog
docker cp src/main/<file> taiji-payload-env:/work/src/main/<file>
docker exec taiji-payload-env sh -lc \
  'cd /work && cmake --build /payload-build --target taiji taiji-dialog -j"$(nproc)"'
# compositor
docker cp compositor/src/<file> taiji-payload-env:/work/compositor/src/<file>
docker exec taiji-payload-env sh -lc 'cd /compositor-build && ninja'

# device
adb push /tmp/taiji /tmp/taiji-dialog /tmp/taiji-compositor ...
adb shell 'install -m755 …; pkill -9 -x taiji; pkill -9 -x taiji-dialog; \
           pkill -9 -f taiji-session-loop; systemctl restart sddm'
```

The session loop restarts `taiji-dialog` automatically, so a dialog-only
change needs just `pkill -9 -x taiji-dialog`.

## Verification performed

- Home / apps glass restored: sidebar pills, search field, status cluster,
  action bar and card rims are visibly frosted again (`/tmp/n1.png`).
- Dialog: live page visible through heavy frost, identical recipe to the
  control centre (`/tmp/d1.png`, `/tmp/d2.png`); rainbow ring follows the D-pad.
- Close: layer disappears with no residue (`/tmp/d3.png`, `/tmp/qend.png`).
- 30-frame `grim -s 0.35` burst while pressing DOWN 4×: mean luminance
  54.82–54.91 (span 0.10/255) → no black frame, no flash.
- 0 crashes (`grep -c "exited with code 139" session.log`), one `taiji` and
  one `taiji-dialog` process.
- Layout-derived size logs (`TAIJI_MODAL_TEST_SIZE`):
  `1920x1080 → 1100x975`, `1920x1280 → 1100x1155`, `1920x1440 → 1100x1300`
  (width capped at 1100, height follows the usable area).
- Real device: `[dialog] layout=1280x720 sheet=998x750`.

## Test hooks

- `TAIJI_MODAL_TEST_SIZE=WxH` — compute the sheet from a synthetic layout and
  log `[dialog] layout=…` (verification only).
- `TAIJI_MODAL_DEBUG=1` — app-side modal child dump.
- `TAIJI_GLASS_DEBUG=1` — glass surface dump.
- `TAIJI_TEST_APP_EDITOR[_ROW]` — open the editor on boot.

## Historical notes (kept)

- The intermittent SIGSEGV was a NULL style pointer while iterating a style
  list: `scrollbar_fade_scroll` mutated `LV_PART_SCROLLBAR` style from inside
  the scroll event. The editor list was the first to trigger it.
- The build container `/work` is a git checkout of this repo; `git -C /work
  checkout -- <file>` resets files there (do not use it on the host).
- Touch: `python3 /data/local/tmp/inject_touch2.py X Y`; keys:
  `python3 /data/local/tmp/inject.py DOWN|LEFT|X|ESC`.
