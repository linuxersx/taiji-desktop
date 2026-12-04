# Taiji UI kit

`src/main/ui_kit.{h,c}` is the single place to change shared LVGL styling.
Do not re-declare colours, radii, glass bodies, rows, pills, sliders or toggles
inside a screen file — use the kit.

## Design tokens

`extern const UikTokens uik;`

| Token | Meaning |
| --- | --- |
| `bg`, `card_top`, `card_bot` | glass sheet / card gradient |
| `row`, `pill` | list row and unselected pill bodies |
| `text`, `subtext`, `dim` | typography levels |
| `accent`, `accent2`, `ok`, `warn` | state colours |
| `line`, `shadow` | hairline and bottom shade |
| `radius_panel/card/row/pill/chip` | geometry |

Change a token once; every screen that uses the kit follows. The desktop's
presenter-drawn focus ring lives in `src/present/presenter_*.cpp` and uses the
same 160 ms ease-out timing as the control overlay.

## Components

| Function | Use |
| --- | --- |
| `uik_box` | rounded rectangle base (no border, not clickable) |
| `uik_label` | single-line ellipsised label with explicit box |
| `uik_set_text` | update label text |
| `uik_divider` | hairline separator |
| `uik_glass_panel` | glass sheet body + 1 px rim |
| `uik_glass_card` | card with vertical gradient, top sheen, bottom shade |
| `uik_style_glass_card` | apply the card material to an existing object |
| `uik_list` | vertical scroll container with hidden idle scrollbar |
| `uik_row` | list row with selected/unselected body |
| `uik_pill` | mode chip with centred label |
| `uik_slider` | track/fill/knob; returns the transparent hit target |
| `uik_toggle` | switch-style chip with centred label |
| `uik_focus_marker` | invisible control the animated ring can follow |

## Rules

0. **Project rule (AGENTS.md): every LVGL element is drawn with this kit.** If
   something is missing, add a component here first, then use it.
1. A new visual constant goes in `UikTokens`, never inline in a screen.
2. A new repeated widget composition goes in `ui_kit.c` first.
3. Click/tap registration stays with the caller (`uik_slider`/`uik_toggle`
   return the clickable object).
4. The control overlay (`control_overlay.c`) already consumes the kit; the
   hidden in-app control panel and the remaining page widgets should be moved
   to it as they are touched.
5. Ring colour/flow timing belongs to the presenter / overlay ring, not to the
   kit — the kit only builds the widgets.
