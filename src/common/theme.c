// SPDX-License-Identifier: GPL-3.0-or-later
#include "theme.h"
#include "util.h"
#include "catalog.h"
#include "src/libs/tiny_ttf/lv_tiny_ttf.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

/* Fonts are read-only data; map them shared instead of copying the 8 MB
 * CJK face into every process's private heap. */
static void *map_asset_readonly(const char *path, size_t *out_size)
{
    if (out_size) *out_size = 0;
    if (!path || !*path) return NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return NULL;
    }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    if (out_size) *out_size = (size_t)st.st_size;
    return p;
}

static void unmap_asset(void *p, size_t size)
{
    if (p && p != MAP_FAILED && size > 0) munmap(p, size);
}

Palette PAL;
lv_font_t *FONT_XS, *FONT_SM, *FONT_MD, *FONT_LG, *FONT_XL, *FONT_XXL, *FONT_HERO, *FONT_CLOCK;
static void *font_data;
static size_t font_data_size;
static void *g_bundled_font_data;
static size_t g_bundled_font_size;
static void *g_theme_font_data;
static size_t g_theme_font_size;
static char g_theme_font_path[1024];
static bool g_fonts_ready;
static float g_last_scale_request = 1.0f;

static ThemeStyle g_style;
static ThemeStyle *g_themes;
static int g_theme_count;

static GlassStyle default_glass(void)
{
    GlassStyle g = {0.5f, 1.12f, 0.025f, 0.80f, 0.30f, 0.06f, 0.12f, 0.0f,
                    1, 0.0f, 1.0f, 0.0f};
    return g;
}

static ShapeStyle default_shape(void)
{
    ShapeStyle s = {28, 14, 0.034f, 0.46f, 0.154f, 220, 340, 350.0f / 390.0f, 96};
    return s;
}

static TypeStyle default_type(void)
{
    TypeStyle t = {0};
    t.scale = 1.0f;
    t.title_tracking = 2.0f;
    return t;
}

static ResponsiveStyle default_resp(void)
{
    ResponsiveStyle r = {720, 640, 480};
    return r;
}

static LayoutUiStyle default_layout_ui(void)
{
    LayoutUiStyle u = {0};
    u.game_lr_collections = true;
    u.home_cols = 4;
    u.home_max_games = 12;
    u.home_cover_gap = 12;
    u.home_dock_radius = 44;
    u.home_show_names = true;
    u.home_tab_h = 68;
    u.home_tab_dot = 16;
    u.home_dock_circle = 126;
    u.home_dock_gap = 22;
    u.page_inset = 42;
    u.page_top_h = 112;
    u.page_gap = 14;
    u.page_radius = 28;
    u.dialog_alpha = 228;
    u.dialog_row_alpha = 225;
    u.control_alpha = 188;
    snprintf(u.home_engine, sizeof(u.home_engine), "switch");
    return u;
}

/* Per-theme glass recipes.  The four built-in colour themes get a glass
 * material that matches their palette instead of one shared recipe:
 *   Deep Space - crisp, cool, transparent dock glass
 *   Paper White - thin, low-wash frosted paper (no blown-out white)
 *   Sunset     - warmer, richer and a little more milky
 *   Forest     - soft, matte, low-contrast green glass */
static GlassStyle builtin_glass(int index)
{
    GlassStyle g = default_glass();
    switch (index) {
    case 0: /* Deep Space */
        g.blur_px = 0.5f;
        g.blur_passes = 1;
        g.saturate = 1.12f;
        g.fill_white = 0.012f;
        g.white_wash = 0.0f;
        g.rim_light = 0.62f;
        g.rim_dark = 0.30f;
        g.inner_shadow = 0.03f;
        g.specular = 0.04f;
        g.lens = 1.0f;
        g.shadow = 0.0f;
        break;
    case 1: /* Paper White */
        g.blur_px = 0.5f;
        g.blur_passes = 1;
        g.saturate = 1.05f;
        g.fill_white = 0.070f;
        g.white_wash = 0.55f;
        g.rim_light = 0.56f;
        g.rim_dark = 0.14f;
        g.inner_shadow = 0.03f;
        g.specular = 0.08f;
        g.lens = 0.60f;
        g.shadow = 0.0f;
        g.blur_boost = 1.90f;
        break;
    case 2: /* Sunset */
        g.blur_px = 0.5f;
        g.blur_passes = 1;
        g.saturate = 1.22f;
        g.fill_white = 0.030f;
        g.white_wash = 0.06f;
        g.rim_light = 0.62f;
        g.rim_dark = 0.32f;
        g.inner_shadow = 0.07f;
        g.specular = 0.16f;
        g.lens = 1.15f;
        g.shadow = 0.0f;
        break;
    case 3: /* Forest */
        g.blur_px = 0.5f;
        g.blur_passes = 1;
        g.saturate = 1.10f;
        g.fill_white = 0.025f;
        g.white_wash = 0.04f;
        g.rim_light = 0.76f;
        g.rim_dark = 0.28f;
        g.inner_shadow = 0.03f;
        g.specular = 0.04f;
        g.lens = 0.85f;
        g.shadow = 0.0f;
        break;
    default:
        break;
    }
    return g;
}

static ThemeStyle make_default(const char *name, Palette p)
{
    ThemeStyle t = {0};
    snprintf(t.name, sizeof(t.name), "%s", name);
    snprintf(t.layout, sizeof(t.layout), "game_desktop");
    t.palette = p;
    t.glass = default_glass();
    t.shape = default_shape();
    t.type = default_type();
    t.responsive = default_resp();
    t.comp.icon_scale = 1.0f;
    t.comp.show_labels = true;
    t.comp.caption_scale = 1.0f;
    t.comp.caption_lines = 1;
    t.comp.show_chips = true;
    t.comp.chip_radius = 0.5f;
    t.comp.title_scale = 1.0f;
    t.comp.search_radius = 0.5f;
    t.comp.show_search = true;
    t.comp.status_clock = true;
    t.comp.status_wifi = true;
    t.comp.status_battery = true;
    t.comp.status_controller = true;
    t.comp.status_volume = true;
    t.comp.status_scale = 1.0f;
    t.comp.bar_hints = true;
    t.comp.anim_ms = 180;
    t.layout_ui = default_layout_ui();
    t.builtin = true;
    return t;
}

