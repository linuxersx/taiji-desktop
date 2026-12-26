// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_UI_KIT_H
#define TAIJI_UI_KIT_H

#include <stdbool.h>
#include <stdint.h>
#include <lvgl.h>
#include "theme.h"

/* Reusable UI kit for the LVGL surfaces (control overlay, OSD, in-app
 * panels).  Everything that used to be copied between screens (box, label,
 * divider, slider, toggle, pill, glass card, list, focus marker) lives here so
 * a visual change is made once.  The GL presenter ring stays in presenter_*;
 * ui_kit only builds widgets. */

typedef struct {
    /* Colours */
    uint32_t bg;        /* sheet body */
    uint32_t card_top;  /* card gradient top */
    uint32_t card_bot;  /* card gradient bottom */
    uint32_t row;       /* list row body */
    uint32_t pill;      /* unselected pill */
    uint32_t white;     /* pure white text (legible over heavy frost) */
    uint32_t text;      /* primary text */
    uint32_t subtext;   /* secondary text */
    uint32_t dim;       /* hints / disabled */
    uint32_t accent;    /* selection */
    uint32_t accent2;   /* secondary highlight */
    uint32_t ok;
    uint32_t warn;
    uint32_t danger;    /* destructive action (delete, factory reset) */
    uint32_t line;      /* hairline */
    uint32_t shadow;    /* dark edge */
    bool light;         /* active palette is a light theme */

    /* Geometry */
    int radius_panel;
    int radius_card;
    int radius_row;
    int radius_pill;
    int radius_chip;
} UikTokens;

extern UikTokens uik;

/* Re-map the kit's colour tokens from the active Taiji theme palette so
 * overlay clients (control centre, dialogs) follow the selected theme. */
void uik_apply_palette(const Palette *pal);

/* Primitives */
lv_obj_t *uik_box(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                  uint32_t color, int opa);
lv_obj_t *uik_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                    uint32_t color, int x, int y, int w, int h);
lv_obj_t *uik_divider(lv_obj_t *parent, int x, int y, int w);
void uik_set_text(lv_obj_t *label, const char *text);

/* Glass material (local approximation on top of the compositor blur) */
lv_obj_t *uik_glass_panel(lv_obj_t *parent, int x, int y, int w, int h,
                          int radius, int tint_opa);
lv_obj_t *uik_glass_card(lv_obj_t *parent, int x, int y, int w, int h);
void uik_style_glass_card(lv_obj_t *card);
/* Flat liquid-glass chip/pill: transparent body, faint theme rim only. */
void uik_style_glass_pill(lv_obj_t *c, int radius);
/* Reset a row/list card to the glass-card recipe without spawning highlight
 * bars (safe to call on every relayout). */
void uik_style_glass_row(lv_obj_t *c);
/* Reference-style glass scrollbar: thin white capsule near the right edge,
 * visible whenever the list can scroll. */
void uik_scrollbar_style(lv_obj_t *obj);

/* List / rows / chips */
lv_obj_t *uik_pane(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                   int tint_opa);
lv_obj_t *uik_detail_pane(lv_obj_t *parent, int x, int y, int w, int h);
lv_obj_t *uik_badge(lv_obj_t *parent, int x, int y, int size, uint32_t color,
                    const char *symbol, const lv_font_t *font);
/* Rounded-square icon tile with a two-colour gradient (iiSU style). */
lv_obj_t *uik_gradient_badge(lv_obj_t *parent, int x, int y, int size,
                             uint32_t c1, uint32_t c2, const char *symbol,
                             const lv_font_t *font);
/* Round brand badge for controller presets: 0 auto, 1 Steam Deck,
 * 2 Switch Pro, 3 Xbox 360, 4 DualSense.  Uses the shared vendor glyphs
 * (assets/images/pad_*.png); auto uses a generic gamepad symbol. */
lv_obj_t *uik_pad_profile_badge(lv_obj_t *parent, int x, int y, int size,
                                int profile_id, const lv_font_t *symbol_font);
lv_obj_t *uik_chevron(lv_obj_t *parent, int x, int y, const lv_font_t *font);

lv_obj_t *uik_list(lv_obj_t *parent, int x, int y, int w, int h);
lv_obj_t *uik_row(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                  bool selected);
lv_obj_t *uik_pill(lv_obj_t *parent, int x, int y, int w, int h,
                   const char *text, const lv_font_t *font, bool selected);

/* Controls.  The slider returns its transparent hit target; the caller
 * attaches its own tap handler (the overlay maps taps to D-pad commands). */
lv_obj_t *uik_slider(lv_obj_t *parent, int x, int y, int w, int pct);
lv_obj_t *uik_toggle(lv_obj_t *parent, int x, int y, int w, int h, bool on,
                     const char *text, const lv_font_t *font);

/* Focus ring target: transparent, borderless marker the presenter/overlay ring
 * can follow without adding a second visible outline. */
lv_obj_t *uik_focus_marker(lv_obj_t *parent, int x, int y, int w, int h,
                           int radius);

#endif
