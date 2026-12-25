// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_THEME_H
#define TAIJI_THEME_H

#include <stdint.h>
#include <stdbool.h>
#include <lvgl.h>

typedef struct {
    uint32_t bg;
    uint32_t bg_bottom;
    uint32_t surface;
    uint32_t card;
    uint32_t card_soft;
    uint32_t elevated;
    uint32_t text;
    uint32_t text2;
    uint32_t text3;
    uint32_t icon_dim;  /* status/icon "inactive" grey; never used for text */
    uint32_t accent;
    uint32_t accent2;
    uint32_t success;
    uint32_t warning;
    uint32_t danger;
    uint32_t border;
    uint32_t border_focus;
    uint32_t overlay;
    bool is_light;
} Palette;

/* Data-driven glass recipe. All values are used by the desktop backdrop. */
typedef struct {
    float blur_px;      /* downsample / blur radius (sub-pixel allowed) */
    float saturate;     /* colour boost */
    float fill_white;   /* milkiness 0..1 (light presets) */
    float rim_light;    /* top-left specular rim */
    float rim_dark;     /* bottom edge shade */
    float inner_shadow; /* 0..1 */
    float specular;     /* radial highlight */
    float shadow;       /* panel drop shadow 0..1 */
    int blur_passes;    /* 1..3 box-blur iterations */
    float white_wash;   /* extra milk wash factor on top of fill_white */
    float lens;         /* rim-lens displacement multiplier */
    float blur_boost;   /* extra frosted blur (mip levels) for this theme */
} GlassStyle;

typedef struct {
    int pad;
    int gap;
    float radius_panel;
    float radius_pill;
    float sidebar_ratio;
    int sidebar_min_px;
    int sidebar_max_px;
    float card_aspect;  /* height / width */
    int min_card_px;
} ShapeStyle;

typedef struct {
    char font[256];
    float scale;
    float title_tracking;
} TypeStyle;

/* Fine-grained knobs for the desktop components.  Every value is optional:
 * zero / false means "derive from shape + responsive as before". */
typedef struct {
    /* sidebar */
    float item_h;         /* fraction of H, 0 = auto */
    float icon_scale;     /* 1.0 = default */
    bool show_labels;     /* standard tier */
    bool icon_only;       /* force the compact icon rail */
    /* app / game grid */
    int cols;             /* 0 = auto from width */
    int rows;             /* 0 = auto from height */
    float gap;            /* px at 1080p reference, 0 = shape.gap */
    float caption_scale;  /* 1.0 = default */
    int caption_lines;    /* 1 or 2 */
    /* platform chips */
    bool show_chips;
    float chip_h;         /* fraction of H, 0 = auto */
    float chip_gap;       /* fraction of W */
    float chip_min_w;     /* fraction of W */
    float chip_radius;    /* 0.5 = pill */
    /* header */
    float title_scale;    /* 1.0 = default */
    float search_h;       /* fraction of H, 0 = auto */
    float search_radius;  /* 0.5 = pill */
    bool show_search;
    /* status cluster */
    bool status_clock, status_wifi, status_battery, status_controller, status_volume;
    float status_scale;
    /* action bar */
    float bar_h;          /* fraction of H, 0 = auto */
    bool bar_hints;
    /* motion */
    int anim_ms;
} ComponentStyle;

typedef struct {
    int compact_below_h;
    int min_width;
    int min_height;
} ResponsiveStyle;

/* Declarative layout presentation tokens loaded from the layout preset's
 * [layout] section.  Layout plugins, shared pages and the overlay clients all
 * read these instead of hard-coding Switch/iiSU/Desktop behaviour. */