static const Palette P_DEEP = {
    .bg = 0xFF0A0C12, .bg_bottom = 0xFF11141E,
    .surface = 0xFF12151F, .card = 0xFF1A1E2A, .card_soft = 0xFF161A24,
    .elevated = 0xFF232838, .text = 0xFFFFFFFF, .text2 = 0xFFFFFFFF, .text3 = 0xFFFFFFFF, .icon_dim = 0xFF64748B,
    .accent = 0xFF4D8BFF, .accent2 = 0xFF00E5FF, .success = 0xFF32E082,
    .warning = 0xFFFFB84C, .danger = 0xFFFF6B6B,
    .border = 0xFF2A3042, .border_focus = 0xFF6EA2FF, .overlay = 0xCC000000,
    .is_light = false,
};
static const Palette P_PAPER = {
    .bg = 0xFFF2F4F7, .bg_bottom = 0xFFE4E9F1,
    .surface = 0xFFFFFFFF, .card = 0xFFFFFFFF, .card_soft = 0xFFF7F9FC,
    .elevated = 0xFFFFFFFF, .text = 0xFF1A1C22, .text2 = 0xFF1A1C22, .text3 = 0xFF1A1C22, .icon_dim = 0xFF9AA3B2,
    .accent = 0xFF3A76F0, .accent2 = 0xFF00B4D8, .success = 0xFF27AE60,
    .warning = 0xFFF5A742, .danger = 0xFFE85D5D,
    .border = 0xFFD8DEE8, .border_focus = 0xFF3A76F0, .overlay = 0x660B1020,
    .is_light = true,
};
static const Palette P_SUNSET = {
    .bg = 0xFF0E0812, .bg_bottom = 0xFF1A0D1E,
    .surface = 0xFF1A101F, .card = 0xFF241526, .card_soft = 0xFF1C1121,
    .elevated = 0xFF32203A, .text = 0xFFFFFFFF, .text2 = 0xFFFFFFFF, .text3 = 0xFFFFFFFF, .icon_dim = 0xFF7D6689,
    .accent = 0xFFFF6B9A, .accent2 = 0xFFFFB84C, .success = 0xFF32E082,
    .warning = 0xFFFFB84C, .danger = 0xFFFF6B6B,
    .border = 0xFF3A2442, .border_focus = 0xFFFF8FB2, .overlay = 0xCC000000,
    .is_light = false,
};
static const Palette P_FOREST = {
    .bg = 0xFF0B120E, .bg_bottom = 0xFF101A14,
    .surface = 0xFF121A15, .card = 0xFF18231C, .card_soft = 0xFF141E18,
    .elevated = 0xFF24352A, .text = 0xFFFFFFFF, .text2 = 0xFFFFFFFF, .text3 = 0xFFFFFFFF, .icon_dim = 0xFF647A6B,
    .accent = 0xFF5DD39E, .accent2 = 0xFFE8C468, .success = 0xFF5DD39E,
    .warning = 0xFFE8C468, .danger = 0xFFFF7070,
    .border = 0xFF2A3B30, .border_focus = 0xFF7BE5B4, .overlay = 0xCC000000,
    .is_light = false,
};

static const char *BUILTIN_NAMES[4] = {
    "深空蓝 / Deep Space", "纸白 / Paper White",
    "落日霓虹 / Sunset", "森林复古 / Forest",
};
static const Palette BUILTIN_PALETTES[4] = {P_DEEP, P_PAPER, P_SUNSET, P_FOREST};

/* ── tiny INI reader ─────────────────────────────────────────────────── */

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static uint32_t parse_color(const char *v, uint32_t fallback)
{
    if (!v || !*v) return fallback;
    if (*v == '#') v++;
    else if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) v += 2;
    unsigned long n = strtoul(v, NULL, 16);
    if (strlen(v) <= 6) return 0xFF000000u | (uint32_t)(n & 0xFFFFFFu);
    return (uint32_t)n;
}

static ThemeSlot *slot_find_arr(ThemeSlot *arr, int *count, const char *name)
{
    for (int i = 0; i < *count; i++)
        if (strcmp(arr[i].name, name) == 0) return &arr[i];
    if (*count >= THEME_MAX_SLOTS) return NULL;
    ThemeSlot *s = &arr[(*count)++];
    memset(s, 0, sizeof(*s));
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->valid = true;
    s->anchor = SLOT_ANCHOR_LEFT;
    s->valign = SLOT_VALIGN_TOP;
    return s;
}

static int slot_int(const char *v, const char *key, int fallback)
{
    const char *p = strstr(v, key);
    if (!p) return fallback;
    p += strlen(key);
    while (*p == ' ' || *p == '=' || *p == ':') p++;
    return atoi(p);
}

static void parse_slot_into(ThemeSlot *s, char *val)
{
    if (!s) return;
    s->is_auto = false;
    s->hidden = false;
    char *v = val;
    while (*v == ' ' || *v == '\t') v++;
    if (strncmp(v, "auto", 4) == 0) { s->is_auto = true; return; }
    if (strncmp(v, "hidden", 6) == 0) { s->hidden = true; return; }
    int n = 0;
    float f[4] = {0, 0, 0, 0};
    char *p = v;
    while (*p && n < 4) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (!*p || isalpha((unsigned char)*p)) break;
        char *end = NULL;
        f[n] = strtof(p, &end);
        if (end == p) break;
        n++;
        p = end;
    }
    s->x = f[0]; s->y = f[1];
    if (n >= 4) { s->w = f[2]; s->h = f[3]; }
    else if (n == 3) { s->w = f[2]; s->h = 0.0f; }
    int mw = slot_int(v, "min_w", slot_int(v, "min=", 0));
    int mh = slot_int(v, "min_h", 0);
    int xw = slot_int(v, "max_w", slot_int(v, "max=", 0));
    int xh = slot_int(v, "max_h", 0);
    s->min_w = mw; s->min_h = mh;
    s->max_w = xw; s->max_h = xh;
    s->min_px = mw; s->max_px = xw;
    if (strstr(v, "anchor=center")) s->anchor = SLOT_ANCHOR_CENTER;
    else if (strstr(v, "anchor=right")) s->anchor = SLOT_ANCHOR_RIGHT;
    else s->anchor = SLOT_ANCHOR_LEFT;
    if (strstr(v, "valign=middle")) s->valign = SLOT_VALIGN_MIDDLE;
    else if (strstr(v, "valign=bottom")) s->valign = SLOT_VALIGN_BOTTOM;
    else s->valign = SLOT_VALIGN_TOP;
}

static void parse_slot(ThemeStyle *t, const char *key, char *val)
{
    parse_slot_into(slot_find_arr(t->slots, &t->slot_count, key), val);
}

static void parse_slot_compact(ThemeStyle *t, const char *key, char *val)
{
    parse_slot_into(slot_find_arr(t->slots_compact, &t->slot_compact_count, key),
                    val);
}

/* ── theme file variables / include support ──────────────────────────── */

typedef struct {
    char name[64];
    char raw[512];
} ThemeVar;

typedef struct {
    ThemeVar v[64];
    int count;
} ThemeVarTable;

static const char *theme_var_lookup(const ThemeVarTable *vt, const char *name,
                                    size_t len)
{
    if (!vt || !name || len == 0) return NULL;
    for (int i = 0; i < vt->count; i++) {
        if (strlen(vt->v[i].name) == len &&
            strncmp(vt->v[i].name, name, len) == 0)
            return vt->v[i].raw;
    }
    return NULL;
}

static void theme_expand_vars(const ThemeVarTable *vt, const char *in,
                              char *out, size_t cap, int depth)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!in) return;
    size_t oi = 0;
    const char *p = in;
    while (*p && oi + 1 < cap) {
        if (p[0] == '$' && p[1] == '{') {
            const char *e = strchr(p + 2, '}');
            if (e) {
                const char *raw = theme_var_lookup(vt, p + 2,
                                                   (size_t)(e - (p + 2)));
                if (raw && depth > 0) {
                    char tmp[512];
                    theme_expand_vars(vt, raw, tmp, sizeof(tmp), depth - 1);
                    for (size_t k = 0; tmp[k] && oi + 1 < cap; k++)
                        out[oi++] = tmp[k];
                } else {
                    size_t n = (size_t)(e + 1 - p);
                    for (size_t k = 0; k < n && oi + 1 < cap; k++)
                        out[oi++] = p[k];
                }
                p = e + 1;
                continue;
            }
        }
        out[oi++] = *p++;
    }
    out[oi] = '\0';
}

static void theme_dirname(const char *path, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!path || !*path) return;
    const char *slash = strrchr(path, '/');
    if (!slash) return;
    size_t n = (size_t)(slash - path);
    if (n == 0) n = 1;
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = '\0';
}

