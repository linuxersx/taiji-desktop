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

## App-side glass components

The desktop pages use the older-but-shared glass layer in
`src/main/ui_glass_components.{h,c}`; it is part of the same rule set:

| Component | Use |
| --- | --- |
| `ui_comp_card` | page cards / sheets |
| `ui_comp_row` | settings and list rows |
| `ui_comp_pill` | filters / tabs |
| `ui_comp_icon_button` | round icon actions |
| `ui_comp_primary` | accent primary action |
| `ui_comp_section` | section heading with hairline |
| `ui_comp_page` | framed page + shared footer |
| `ui_comp_setting_row` | settings row (title + right value) |
| `ui_comp_tab` | category tab with selected underline |
| `ui_comp_bar_content` | bottom action bar contents |
| `backdrop_liquid` / `glass` | liquid material bodies used by sidebar/chips/bar |

Settings rows and app category tabs now use `ui_comp_setting_row` /
`ui_comp_tab`; the home sidebar and bottom bar already use `backdrop_liquid`
and `ui_comp_bar_content`. Add new page components here rather than styling a
single screen.

## Deduplicated page elements (last pass)

| Element | Single component | Call sites |
| --- | --- | --- |
| list / settings row | `ui_comp_row` | settings, apps edit, games collections, modal choice lists |
| panel / card | `ui_comp_card` | editor panel, app empty state, modal lists |
| chip / pill | `ui_comp_pill` | games platform chips |
| category tab | `ui_comp_tab` | apps page |
| primary button | `ui_comp_primary` | app empty-state action |
| circular back / nav glyph | `ui_comp_icon_button` | games collection header |
| settings row | `ui_comp_setting_row` | settings page |
| bottom bar | `ui_comp_bar_content` | home + every framed page |
| sidebar entry material | `backdrop_liquid` | desktop rails |

Only the size/radius arguments differ per call site. Content-specific visuals
(game cover art, app icons, controller badges, the floating category-nav disc)
stay separate because they are artwork, not chrome.