typedef struct {
    bool flat_ui;             /* flat shell: pages / popups / no liquid glass */
    bool page_flat;           /* full-screen flat page frame */
    bool dialog_flat;         /* semi-transparent flat dialogs */
    bool power_flat;          /* power menu uses the flat dialog skin */
    bool compact_game_header; /* game library: compact header, no inner title */
    bool game_x_menu;         /* game library X opens the game options menu */
    bool game_y_search;       /* game library Y opens search */
    bool game_lr_collections; /* game library LB/RB cycles collections */
    bool home_show_tabs;      /* home top platform tab strip */
    bool home_dock_panel;     /* home dock inside one rounded panel */
    bool home_show_names;     /* show selected game title above cover */
    bool no_sidebar_preview;  /* pages have no desktop main-menu preview tier */
    bool hide_bottom_bar;     /* page hints live in header, no bottom bar */
    int home_tab_h;
    int home_tab_dot;
    int home_dock_circle;
    int home_dock_gap;
    int page_inset;           /* page corner inset at 1080p */
    int page_top_h;           /* page title bar height at 1080p */
    int page_gap;             /* gap below page title bar */
    int page_radius;          /* panel corner radius */
    int home_cols;            /* covers visible per row */
    int home_max_games;       /* max games listed before all-games tile */
    int home_cover_gap;       /* minimum cover gap */
    int home_dock_radius;     /* dock rounded panel radius */
    int dialog_alpha;         /* flat dialog panel opacity 0..255 */
    int dialog_row_alpha;     /* flat dialog row opacity 0..255 */
    int control_alpha;        /* flat control-centre panel opacity */
    char home_engine[24];     /* declarative home profile: switch | iisu | desktop */
    int theme_count;          /* allowed colour themes for this layout (0 = legacy all) */
    char themes[8][128];      /* tokens or full colour theme names */
} LayoutUiStyle;

/* Named layout slots: fractions of the window with optional px clamps. */
typedef enum { SLOT_ANCHOR_LEFT = 0, SLOT_ANCHOR_CENTER, SLOT_ANCHOR_RIGHT } SlotAnchor;
typedef enum { SLOT_VALIGN_TOP = 0, SLOT_VALIGN_MIDDLE, SLOT_VALIGN_BOTTOM } SlotValign;

typedef struct {
    char name[24];
    float x, y, w, h;
    int min_px, max_px;      /* legacy shorthands for min_w/max_w */
    int min_w, min_h, max_w, max_h;
    SlotAnchor anchor;
    SlotValign valign;
    bool valid;
    bool is_auto;            /* "auto" = largest remaining rectangle */
    bool hidden;             /* "hidden" = do not build */
} ThemeSlot;

#define THEME_MAX_SLOTS 8

typedef struct {
    char name[128];
    char layout[32];
    Palette palette;
    GlassStyle glass;
    ShapeStyle shape;
    TypeStyle type;
    ResponsiveStyle responsive;
    ComponentStyle comp;
    LayoutUiStyle layout_ui;
    ThemeSlot slots[THEME_MAX_SLOTS];
    int slot_count;
    ThemeSlot slots_compact[THEME_MAX_SLOTS];
    int slot_compact_count;
    char wallpaper[1024];      /* optional theme background image */
    char lock_wallpaper[1024]; /* optional lock-screen background image */
    char path[1024];    /* .ini path, empty for compiled-in presets */
    bool builtin;
    /* Presence bits so a layout preset only overlays fields it really sets. */
    uint32_t comp_mask;
    bool has_shape;
    bool has_responsive;
} ThemeStyle;

extern Palette PAL;

extern lv_font_t *FONT_XS;
extern lv_font_t *FONT_SM;
extern lv_font_t *FONT_MD;
extern lv_font_t *FONT_LG;
extern lv_font_t *FONT_XL;
extern lv_font_t *FONT_XXL;
extern lv_font_t *FONT_HERO;
extern lv_font_t *FONT_CLOCK;

void theme_init(void);
void theme_set_scale(float scale);
float theme_current_scale(void);
/* Scale a transition duration by the active theme's [effects] anim_ms
 * (180 ms = neutral/default). */
int theme_anim_ms(int base_ms);
void theme_set_preset(int preset);
int theme_current_preset(void);
const char *theme_preset_name(int preset);
int theme_preset_count(void);
int theme_builtin_count(void);
/* Layout presets are the .ini themes that define [slots]. */
int theme_layout_count(void);
const char *theme_layout_name(int index);
bool theme_layout_valid(const char *name);
/* Overlay only the layout fields of a preset, keeping the colour theme. */
void theme_apply_layout(const char *name);
void theme_preview_colors(int preset, uint32_t *bg, uint32_t *card, uint32_t *accent);
uint32_t platform_accent(const char *platform_id);

/* Data-driven theme API. */
const ThemeStyle *theme_style(void);
void theme_apply_style(const ThemeStyle *style);
int theme_theme_count(void);
const ThemeStyle *theme_theme_at(int index);
/* Resolve config.ini theme= (index 0..3 for built-ins, or a name / ini path). */
int theme_find(const char *name_or_index);
void theme_reload_files(void);
/* Layout-scoped colour theme list (from [layout] themes=dark,light). */
int theme_allowed_count(void);
int theme_allowed_preset(int index);
const char *theme_allowed_label(int index);
int theme_allowed_index_of(int preset);
int theme_allowed_preset_for(int preset);

#endif