static void theme_resolve_relative(const char *cur_file, const char *val_in,
                                   char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!val_in || !*val_in) return;
    char val[1024];
    snprintf(val, sizeof(val), "%s", val_in);
    if (val[0] == '/') {
        snprintf(out, cap, "%s", val);
        return;
    }
    char dir[1024], cand[2048];
    theme_dirname(cur_file, dir, sizeof(dir));
    if (dir[0]) {
        snprintf(cand, sizeof(cand), "%s/%s", dir, val);
        if (access(cand, R_OK) == 0) {
            snprintf(out, cap, "%s", cand);
            return;
        }
    }
    snprintf(out, cap, "%s", val);
}

static bool theme_file_lookup(const char *cur_file, const char *name_in,
                              char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!name_in || !*name_in) return false;
    char name[PATH_MAX];
    snprintf(name, sizeof(name), "%s", name_in);
    if (name[0] == '/') {
        if (access(name, R_OK) != 0) return false;
        char rp[PATH_MAX];
        if (realpath(name, rp)) snprintf(out, cap, "%s", rp);
        else snprintf(out, cap, "%s", name);
        return true;
    }
    char dir[PATH_MAX];
    theme_dirname(cur_file, dir, sizeof(dir));
    const char *dirs[6];
    int nd = 0;
    if (dir[0]) dirs[nd++] = dir;
    char asset_dir[PATH_MAX];
    const char *root = taiji_asset_root();
    asset_dir[0] = '\0';
    if (root && *root) {
        snprintf(asset_dir, sizeof(asset_dir), "%s/themes", root);
        dirs[nd++] = asset_dir;
    }
    dirs[nd++] = "/usr/share/taiji/themes";
    char home_dir[PATH_MAX];
    const char *home = getenv("HOME");
    home_dir[0] = '\0';
    if (home && *home) {
        snprintf(home_dir, sizeof(home_dir), "%s/.config/taiji/themes", home);
        dirs[nd++] = home_dir;
    }
    char cand[PATH_MAX * 2];
    bool has_ini = false;
    size_t nl = strlen(name);
    if (nl >= 4 && strcmp(name + nl - 4, ".ini") == 0) has_ini = true;
    for (int i = 0; i < nd; i++) {
        if (has_ini)
            snprintf(cand, sizeof(cand), "%s/%s", dirs[i], name);
        else
            snprintf(cand, sizeof(cand), "%s/%s.ini", dirs[i], name);
        if (access(cand, R_OK) == 0) {
            char rp[PATH_MAX];
            if (realpath(cand, rp)) snprintf(out, cap, "%s", rp);
            else snprintf(out, cap, "%s", cand);
            return true;
        }
        if (!has_ini) {
            snprintf(cand, sizeof(cand), "%s/%s", dirs[i], name);
            if (access(cand, R_OK) == 0) {
                char rp[PATH_MAX];
                if (realpath(cand, rp)) snprintf(out, cap, "%s", rp);
                else snprintf(out, cap, "%s", cand);
                return true;
            }
        }
    }
    return false;
}

typedef struct {
    char stack[8][1024];
    int depth;
} ThemeParseCtx;

enum {
    TCOMP_ITEM_H = 0, TCOMP_ICON_SCALE, TCOMP_SHOW_LABELS, TCOMP_ICON_ONLY,
    TCOMP_COLS, TCOMP_ROWS, TCOMP_GAP, TCOMP_CAPTION_SCALE, TCOMP_CAPTION_LINES,
    TCOMP_SHOW_CHIPS, TCOMP_CHIP_H, TCOMP_CHIP_GAP, TCOMP_CHIP_MIN_W,
    TCOMP_CHIP_RADIUS,
    TCOMP_TITLE_SCALE, TCOMP_SEARCH_H, TCOMP_SEARCH_RADIUS, TCOMP_SHOW_SEARCH,
    TCOMP_STATUS_CLOCK, TCOMP_STATUS_WIFI, TCOMP_STATUS_BATTERY,
    TCOMP_STATUS_CONTROLLER, TCOMP_STATUS_VOLUME, TCOMP_STATUS_SCALE,
    TCOMP_BAR_H, TCOMP_BAR_HINTS, TCOMP_ANIM_MS
};
#define TCOMP_BIT(n) (1u << (n))

static void theme_merge_comp(ComponentStyle *dst, const ComponentStyle *src,
                             uint32_t mask)
{
    if (!dst || !src || mask == 0) return;
#define MERGE_COMP(bit, field) \
    do { if (mask & TCOMP_BIT(bit)) dst->field = src->field; } while (0)
    MERGE_COMP(TCOMP_ITEM_H, item_h);
    MERGE_COMP(TCOMP_ICON_SCALE, icon_scale);
    MERGE_COMP(TCOMP_SHOW_LABELS, show_labels);
    MERGE_COMP(TCOMP_ICON_ONLY, icon_only);
    MERGE_COMP(TCOMP_COLS, cols);
    MERGE_COMP(TCOMP_ROWS, rows);
    MERGE_COMP(TCOMP_GAP, gap);
    MERGE_COMP(TCOMP_CAPTION_SCALE, caption_scale);
    MERGE_COMP(TCOMP_CAPTION_LINES, caption_lines);
    MERGE_COMP(TCOMP_SHOW_CHIPS, show_chips);
    MERGE_COMP(TCOMP_CHIP_H, chip_h);
    MERGE_COMP(TCOMP_CHIP_GAP, chip_gap);
    MERGE_COMP(TCOMP_CHIP_MIN_W, chip_min_w);
    MERGE_COMP(TCOMP_CHIP_RADIUS, chip_radius);
    MERGE_COMP(TCOMP_TITLE_SCALE, title_scale);
    MERGE_COMP(TCOMP_SEARCH_H, search_h);
    MERGE_COMP(TCOMP_SEARCH_RADIUS, search_radius);
    MERGE_COMP(TCOMP_SHOW_SEARCH, show_search);
    MERGE_COMP(TCOMP_STATUS_CLOCK, status_clock);
    MERGE_COMP(TCOMP_STATUS_WIFI, status_wifi);
    MERGE_COMP(TCOMP_STATUS_BATTERY, status_battery);
    MERGE_COMP(TCOMP_STATUS_CONTROLLER, status_controller);
    MERGE_COMP(TCOMP_STATUS_VOLUME, status_volume);
    MERGE_COMP(TCOMP_STATUS_SCALE, status_scale);
    MERGE_COMP(TCOMP_BAR_H, bar_h);
    MERGE_COMP(TCOMP_BAR_HINTS, bar_hints);
    MERGE_COMP(TCOMP_ANIM_MS, anim_ms);
#undef MERGE_COMP
}

