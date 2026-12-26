// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_UI_GLASS_COMPONENTS_H
#define TAIJI_UI_GLASS_COMPONENTS_H

#include <lvgl.h>

struct App;

/* ── Reusable liquid-glass components ───────────────────────────────────────
 * Every helper here draws the same material as the home screen: a baked,
 * blurred backdrop, a translucent tint, a 1 px rim and (optionally) a soft
 * shadow.  Pages should compose these instead of hand-rolling colours, so the
 * whole UI stays visually consistent.
 *
 * Focus: the flowing rainbow frame is rendered by the presenter, not by these
 * widgets.  Components only carry geometry; the page reports the focused
 * widget through ui_report_focus_widget().
 */

/* Card / panel: rounded rect with the glass bake. */
lv_obj_t *ui_comp_card(lv_obj_t *parent, int x, int y, int w, int h, int radius);

/* List row: translucent rounded rect, 10 px radius by default, neutral rim.
 * `focused` only tweaks the rim opacity; the frame comes from the presenter. */
lv_obj_t *ui_comp_row(lv_obj_t *parent, int x, int y, int w, int h, int radius);

/* Pill: perfectly round chip (platform filters, category tabs, ...). */
lv_obj_t *ui_comp_pill(lv_obj_t *parent, int x, int y, int w, int h);

/* Round icon button. */
lv_obj_t *ui_comp_icon_button(lv_obj_t *parent, int x, int y, int d,
                              const char *symbol, lv_event_cb_t cb, void *user_data);

/* Primary action pill (accent gradient, white label). */
lv_obj_t *ui_comp_primary(lv_obj_t *parent, int x, int y, int w, int h,
                          const char *text);

/* Section label ("游戏" / "应用" / ...): small caps in text3 with a hairline. */
void ui_comp_section(lv_obj_t *parent, const char *text, int x, int y, int w);

/* Framed page: sidebar + title/search/status + a content slot with the shared
 * footer bar.  `build` is called with app->ui.root pointing at the slot. */
void ui_comp_page(struct App *app, const char *title,
                  void (*build)(struct App *app));

/* Settings row: transparent clickable row with a left title and a
 * right-aligned value (48 % of the width).  Returns the row object. */
lv_obj_t *ui_comp_setting_row(lv_obj_t *parent, int x, int y, int w, int h,
                              const char *title, const lv_font_t *title_font,
                              const char *value, const lv_font_t *value_font,
                              bool value_accent);

/* Category tab: transparent clickable strip with a centred label and an
 * accent underline when selected.  Returns the tab object. */
lv_obj_t *ui_comp_tab(lv_obj_t *parent, int x, int y, int w, int h,
                      const char *text, const lv_font_t *font, bool selected);

/* Report the widget that owns the flowing focus frame. */
void ui_report_focus_widget(lv_obj_t *widget);

/* ── Action-bar bits ────────────────────────────────────────────────────────
 * The bottom action bar looks identical on the home screen and on every framed
 * page.  These helpers are the single source of that look; coordinates are in
 * physical pixels relative to `parent` (the bar object).
 */

/* Which controller family a backend controller name belongs to. */
typedef enum {
    UI_PAD_GENERIC = 0,
    UI_PAD_PS,
    UI_PAD_XBOX,
    UI_PAD_SWITCH,
    UI_PAD_STEAM,
} UiPadKind;

UiPadKind ui_pad_kind(const char *controller_name);

/* Round controller badge: brand gradients + the matching white glyph
 * (PlayStation / Xbox / Nintendo Switch, generic gamepad otherwise). */
lv_obj_t *ui_comp_pad_badge(lv_obj_t *parent, int x, int y, int d,
                            const char *controller_name);

/* Blue "PS" round badge (shorthand for the PlayStation pad badge). */
lv_obj_t *ui_comp_ps_badge(lv_obj_t *parent, int x, int y, int d);

/* Single-letter key badge ("A", "B", "X", "Y"). */
lv_obj_t *ui_comp_key_badge(lv_obj_t *parent, int x, int y, int d, const char *key);

typedef struct {
    const char *controller;   /* detected controller, for the left glyph badge */
    const char *left;         /* left caption: platform name or key hints */
    const char *title;        /* centred page / item title */
    const char *primary_key;  /* optional round key on the right, e.g. "A" */
    const char *primary_text; /* label next to that key, e.g. "启动" */
    int count;                /* right-aligned item count (0 = hidden) */
    lv_event_cb_t on_primary; /* optional tap handler for the primary pill */
    void *primary_user_data;
} UiCompBarContent;

/* Lay the bar contents out.  Returns the title and count labels (may be NULL)
 * so the caller can update them later without rebuilding the bar. */
void ui_comp_bar_content(lv_obj_t *bar, const UiCompBarContent *c,
                         lv_obj_t **out_title, lv_obj_t **out_count);

/* Illuminate the action-bar rim with a soft outer glow (used while the bar
 * shows a selected item/page name in the middle). */
void ui_comp_bar_glow(lv_obj_t *bar, bool on);

#endif /* TAIJI_UI_GLASS_COMPONENTS_H */
