# Taiji Game Desktop — handoff (stopped mid-pass)

## State of the tree
- Last `cmake --build` of all targets SUCCEEDED. No source edits were made after that
  successful build, so the tree is expected to compile as-is.
- No build/device runs were started after the stop instruction.

## Done and verified
- Museum removed; stage-1 port builds; session scripts/helpers build.
- GPU presenter with GL/GLES/Vulkan, config-driven `renderer=`.
- Shared liquid-glass frame (sidebar/header/content) on all framed pages.
- Panel top/bottom aligned to sidebar (0 px difference).
- 应用库 measured chip row, 6 columns at 1920, compact active-chip + ZL/ZR.
- 设置 rail/rows restyle, compact 3+ rows scroll.
- 收藏 app-favourites data model (`app_favorites=`), LB toggle, heart, 应用 section rows.
- 文件 “…” collapse; breadcrumb glass bar (tool collision partially unresolved).
- 编辑 test entry (`TAIJI_START_SCREEN=editor`), glass text area, toolbar glass buttons.
- 多任务 palette header/shadow/ring, inset thumbnail, glass X chip.
- Toast/`tr()` re-entrancy fix (A), preserved toast deadline (B), empty-toast guard (C).
  Verified with log: `[toast] len=30 shown obj=yes` twice after rebuild, then toast expired.
- Modal panel scaling cap A applied: `ui_modal_panel()` caps scale at 1.25 and clamps to
  0.62W/0.78H (0.85W/0.90H for help/choice/mapping/control); logs
  `[modal] type=<n> panel=WxH`.
- Confirm-with-empty-text guard C applied: logs `[modal] confirm without text`, installs
  default title/body before building.

## Half-done / broken
- Modal audit E was interrupted mid-capture. The loop reached `smb_share`; `/tmp/mo-*.png`
  and `/tmp/mo-*.log` are on the device but were NOT pulled into `docs/screenshots/`.
  No full 17-row audit table exists.
- Modal D (help two-column measured grid) NOT fixed. Help still renders one long label;
  column overlap remains.
- Modal B content-sized heights only exist for confirm/power (pre-existing); choice,
  roots, smb_share, gamepad, editor_help were not re-measured.
- MODAL_CHOICE zero-options guard was NOT implemented (no `choice_count` field exists;
  guard block removed).
- Wallpaper aurora-dark redesign was NOT started. `wallpaper_pixel()` is unchanged
  (dark themes still flat gradient + two accent glows).
- 商店 top tabs are still the side rail, not measured chips; only refresh/search got
  glass icon buttons.
- Files tool collision at 1920 is improved but not fully measured.

## Next
1. Pull `/tmp/mo-*.png` + logs, build the 17-modal audit table from `[modal] panel=...`
   lines, then fix B/D per failing type.
2. Implement aurora-dark wallpaper per the user's spec (light path untouched,
   `TGD_WALLPAPER`/`TGD_WALLPAPER_FILE` overrides must keep working).
3. Re-capture required deep/paper/compact screenshots.

## Test hooks left in the binary (env only)
- `TAIJI_TEST_MODAL=search|text|confirm|choice|menu|roots|mapping|help|editor_help|scan|app|control|power|gamepad|smb_share|detail|oobe_date`
- `TAIJI_TEST_TOAST=1` (shows a deterministic toast + rebuild after 1.5 s)
- `TAIJI_TEST_CMDS=<file>` (token stream)
- `TAIJI_START_SCREEN=apps|favorites|recent|games|store|files|gallery|overview|editor`
- `TAIJI_EDITOR_FILE=<path>` (default `/tmp/taiji-editor-demo.txt`)
- `TGD_DUMP_RECT=1` (layout rect log), `TGD_DUMP_BLUR`, `TGD_WALLPAPER[_FILE]`
- Debug `[tree]`/`TGD_DUMP_TREE` and `TGD_DUMP_SHARP` were removed.

## Screenshot capture UX amendment (NOT implemented — parked)

The capture-button feature and this amended OSD UX are not implemented. GATE 1
failed (7 modal types render the wrong dialog, roots dead space 36 px,
oobe_date no panel, 640 wallpaper stats not certifiable, no bake-ms log), and the
instruction was to stop at the first failing gate. No script/hotkeyd/OSD/gallery
code for capture was added.

Parked spec (file-based, no EVIOCGRAB, B read-only):
- short press -> screenshot -> bottom-right 260x170 (H-scaled) glass card with
  thumbnail + "截图已保存", 12 px margins.
- capture again while visible -> preview anchored bottom-right, hint
  "B 关闭 / 截图键返回"; capture again -> new shot + thumb card.
- B dismisses; no grab, B still reaches foreground app.
- timeouts: thumb 5 s, preview 20 s; reset on interaction.
- plumbing: `$XDG_RUNTIME_DIR/taiji/shot_event`
  (png, thumb, counter, "new"|"resume"), `osd_state` ("thumb"|"preview"|"hidden"),
  `osd_dismiss` (counter).
- helper: `scripts/taiji-screenshot` -> `$XDG_PICTURES_DIR/Screenshots`,
  thumbnail `$XDG_RUNTIME_DIR/taiji/thumbs/shot-*.png`, grim with framebuffer
  fallback, failure log in `$XDG_RUNTIME_DIR/taiji/logs/screenshot.log`.
- gallery SCREEN_GALLERY must list shots newest-first, paginate, viewer, X delete,
  poll directory <=1/s, compact 640 fit.

Blocked by: GATE 1 failure + stop rule; then GATE 2/3/4.