static void apply_theme_kv(ThemeStyle *t, const char *cur_file,
                           const char *section, const char *key, const char *val)
{
    if (strcmp(section, "theme") == 0 || strcmp(section, "palette") == 0) {
        if (strcmp(key, "name") == 0) snprintf(t->name, sizeof(t->name), "%s", val);
        else if (strcmp(key, "layout") == 0) snprintf(t->layout, sizeof(t->layout), "%s", val);
        else if (strcmp(key, "wallpaper") == 0) {
            char resolved[1024];
            theme_resolve_relative(cur_file, val, resolved, sizeof(resolved));
            snprintf(t->wallpaper, sizeof(t->wallpaper), "%s", resolved);
        } else if (strcmp(key, "lock_wallpaper") == 0) {
            char resolved[1024];
            theme_resolve_relative(cur_file, val, resolved, sizeof(resolved));
            snprintf(t->lock_wallpaper, sizeof(t->lock_wallpaper), "%s", resolved);
        }
    }
    if (strcmp(section, "palette") == 0) {
        if (strcmp(key, "bg") == 0) t->palette.bg = parse_color(val, t->palette.bg);
        else if (strcmp(key, "bg_bottom") == 0) t->palette.bg_bottom = parse_color(val, t->palette.bg_bottom);
        else if (strcmp(key, "surface") == 0) t->palette.surface = parse_color(val, t->palette.surface);
        else if (strcmp(key, "card") == 0) t->palette.card = parse_color(val, t->palette.card);
        else if (strcmp(key, "card_soft") == 0) t->palette.card_soft = parse_color(val, t->palette.card_soft);
        else if (strcmp(key, "elevated") == 0) t->palette.elevated = parse_color(val, t->palette.elevated);
        else if (strcmp(key, "text") == 0) t->palette.text = parse_color(val, t->palette.text);
        else if (strcmp(key, "text2") == 0) t->palette.text2 = parse_color(val, t->palette.text2);
        else if (strcmp(key, "text3") == 0) t->palette.text3 = parse_color(val, t->palette.text3);
        else if (strcmp(key, "icon_dim") == 0) t->palette.icon_dim = parse_color(val, t->palette.icon_dim);
        else if (strcmp(key, "accent") == 0) t->palette.accent = parse_color(val, t->palette.accent);
        else if (strcmp(key, "accent2") == 0) t->palette.accent2 = parse_color(val, t->palette.accent2);
        else if (strcmp(key, "success") == 0) t->palette.success = parse_color(val, t->palette.success);
        else if (strcmp(key, "warning") == 0) t->palette.warning = parse_color(val, t->palette.warning);
        else if (strcmp(key, "danger") == 0) t->palette.danger = parse_color(val, t->palette.danger);
        else if (strcmp(key, "border") == 0) t->palette.border = parse_color(val, t->palette.border);
        else if (strcmp(key, "border_focus") == 0) t->palette.border_focus = parse_color(val, t->palette.border_focus);
        else if (strcmp(key, "overlay") == 0) t->palette.overlay = parse_color(val, t->palette.overlay);
        else if (strcmp(key, "is_light") == 0) t->palette.is_light = atoi(val) != 0;
    } else if (strcmp(section, "glass") == 0) {
        if (strcmp(key, "blur_px") == 0) t->glass.blur_px = strtof(val, NULL);
        else if (strcmp(key, "saturate") == 0) t->glass.saturate = strtof(val, NULL);
        else if (strcmp(key, "fill_white") == 0) t->glass.fill_white = strtof(val, NULL);
        else if (strcmp(key, "rim_light") == 0) t->glass.rim_light = strtof(val, NULL);
        else if (strcmp(key, "rim_dark") == 0) t->glass.rim_dark = strtof(val, NULL);
        else if (strcmp(key, "inner_shadow") == 0) t->glass.inner_shadow = strtof(val, NULL);
        else if (strcmp(key, "specular") == 0) t->glass.specular = strtof(val, NULL);
        else if (strcmp(key, "shadow") == 0) t->glass.shadow = strtof(val, NULL);
        else if (strcmp(key, "blur_passes") == 0) t->glass.blur_passes = atoi(val);
        else if (strcmp(key, "white_wash") == 0) t->glass.white_wash = strtof(val, NULL);
        else if (strcmp(key, "lens") == 0) t->glass.lens = strtof(val, NULL);
        else if (strcmp(key, "blur_boost") == 0) t->glass.blur_boost = strtof(val, NULL);
    } else if (strcmp(section, "shape") == 0) {
        t->has_shape = true;
        if (strcmp(key, "pad") == 0) t->shape.pad = atoi(val);
        else if (strcmp(key, "gap") == 0) t->shape.gap = atoi(val);
        else if (strcmp(key, "radius_panel") == 0) t->shape.radius_panel = strtof(val, NULL);
        else if (strcmp(key, "radius_pill") == 0) t->shape.radius_pill = strtof(val, NULL);
        else if (strcmp(key, "sidebar_ratio") == 0) t->shape.sidebar_ratio = strtof(val, NULL);
        else if (strcmp(key, "sidebar_min_px") == 0) t->shape.sidebar_min_px = atoi(val);
        else if (strcmp(key, "sidebar_max_px") == 0) t->shape.sidebar_max_px = atoi(val);
        else if (strcmp(key, "card_aspect") == 0) t->shape.card_aspect = strtof(val, NULL);
        else if (strcmp(key, "min_card_px") == 0) t->shape.min_card_px = atoi(val);
    } else if (strcmp(section, "type") == 0) {
        if (strcmp(key, "font") == 0) {
            char resolved[1024];
            theme_resolve_relative(cur_file, val, resolved, sizeof(resolved));
            snprintf(t->type.font, sizeof(t->type.font), "%s", resolved);
        }
        else if (strcmp(key, "scale") == 0) t->type.scale = strtof(val, NULL);
        else if (strcmp(key, "title_tracking") == 0) t->type.title_tracking = strtof(val, NULL);
    } else if (strcmp(section, "responsive") == 0) {
        t->has_responsive = true;
        if (strcmp(key, "compact_below_h") == 0) t->responsive.compact_below_h = atoi(val);
        else if (strcmp(key, "min_width") == 0) t->responsive.min_width = atoi(val);
        else if (strcmp(key, "min_height") == 0) t->responsive.min_height = atoi(val);
    } else if (strcmp(section, "sidebar") == 0) {
        if (strcmp(key, "item_h") == 0) { t->comp.item_h = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_ITEM_H); }
        else if (strcmp(key, "icon_scale") == 0) { t->comp.icon_scale = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_ICON_SCALE); }
        else if (strcmp(key, "show_labels") == 0) { t->comp.show_labels = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_SHOW_LABELS); }
        else if (strcmp(key, "icon_only") == 0) { t->comp.icon_only = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_ICON_ONLY); }
    } else if (strcmp(section, "grid") == 0) {
        if (strcmp(key, "cols") == 0) { t->comp.cols = atoi(val); t->comp_mask |= TCOMP_BIT(TCOMP_COLS); }
        else if (strcmp(key, "rows") == 0) { t->comp.rows = atoi(val); t->comp_mask |= TCOMP_BIT(TCOMP_ROWS); }
        else if (strcmp(key, "gap") == 0) { t->comp.gap = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_GAP); }
        else if (strcmp(key, "caption_scale") == 0) { t->comp.caption_scale = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_CAPTION_SCALE); }
        else if (strcmp(key, "caption_lines") == 0) { t->comp.caption_lines = atoi(val); t->comp_mask |= TCOMP_BIT(TCOMP_CAPTION_LINES); }
    } else if (strcmp(section, "chips") == 0) {
        if (strcmp(key, "show") == 0) { t->comp.show_chips = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_SHOW_CHIPS); }
        else if (strcmp(key, "height") == 0) { t->comp.chip_h = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_CHIP_H); }
        else if (strcmp(key, "gap") == 0) { t->comp.chip_gap = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_CHIP_GAP); }
        else if (strcmp(key, "min_width") == 0) { t->comp.chip_min_w = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_CHIP_MIN_W); }
        else if (strcmp(key, "radius") == 0) { t->comp.chip_radius = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_CHIP_RADIUS); }
    } else if (strcmp(section, "header") == 0) {
        if (strcmp(key, "title_scale") == 0) { t->comp.title_scale = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_TITLE_SCALE); }
        else if (strcmp(key, "show_search") == 0) { t->comp.show_search = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_SHOW_SEARCH); }
        else if (strcmp(key, "search_h") == 0) { t->comp.search_h = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_SEARCH_H); }
        else if (strcmp(key, "search_radius") == 0) { t->comp.search_radius = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_SEARCH_RADIUS); }
    } else if (strcmp(section, "status") == 0) {
        if (strcmp(key, "clock") == 0) { t->comp.status_clock = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_STATUS_CLOCK); }
        else if (strcmp(key, "wifi") == 0) { t->comp.status_wifi = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_STATUS_WIFI); }
        else if (strcmp(key, "battery") == 0) { t->comp.status_battery = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_STATUS_BATTERY); }
        else if (strcmp(key, "controller") == 0) { t->comp.status_controller = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_STATUS_CONTROLLER); }
        else if (strcmp(key, "volume") == 0) { t->comp.status_volume = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_STATUS_VOLUME); }
        else if (strcmp(key, "scale") == 0) { t->comp.status_scale = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_STATUS_SCALE); }
    } else if (strcmp(section, "bar") == 0) {
        if (strcmp(key, "height") == 0) { t->comp.bar_h = strtof(val, NULL); t->comp_mask |= TCOMP_BIT(TCOMP_BAR_H); }
        else if (strcmp(key, "hints") == 0) { t->comp.bar_hints = atoi(val) != 0; t->comp_mask |= TCOMP_BIT(TCOMP_BAR_HINTS); }
    } else if (strcmp(section, "effects") == 0) {
        if (strcmp(key, "anim_ms") == 0) { t->comp.anim_ms = atoi(val); t->comp_mask |= TCOMP_BIT(TCOMP_ANIM_MS); }
    } else if (strcmp(section, "layout") == 0) {
        LayoutUiStyle *u = &t->layout_ui;
        if (strcmp(key, "flat_ui") == 0) u->flat_ui = atoi(val) != 0;
        else if (strcmp(key, "page_flat") == 0) u->page_flat = atoi(val) != 0;
        else if (strcmp(key, "dialog_flat") == 0) u->dialog_flat = atoi(val) != 0;
        else if (strcmp(key, "power_flat") == 0) u->power_flat = atoi(val) != 0;
        else if (strcmp(key, "compact_game_header") == 0) u->compact_game_header = atoi(val) != 0;
        else if (strcmp(key, "game_x_menu") == 0) u->game_x_menu = atoi(val) != 0;
        else if (strcmp(key, "game_y_search") == 0) u->game_y_search = atoi(val) != 0;
        else if (strcmp(key, "game_lr_collections") == 0) u->game_lr_collections = atoi(val) != 0;
        else if (strcmp(key, "home_show_tabs") == 0) u->home_show_tabs = atoi(val) != 0;
        else if (strcmp(key, "home_dock_panel") == 0) u->home_dock_panel = atoi(val) != 0;
        else if (strcmp(key, "home_show_names") == 0) u->home_show_names = atoi(val) != 0;
        else if (strcmp(key, "no_sidebar_preview") == 0) u->no_sidebar_preview = atoi(val) != 0;
        else if (strcmp(key, "hide_bottom_bar") == 0) u->hide_bottom_bar = atoi(val) != 0;
        else if (strcmp(key, "home_tab_h") == 0) u->home_tab_h = atoi(val);
        else if (strcmp(key, "home_tab_dot") == 0) u->home_tab_dot = atoi(val);
        else if (strcmp(key, "home_dock_circle") == 0) u->home_dock_circle = atoi(val);
        else if (strcmp(key, "home_dock_gap") == 0) u->home_dock_gap = atoi(val);
        else if (strcmp(key, "page_inset") == 0) u->page_inset = atoi(val);
        else if (strcmp(key, "page_top_h") == 0) u->page_top_h = atoi(val);
        else if (strcmp(key, "page_gap") == 0) u->page_gap = atoi(val);
        else if (strcmp(key, "page_radius") == 0) u->page_radius = atoi(val);
        else if (strcmp(key, "home_cols") == 0) u->home_cols = atoi(val);
        else if (strcmp(key, "home_max_games") == 0) u->home_max_games = atoi(val);
        else if (strcmp(key, "home_cover_gap") == 0) u->home_cover_gap = atoi(val);
        else if (strcmp(key, "home_dock_radius") == 0) u->home_dock_radius = atoi(val);
        else if (strcmp(key, "dialog_alpha") == 0) u->dialog_alpha = atoi(val);
        else if (strcmp(key, "dialog_row_alpha") == 0) u->dialog_row_alpha = atoi(val);
        else if (strcmp(key, "control_alpha") == 0) u->control_alpha = atoi(val);
        else if (strcmp(key, "home_engine") == 0) snprintf(u->home_engine, sizeof(u->home_engine), "%s", val);
        else if (strcmp(key, "themes") == 0) {
            u->theme_count = 0;
            char *save = NULL;
            for (char *tok = strtok_r((char *)val, ",", &save);
                 tok && u->theme_count < 8;
                 tok = strtok_r(NULL, ",", &save)) {
                char *tt = trim(tok);
                if (!*tt) continue;
                snprintf(u->themes[u->theme_count++], sizeof(u->themes[0]), "%s", tt);
            }
        }
    } else if (strcmp(section, "slots") == 0) {
        parse_slot(t, key, (char *)val);
    } else if (strcmp(section, "slots.compact") == 0) {
        parse_slot_compact(t, key, (char *)val);
    }
}

