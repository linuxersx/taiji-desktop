# TASK 1 — CJK glyph scale fix (glass3c)

## Root cause: condensed face, not a uniformly small raster

At 1920x1080 with `ui_scale_auto=1` the UI is 150 %, so `FONT_SM` is
requested at **32 px**. The bundled face is ZCOOL QingKe HuangYou:

| metric | value |
|---|---|
| `unitsPerEm` | 1000 |
| `ascender` | 880 |
| `descender` | -120 |
| `lineGap` | 0 |
| U+8FD9 `advanceWidth` | 765 |
| U+8FD9 bbox | (49, -104) … (717, 814) |
| ink width | 668/1000 em = **0.668 em** |
| ink height | 918/1000 em = **0.918 em** |

At px = 32 the face produces `box_h = 32` (the em height already fills the
line) but only `box_w = 23` (0.719 of px) because the glyphs are designed
0.668 em wide. This is a **condensed** face, not a face rasterised 1.35× too
small. Increasing the raster px uniformly would have produced `box_h ≈ 44`
in a 32 px line and clipped/overlapped every row. The fix therefore compensates
on X only, keeping the requested Y size and `line_h` exactly as before:

```
x_stretch = 0.90 / 0.668 = 1.347
```

Only CJK ideographs are stretched (U+3400–U+9FFF, U+F900–U+FAFF,
U+20000–U+2FFFF); Latin and punctuation keep their original metrics.
`line_height` and `base_line` are not modified.

## Probe numbers, 1920x1080, `FONT_SM`

Before (`TGD_CJK_XSTRETCH=1`) and after (automatic):

| glyph | px | box_w b/a | box_h | adv_w b/a | ofs_x b/a | ink_ratio b/a | line_h |
|---|---:|---:|---:|---:|---:|---:|---:|
| U+8FD9 这 | 32 | **23 → 30** | 32 | **26 → 33** | 1 → 2 | **0.719 → 0.938** | 32 |
| U+73BB 玻 | 32 | **23 → 30** | 32 | **26 → 33** | 1 → 2 | **0.719 → 0.938** | 32 |
| U+6587 文 | 32 | **24 → 31** | 32 | **27 → 34** | 1 → 2 | **0.750 → 0.969** | 32 |
| U+3002 。 | 32 | 7 → 7 | 32 | 24 → 24 | 1 → 1 | 0.219 | 32 |

Totals for the full sample “这是一个玻璃面板中的文本编辑区。”:

| | before | after |
|---|---:|---:|
| `sum_adv_w` | 415 | 520 |
| `lv_txt_get_size().x` | 415 | 520 |
| `line_h` | 32 | 32 |

After values satisfy the acceptance checks:

* `box_w = 30 ≥ 0.9 × 32 = 28.8`
* `adv_w = 33 ≥ box_w + 2 = 32`
* `adv_w` is the em advance after compensation: `round(765 × 32/1000 × 1.347) = 33`
* `lv_txt_get_size()` still equals the sum of advances exactly (520 = 520).

Probe command:

```sh
TGD_FONT_PROBE=2 TAIJI_WINDOW=1920x1080 \
  xvfb-run -a -s "-screen 0 1920x1080x24" ./build/taiji-game-desktop
# add TGD_CJK_XSTRETCH=1 to reproduce the old numbers
```

## Visual crops (3x, nearest-neighbour)

* `docs/screenshots/glass3c-editor-line-before-after-1920-3x.png`
  — top = before, bottom = after, identical crop.
* `docs/screenshots/glass3c-editor-line-1920-3x.png` — after only.
* `docs/screenshots/glass3c-editor-vs-sidebar-1920-3x.png`
  — sidebar 收藏 (left) and editor line (right), same 3x scale.
* `docs/screenshots/glass3c-editor-line-640-3x.png` — 640x480 compact crop.
* Full pages: `glass3c-editor-1920-deep.png`,
  `glass3c-editor-640-deep.png`, `glass3c-fav-1920-deep.png`,
  `glass3c-fav-detail-1920-deep.png`, `glass3c-settings-1920-deep.png`,
  `glass3c-store-1920-deep.png`.

Measured ink runs in the 1920 3x crop: CJK blocks went from **66 px to 87 px**
(22 → 29 device px) while inter-glyph gaps stayed at **12 px** (4 device px).
No pair is connected.

Note: the sidebar label is drawn with `FONT_MD` (one typographic step above the
editor’s `FONT_SM`), so it is intentionally ~36 px wide versus the editor’s
~30 px. The editor now matches the other `FONT_SM` body text and no longer
reads as a miniature face.

## No line-height regressions

A/B captured from the same binary with `TGD_CJK_XSTRETCH=1` (before) and
automatic (after). Row ink bands are pixel-identical:

Settings rows (x 780–1830, y 250–900), before = after:

```
(250,306) (315,339) (368,402) (432,466) (496,530)
(560,594) (624,658) (688,722) (752,786) (816,850)
```

收藏 card/caption bands (x 390–620, y 180–480), before = after:

```
(180,185) (201,363) (370,399)
```

The settings screenshot also matches the pre-change
`glass3-rail-settings-1920-deep.png` band-for-band, confirming neither the
font edit nor the capture changed row heights.

## Files changed

* `third_party/lvgl/src/font/tiny_ttf/lv_tiny_ttf.c`
  * per-font `x_stretch` derived from the U+8FD9 ink width (target 0.90 em)
  * per-glyph CJK flag; X-only scale used for bitmap box, draw, advance and
    kerning width
  * `line_height` / `base_line` untouched
  * `TGD_CJK_XSTRETCH` diagnostic override (`1` = old condensed face)
  * `[font-metrics]` stbtt metric dump when `TGD_FONT_PROBE=2`
* `docs/screenshots/glass3c-*` and this report.
