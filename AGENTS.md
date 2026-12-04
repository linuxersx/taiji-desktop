# Taiji UI rules

All LVGL interface code must be drawn with the shared component kit in
`src/main/ui_kit.{h,c}`.

- Never introduce a colour, radius, glass body, row, pill, slider, toggle,
  badge or label style directly in a screen file.
- If the component you need does not exist, add it to the kit first, then use
  it from the screen.
- Visual changes (tokens, radii, colours, component geometry) are made in
  `ui_kit.c` / `ui_kit.h` only. Do not patch individual screens for style.
- The animated focus ring is presenter/overlay code, not a widget; keep its
  timing and colours there, but build the widget it follows with
  `uik_focus_marker`.
- See `docs/UI_KIT.md` for the component list.