static bool parse_theme_file_inner(const char *path, ThemeStyle *io, bool top,
                                   ThemeParseCtx *ctx)
{
    char *data = read_file(path, NULL);
    if (!data) return false;
    char canon[PATH_MAX];
    if (!realpath(path, canon)) snprintf(canon, sizeof(canon), "%s", path);
    for (int i = 0; i < ctx->depth; i++) {
        if (strcmp(ctx->stack[i], canon) == 0) {
            fprintf(stderr, "[theme] include cycle skipped: %s\n", path);
            free(data);
            return true;
        }
    }
    if (ctx->depth >= 8) {
        fprintf(stderr, "[theme] include depth limit at: %s\n", path);
        free(data);
        return false;
    }
    snprintf(ctx->stack[ctx->depth++], 1024, "%s", canon);

    ThemeVarTable vt;
    memset(&vt, 0, sizeof(vt));
    char includes[8][512];
    int include_n = 0;
    char extends[8][512];
    int extends_n = 0;

    char *first = strdup(data);
    if (first) {
        char section[32] = "theme";
        char *save = NULL;
        for (char *line = strtok_r(first, "\r\n", &save); line;
             line = strtok_r(NULL, "\r\n", &save)) {
            char *s = trim(line);
            if (!*s || *s == '#' || *s == ';') continue;
            if (*s == '[') {
                char *e = strchr(s, ']');
                if (e) {
                    *e = 0;
                    snprintf(section, sizeof(section), "%s", trim(s + 1));
                }
                continue;
            }
            char *eq = strchr(s, '=');
            if (!eq) continue;
            *eq = 0;
            char *key = trim(s);
            char *val = trim(eq + 1);
            char *cm = strchr(val, ';');
            if (cm) *cm = 0;
            val = trim(val);
            if (strcmp(section, "vars") == 0) {
                if (vt.count < 64 && key[0]) {
                    snprintf(vt.v[vt.count].name, sizeof(vt.v[vt.count].name),
                             "%s", key);
                    snprintf(vt.v[vt.count].raw, sizeof(vt.v[vt.count].raw),
                             "%s", val);
                    vt.count++;
                }
            } else if (strcmp(section, "theme") == 0) {
                if (strcmp(key, "include") == 0 || strcmp(key, "extends") == 0) {
                    bool ext = strcmp(key, "extends") == 0;
                    char (*arr)[512] = ext ? extends : includes;
                    int *cnt = ext ? &extends_n : &include_n;
                    char expanded[512];
                    theme_expand_vars(&vt, val, expanded, sizeof(expanded), 8);
                    char *sv = NULL;
                    for (char *tok = strtok_r(expanded, ",", &sv); tok;
                         tok = strtok_r(NULL, ",", &sv)) {
                        char *tt = trim(tok);
                        if (*tt && *cnt < 8) {
                            snprintf(arr[*cnt], 512, "%s", tt);
                            (*cnt)++;
                        }
                    }
                }
            }
        }
        free(first);
    }

    for (int i = 0; i < include_n + extends_n; i++) {
        const char *name = i < include_n ? includes[i] : extends[i - include_n];
        char resolved[1024];
        if (theme_file_lookup(path, name, resolved, sizeof(resolved))) {
            parse_theme_file_inner(resolved, io, false, ctx);
        } else {
            fprintf(stderr, "[theme] %s: include not found: %s\n", path, name);
        }
    }

    char *second = strdup(data);
    if (second) {
        char section[32] = "theme";
        char *save = NULL;
        for (char *line = strtok_r(second, "\r\n", &save); line;
             line = strtok_r(NULL, "\r\n", &save)) {
            char *s = trim(line);
            if (!*s || *s == '#' || *s == ';') continue;
            if (*s == '[') {
                char *e = strchr(s, ']');
                if (e) {
                    *e = 0;
                    snprintf(section, sizeof(section), "%s", trim(s + 1));
                }
                continue;
            }
            char *eq = strchr(s, '=');
            if (!eq) continue;
            *eq = 0;
            char *key = trim(s);
            char *val = trim(eq + 1);
            char *cm = strchr(val, ';');
            if (cm) *cm = 0;
            val = trim(val);
            if (strcmp(section, "vars") == 0) continue;
            if (strcmp(section, "theme") == 0 &&
                (strcmp(key, "include") == 0 || strcmp(key, "extends") == 0))
                continue;
            char expanded[1024];
            theme_expand_vars(&vt, val, expanded, sizeof(expanded), 8);
            apply_theme_kv(io, path, section, key, expanded);
        }
        free(second);
    }
    free(data);
    ctx->depth--;
    if (top && !io->name[0]) {
        const char *base = strrchr(path, '/');
        snprintf(io->name, sizeof(io->name), "%.120s", base ? base + 1 : path);
        char *dot = strrchr(io->name, '.');
        if (dot) *dot = 0;
    }
    return true;
}

static bool parse_theme_file(const char *path, ThemeStyle *out)
{
    ThemeStyle t = make_default("", P_DEEP);
    t.builtin = false;
    snprintf(t.path, sizeof(t.path), "%s", path);
    ThemeParseCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    if (!parse_theme_file_inner(path, &t, true, &ctx)) return false;
    if (!t.name[0]) {
        const char *base = strrchr(path, '/');
        snprintf(t.name, sizeof(t.name), "%.120s", base ? base + 1 : path);
        char *dot = strrchr(t.name, '.');
        if (dot) *dot = 0;
    }
    *out = t;
    if (getenv("TAIJI_THEME_DEBUG"))
        fprintf(stderr,
                "[theme] file %s -> name='%s' layout='%s' engine='%s' wp='%s' font='%s'\n",
                path, t.name, t.layout, t.layout_ui.home_engine, t.wallpaper,
                t.type.font);
    return true;
}

static void theme_push(const ThemeStyle *t)
{
    /* The same .ini may be installed in both assets/themes and
     * /usr/share/taiji/themes.  Keep one entry per name, with the later
     * (user/higher-priority) copy replacing the earlier one. */
    if (t && !t->builtin) {
        for (int i = 4; i < g_theme_count; i++) {
            if (strcmp(g_themes[i].name, t->name) == 0) {
                g_themes[i] = *t;
                return;
            }
        }
    }
    ThemeStyle *n = realloc(g_themes, sizeof(*g_themes) * (size_t)(g_theme_count + 1));
    if (!n) return;
    g_themes = n;
    g_themes[g_theme_count++] = *t;
}

static void scan_dir(const char *dir)
{
    if (!dir || !*dir) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 4, ".ini") != 0) continue;
        char path[768];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        ThemeStyle t;
        if (parse_theme_file(path, &t)) theme_push(&t);
        else fprintf(stderr, "[theme] ignoring malformed theme: %s\n", path);
    }
    closedir(d);
}

static void scan_dir_once(const char *dir, char seen[][768], int *seen_count)
{
    if (!dir || !*dir) return;
    char canon[PATH_MAX];
    if (realpath(dir, canon) == NULL) canon[0] = '\0';
    char key[768];
    snprintf(key, sizeof(key), "%s", canon[0] ? canon : dir);
    for (int i = 0; i < *seen_count; i++)
        if (strcmp(seen[i], key) == 0) return;
    if (*seen_count >= 8) return;
    snprintf(seen[*seen_count], 768, "%s", key);
    (*seen_count)++;
    scan_dir(dir);
}

void theme_reload_files(void)
{
    free(g_themes);
    g_themes = NULL;
    g_theme_count = 0;
    for (int i = 0; i < 4; i++) {
        ThemeStyle t = make_default(BUILTIN_NAMES[i], BUILTIN_PALETTES[i]);
        t.glass = builtin_glass(i);
        theme_push(&t);
    }
    char dir[768];
    char seen[8][768];
    int seen_count = 0;
    /* The asset root is often /usr/share/taiji itself, so "themes" and
     * /usr/share/taiji/themes are the same directory.  Scanning it twice
     * duplicated every theme and layout entry. */
    const char *asset = taiji_asset_root();
    if (asset && *asset) {
        snprintf(dir, sizeof(dir), "%s/themes", asset);
        scan_dir_once(dir, seen, &seen_count);
    }
    scan_dir_once("/usr/share/taiji/themes", seen, &seen_count);
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(dir, sizeof(dir), "%s/.config/taiji/themes", home);
        scan_dir_once(dir, seen, &seen_count);
    }
}

const ThemeStyle *theme_style(void) { return &g_style; }

static int g_current_preset;
int theme_current_preset(void) { return g_current_preset; }

static void theme_sync_font(const ThemeStyle *style);

void theme_apply_style(const ThemeStyle *style)
{
    if (!style) return;
    g_style = *style;
    PAL = style->palette;
    if (getenv("TAIJI_THEME_DEBUG"))
        fprintf(stderr,
                "[theme] apply name='%s' layout='%s' engine='%s' wallpaper='%s' font='%s' anim=%d\n",
                style->name, style->layout, style->layout_ui.home_engine,
                style->wallpaper, style->type.font, style->comp.anim_ms);
    if (g_fonts_ready) theme_sync_font(style);
}

int theme_theme_count(void) { return g_theme_count; }

const ThemeStyle *theme_theme_at(int index)
{
    if (index < 0 || index >= g_theme_count) index = 0;
    return g_theme_count > 0 ? &g_themes[index] : &g_style;
}

int theme_find(const char *value)
{
    if (!value || !*value) return 0;
    char *end = NULL;
    long n = strtol(value, &end, 10);
    if (end && *end == 0 && n >= 0) return (int)n;
    for (int i = g_theme_count - 1; i >= 0; i--)
        if (strcmp(g_themes[i].name, value) == 0) return i;
    for (int i = 0; i < g_theme_count; i++)
        if (strcmp(g_themes[i].path, value) == 0) return i;
    return -1;
}

void theme_set_preset(int preset)
{
    g_current_preset = preset;
    theme_apply_style(theme_theme_at(preset));
}

void theme_preview_colors(int preset, uint32_t *bg, uint32_t *card,
                          uint32_t *accent)
{
    const ThemeStyle *t = theme_theme_at(preset);
    if (bg) *bg = t->palette.bg;
    if (card) *card = t->palette.card;
    if (accent) *accent = t->palette.accent;
}

const char *theme_preset_name(int preset)
{
    return theme_theme_at(preset)->name;
}

int theme_preset_count(void) { return g_theme_count > 0 ? g_theme_count : 4; }

/* The colour themes the user may pick: 深空蓝 / 纸白 / 落日霓虹 / 森林复古.
 * Layout/variant INI files remain loadable by name but are not listed as
 * separate colour themes. */
int theme_builtin_count(void) { return 4; }

static bool theme_is_layout_preset(const ThemeStyle *t)
{
    if (!t) return false;
    /* Slot-based desktop presets and the standalone home layouts (Switch /
     * iiSU / Desktop) are both selectable in the layout preset list. */
    return t->slot_count > 0 || strcmp(t->layout, "game_desktop") != 0;
}

int theme_layout_count(void)
{
    int n = 0;
    for (int i = theme_builtin_count(); i < g_theme_count; i++)
        if (theme_is_layout_preset(&g_themes[i])) n++;
    return n;
}

const char *theme_layout_name(int index)
{
    int n = 0;
    for (int i = theme_builtin_count(); i < g_theme_count; i++) {
        if (!theme_is_layout_preset(&g_themes[i])) continue;
        if (n++ == index) return g_themes[i].name;
    }
    return "";
}

bool theme_layout_valid(const char *name)
{
    if (!name || !*name) return false;
    for (int i = 0; i < theme_layout_count(); i++)
        if (strcmp(theme_layout_name(i), name) == 0) return true;
    return false;
}

void theme_apply_layout(const char *name)
{
    if (!name || !*name) return;
    int idx = theme_find(name);
    if (idx < 0) return;
    const ThemeStyle *src = theme_theme_at(idx);
    if (!theme_is_layout_preset(src)) return;
    ThemeStyle t = g_style;
    snprintf(t.layout, sizeof(t.layout), "%s", src->layout);
    if (src->has_shape) t.shape = src->shape;
    if (src->has_responsive) t.responsive = src->responsive;
    theme_merge_comp(&t.comp, &src->comp, src->comp_mask);
    t.comp_mask |= src->comp_mask;
    t.layout_ui = src->layout_ui;
    t.slot_count = src->slot_count;
    memcpy(t.slots, src->slots, sizeof(t.slots));
    t.slot_compact_count = src->slot_compact_count;
    memcpy(t.slots_compact, src->slots_compact, sizeof(t.slots_compact));
    theme_apply_style(&t);
}

static int theme_all_color_count(void)
{
    int n = 0;
    for (int i = 0; i < g_theme_count; i++)
        if (i < 4 || !theme_is_layout_preset(&g_themes[i])) n++;
    return n;
}

static int theme_all_color_index(int index)
{
    if (index < 0) return -1;
    int n = 0;
    for (int i = 0; i < g_theme_count; i++) {
        if (i < 4 || !theme_is_layout_preset(&g_themes[i])) {
            if (n == index) return i;
            n++;
        }
    }
    return -1;
}

int theme_allowed_count(void)
{
    const ThemeStyle *st = theme_style();
    int n = st ? st->layout_ui.theme_count : 0;
    if (n < 0) n = 0;
    if (n == 1 && st && strcmp(st->layout_ui.themes[0], "all") == 0)
        return theme_all_color_count();
    if (n > 8) n = 8;
    return n;
}

int theme_allowed_preset(int index)
{
    const ThemeStyle *st = theme_style();
    if (!st) return 0;
    if (index < 0 || index >= theme_allowed_count()) return 0;
    if (st->layout_ui.theme_count == 1 &&
        strcmp(st->layout_ui.themes[0], "all") == 0) {
        int idx = theme_all_color_index(index);
        return idx >= 0 ? idx : 0;
    }
    const char *t = st->layout_ui.themes[index];
    if (!t) return 0;
    if (strcmp(t, "dark") == 0) return 0;
    if (strcmp(t, "light") == 0) return 1;
    if (strcmp(t, "sunset") == 0) return 2;
    if (strcmp(t, "forest") == 0) return 3;
    char *end = NULL;
    long n = strtol(t, &end, 10);
    if (end && *end == 0) {
        if (n < 0 || n >= g_theme_count) n = 0;
        return (int)n;
    }
    int idx = theme_find(t);
    return idx >= 0 ? idx : 0;
}

const char *theme_allowed_label(int index)
{
    const ThemeStyle *st = theme_style();
    if (!st || index < 0 || index >= theme_allowed_count()) return "深色";
    if (st->layout_ui.theme_count == 1 &&
        strcmp(st->layout_ui.themes[0], "all") == 0)
        return theme_preset_name(theme_allowed_preset(index));
    const char *t = st->layout_ui.themes[index];
    if (!t) return "深色";
    if (strcmp(t, "dark") == 0) return "深色";
    if (strcmp(t, "light") == 0) return "浅色";
    int idx = theme_find(t);
    if (idx >= 0 && idx < g_theme_count) return g_themes[idx].name;
    return theme_preset_name(theme_allowed_preset(index));
}

int theme_allowed_index_of(int preset)
{
    int n = theme_allowed_count();
    for (int i = 0; i < n; i++)
        if (theme_allowed_preset(i) == preset) return i;
    return -1;
}

int theme_allowed_preset_for(int preset)
{
    int n = theme_allowed_count();
    if (n <= 0) return preset;
    if (theme_allowed_index_of(preset) >= 0) return preset;
    /* Keep light/dark polarity when switching layouts. */
    bool want_light = preset == 1;
    for (int i = 0; i < n; i++) {
        int p = theme_allowed_preset(i);
        if ((p == 1) == want_light) return p;
    }
    return theme_allowed_preset(0);
}

#define MAX_SYMBOL_FONTS 16
static lv_font_t *g_symbol_fonts[MAX_SYMBOL_FONTS];
static int g_symbol_font_count;
static void *symbol_font_data;
static size_t symbol_font_size;

static lv_font_t *montserrat_for_px(int px)
{
    if (px <= 12) return (lv_font_t *)&lv_font_montserrat_12;
    if (px <= 14) return (lv_font_t *)&lv_font_montserrat_14;
    if (px <= 16) return (lv_font_t *)&lv_font_montserrat_16;
    if (px <= 20) return (lv_font_t *)&lv_font_montserrat_20;
    if (px <= 24) return (lv_font_t *)&lv_font_montserrat_24;
    if (px <= 28) return (lv_font_t *)&lv_font_montserrat_28;
    if (px <= 32) return (lv_font_t *)&lv_font_montserrat_32;
    if (px <= 40) return (lv_font_t *)&lv_font_montserrat_40;
    return (lv_font_t *)&lv_font_montserrat_48;
}

/* TaijiCJK is a compact CJK subset without geometric symbols.  Use a system
 * symbol font as a middle fallback so PlayStation's triangle and friends render
 * instead of showing missing-glyph boxes. */
static lv_font_t *make_symbol_font(int px)
{
    static const char *paths[] = {
        "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansSymbols2-Regular.ttf",
        NULL,
    };
    if (!symbol_font_data) {
        char *asset = asset_path("fonts/TaijiButtons.ttf");
        if (asset) {
            symbol_font_data = map_asset_readonly(asset, &symbol_font_size);
            free(asset);
            if (symbol_font_data)
                fprintf(stderr, "[taiji] using bundled button symbol font\n");
        }
        for (int i = 0; !symbol_font_data && paths[i]; i++) {
            symbol_font_data = map_asset_readonly(paths[i], &symbol_font_size);
            if (symbol_font_data)
                fprintf(stderr, "[taiji] using system symbol font: %s\n", paths[i]);
        }
    }
    if (!symbol_font_data) return NULL;
    return lv_tiny_ttf_create_data_ex(symbol_font_data, symbol_font_size, px,
                                      LV_FONT_KERNING_NONE, 512);
}

static void destroy_symbol_fonts(void)
{
    for (int i = 0; i < g_symbol_font_count; i++)
        lv_tiny_ttf_destroy(g_symbol_fonts[i]);
    g_symbol_font_count = 0;
}

static lv_font_t *make_font(int px)
{
    if (!font_data) return (lv_font_t *)&lv_font_montserrat_16;
    lv_font_t *f = lv_tiny_ttf_create_data_ex(font_data, font_data_size, px,
                                              LV_FONT_KERNING_NONE, 512);
    if (!f) return (lv_font_t *)&lv_font_montserrat_16;
    lv_font_t *symbols = make_symbol_font(px);
    if (symbols) {
        symbols->fallback = montserrat_for_px(px);
        f->fallback = symbols;
        if (g_symbol_font_count < MAX_SYMBOL_FONTS)
            g_symbol_fonts[g_symbol_font_count++] = symbols;
    } else {
        /* Keep LVGL symbol glyphs in proportion to the CJK text size. */
        f->fallback = montserrat_for_px(px);
    }
    return f;
}

static float g_font_scale = 0.0f;

static void destroy_font(lv_font_t *f)
{
    if (f && font_data && f != &lv_font_montserrat_16) {
        lv_tiny_ttf_destroy(f);
    }
}

float theme_current_scale(void) { return g_font_scale; }

void theme_set_scale(float scale)
{
    g_last_scale_request = scale;
    if (g_style.type.scale > 0.05f) scale *= g_style.type.scale;
    if (scale < 0.70f) scale = 0.70f;
    if (scale > 4.50f) scale = 4.50f;
    if (fabsf(scale - g_font_scale) < 0.01f && FONT_XS) return;
    g_font_scale = scale;

    destroy_symbol_fonts();
    destroy_font(FONT_XS);
    destroy_font(FONT_SM);
    destroy_font(FONT_MD);
    destroy_font(FONT_LG);
    destroy_font(FONT_XL);
    destroy_font(FONT_XXL);
    destroy_font(FONT_HERO);
    destroy_font(FONT_CLOCK);

    if (!font_data) {
        FONT_XS = (lv_font_t *)&lv_font_montserrat_12;
        FONT_SM = (lv_font_t *)&lv_font_montserrat_14;
        FONT_MD = (lv_font_t *)&lv_font_montserrat_16;
        FONT_LG = (lv_font_t *)&lv_font_montserrat_20;
        FONT_XL = (lv_font_t *)&lv_font_montserrat_28;
        FONT_XXL = (lv_font_t *)&lv_font_montserrat_32;
        FONT_HERO = (lv_font_t *)&lv_font_montserrat_48;
        FONT_CLOCK = FONT_HERO;
        return;
    }

    int base[] = {12, 14, 17, 21, 28, 38, 52};
    lv_font_t **out[] = {&FONT_XS, &FONT_SM, &FONT_MD, &FONT_LG, &FONT_XL, &FONT_XXL, &FONT_HERO};
    for (int i = 0; i < 7; i++) {
        int px = (int)lroundf((float)base[i] * scale);
        if (px < 9) px = 9;
        if (px > 240) px = 240;
        *out[i] = make_font(px);
    }
    int clock_px = (int)lroundf(64.0f * scale);
    if (clock_px < 9) clock_px = 9;
    if (clock_px > 280) clock_px = 280;
    FONT_CLOCK = make_font(clock_px);
}

static void theme_sync_font(const ThemeStyle *style)
{
    if (!g_fonts_ready) return;
    const char *want = (style && style->type.font[0]) ? style->type.font : "";
    if (strcmp(want, g_theme_font_path) == 0) return;
    void *data = NULL;
    size_t size = 0;
    if (want[0]) {
        data = map_asset_readonly(want, &size);
        if (!data)
            fprintf(stderr, "[theme] custom font not readable: %s\n", want);
    }
    void *old_theme_font_data = g_theme_font_data;
    size_t old_theme_font_size = g_theme_font_size;
    g_theme_font_data = data;
    g_theme_font_size = size;
    if (data) {
        font_data = data;
        font_data_size = size;
    } else {
        font_data = g_bundled_font_data;
        font_data_size = g_bundled_font_size;
    }
    /* Even a failed custom font is cached by requested path; otherwise every
     * theme_apply_style() call would retry the read and rebuild all fonts. */
    snprintf(g_theme_font_path, sizeof(g_theme_font_path), "%s", want);
    g_font_scale = 0.0f;
    theme_set_scale(g_last_scale_request);
    if (old_theme_font_data) unmap_asset(old_theme_font_data, old_theme_font_size);
}

int theme_anim_ms(int base_ms)
{
    if (base_ms <= 0) return base_ms;
    int base = g_style.comp.anim_ms;
    if (base <= 0) base = 180;
    int ms = (int)lroundf((float)base_ms * (float)base / 180.0f);
    if (ms < 1) ms = 1;
    if (ms > 5000) ms = 5000;
    return ms;
}

void theme_init(void)
{
    theme_reload_files();
    theme_set_preset(0);
    char *font_path = asset_path("fonts/TaijiCJK.ttf");
    size_t len = 0;
    font_data = map_asset_readonly(font_path, &len);
    if (!font_data) {
        /* The asset root resolution can be wrong when the binary is copied out
         * of the tree; try the usual install locations before giving up. */
        static const char *const font_fallbacks[] = {
            "/usr/share/taiji/assets/fonts/TaijiCJK.ttf",
            "/usr/local/share/taiji/assets/fonts/TaijiCJK.ttf",
            "assets/fonts/TaijiCJK.ttf",
            "../assets/fonts/TaijiCJK.ttf",
        };
        for (size_t i = 0; i < sizeof(font_fallbacks) / sizeof(font_fallbacks[0]); i++) {
            font_data = map_asset_readonly(font_fallbacks[i], &len);
            if (font_data) {
                fprintf(stderr, "[taiji] font fallback used: %s\n", font_fallbacks[i]);
                break;
            }
        }
    }
    if (!font_data) {
        fprintf(stderr, "[taiji] font missing: %s (Chinese text will not render)\n", font_path);
    } else {
        font_data_size = len;
    }
    free(font_path);
    g_bundled_font_data = font_data;
    g_bundled_font_size = font_data_size;
    g_theme_font_data = NULL;
    g_theme_font_size = 0;
    g_theme_font_path[0] = '\0';
    g_last_scale_request = 1.0f;
    g_fonts_ready = true;
    g_font_scale = 0.0f;
    FONT_XS = FONT_SM = FONT_MD = FONT_LG = FONT_XL = FONT_XXL = FONT_HERO = FONT_CLOCK = NULL;
    theme_set_scale(1.0f);
}

uint32_t platform_accent(const char *id)
{
    static const uint32_t colors[] = {
        0xFF4D8BFF, 0xFF00E5FF, 0xFF32E082, 0xFFFFB84C,
        0xFFFF6B9A, 0xFFB388FF, 0xFF64FFDA, 0xFFFF8A65,
    };
    uint32_t h = fnv1a(id ? id : "");
    return colors[h % (sizeof(colors) / sizeof(colors[0]))];
}
