// SPDX-License-Identifier: GPL-3.0-or-later
#include "taiji_mum.h"
#include "pm_gpu.h"
#include "pm_stage.h"
#include "pm_catalog.h"
#include "pm_media.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <set>
#include <vector>

namespace pm {
namespace palette {
uint32_t g_platform_accent[4] = {0x7C5CFF, 0xB45CFF, 0x5CB8FF, 0x46E7FF};
}
}

struct TaijiMum {
    pm::GpuRenderer *gpu = nullptr;
    pm::Stage stage;
    pm::Catalog catalog;
    pm::Media media;
    bool enabled = false;
    int hall_platform = -1;
    int hall_index = 0;
    int loaded_platform = -1;
    int loaded_game = -1;
    int version_index = 0;
    int loaded_version = -1;
    int layout_mode = 1;
    /* Display list: every index the UI sees is an offset into this, not into
     * catalog.all().  Favorites / recent have no catalog source and stay empty. */
    int filter_mode = TAIJI_MUM_FILTER_ALL;
    std::string filter_value;
    std::vector<const pm::GameEntry *> display;
    bool display_ready = false;
    std::set<int64_t> favorites;
    std::string favorites_path;
    std::map<int, std::vector<pm::GenreCount>> facets;
    /* Series row peeks: series name -> games sorted by year, then id. */
    std::map<std::string, std::vector<const pm::GameEntry *>> series_cache;
    /* Publisher rack source: same cache shape for the racks. */
    std::map<std::string, std::vector<const pm::GameEntry *>> publisher_cache;
    struct Thumb {
        std::vector<uint8_t> rgb;
        int w = 0;
        int h = 0;
    };
    /* Key: game id / kind / requested size / effective region.  The old key
     * was only the game id, so whichever size and region decoded first was
     * returned forever (a 640 px cover would silently get the 92 px shelf
     * thumbnail). */
    std::map<std::string, Thumb> thumbs;
    int stat_games = 0, stat_genres = 0, stat_publishers = 0;
    bool stats_ready = false;
    std::vector<uint8_t> front_, back_, spine_, label_, screen_;
    int fw_ = 0, fh_ = 0, bw_ = 0, bh_ = 0, sw_ = 0, sh_ = 0;
    char gpu_name[128] = {0};
};

/* Region wording shared by the shelf eyebrow and the detail version block, so
 * the two can never drift.  Unknown codes stay upper-case Latin. */
static const char *version_region_label(const std::string &region)
{
    if (region == "jp") return "日版";
    if (region == "us") return "美版";
    if (region == "eu") return "欧版";
    if (region == "wor") return "世界版";
    if (region == "de") return "德版";
    if (region == "fr") return "法版";
    if (region == "sp") return "西版";
    if (region == "it") return "意版";
    if (region == "cn") return "国行";
    if (region == "tw") return "台版";
    if (region == "kr") return "韩版";
    if (region == "nl") return "荷版";
    if (region == "ru") return "俄版";
    if (region == "au") return "澳版";
    if (region == "dk") return "丹版";
    if (region.empty()) return "";
    if (region == "unk") return "未知";
    return nullptr; /* caller upper-cases the raw code */
}

static std::string version_label_for(const std::string &region, int rev)
{
    std::string out;
    const char *label = version_region_label(region);
    if (label) {
        out = label;
    } else {
        out = region;
        for (char &c : out)
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    }
    if (rev > 0) {
        if (!out.empty()) out += " • ";
        out += "Rev ";
        out += std::to_string(rev);
    }
    return out;
}

static bool field_for_mode(int mode, pm::CatalogField *field)
{    switch (mode) {
        case TAIJI_MUM_FILTER_GENRE: *field = pm::CatalogField::Genre; return true;
        case TAIJI_MUM_FILTER_PUBLISHER: *field = pm::CatalogField::Publisher; return true;
        case TAIJI_MUM_FILTER_SERIES: *field = pm::CatalogField::Series; return true;
        default: return false;
    }
}

static void ensure_display(TaijiMum *m)
{
    if (!m || m->display_ready) return;
    m->display.clear();
    pm::CatalogField field;
    if (field_for_mode(m->filter_mode, &field)) {
        m->display = m->catalog.filtered_by(field, m->filter_value);
        if (m->filter_mode == TAIJI_MUM_FILTER_SERIES) {
            /* The series shelf reads left-to-right in release order, matching
             * the year plaques under each case. */
            std::stable_sort(m->display.begin(), m->display.end(),
                             [](const pm::GameEntry *a, const pm::GameEntry *b) {
                                 if (a->year != b->year) return a->year < b->year;
                                 return a->id < b->id;
                             });
        }
    } else if (m->filter_mode == TAIJI_MUM_FILTER_ALL) {
        const auto &games = m->catalog.all();
        m->display.reserve(games.size());
        for (const auto &g : games) m->display.push_back(&g);
    } else if (m->filter_mode == TAIJI_MUM_FILTER_FAVORITES) {
        m->display.reserve(m->favorites.size());
        for (const auto &g : m->catalog.all())
            if (m->favorites.count(g.id)) m->display.push_back(&g);
    }
    /* RECENT intentionally resolves to an empty list: the catalog has no
     * play history of its own. */
    m->display_ready = true;
}

static const pm::GameEntry *entry_at(TaijiMum *m, int index)
{
    if (!m || index < 0) return nullptr;
    ensure_display(m);
    if (index >= (int)m->display.size()) return nullptr;
    return m->display[(size_t)index];
}

static void clear_exhibit(TaijiMum *m)
{
    m->front_.clear(); m->back_.clear(); m->spine_.clear();
    m->label_.clear(); m->screen_.clear();
    m->fw_ = m->fh_ = m->bw_ = m->bh_ = m->sw_ = m->sh_ = 0;
    m->stage.set_label_texture(nullptr, 0, 0);
    m->stage.set_screen_texture(nullptr, 0, 0);
    m->stage.set_box_art(nullptr, 0, 0, nullptr, 0, 0, nullptr, 0, 0);
    m->stage.invalidate();
}

static void taiji_mum_load_game(TaijiMum *m)
{
    if (!m || !m->catalog.count()) return;
    ensure_display(m);
    if (m->display.empty()) {
        /* Empty filter (favorites / recent / no match): no stale exhibit. */
        if (m->loaded_game == -1 && m->loaded_platform == m->hall_platform) return;
        m->loaded_game = -1;
        m->loaded_version = -1;
        m->loaded_platform = m->hall_platform;
        clear_exhibit(m);
        return;
    }
    if (m->hall_index < 0) m->hall_index = 0;
    if (m->hall_index >= (int)m->display.size())
        m->hall_index = (int)m->display.size() - 1;
    if (m->loaded_game == m->hall_index && m->loaded_platform == m->hall_platform &&
        m->loaded_version == m->version_index)
        return;
    m->loaded_game = m->hall_index;
    m->loaded_version = m->version_index;
    m->loaded_platform = m->hall_platform;
    const pm::GameEntry &g = *m->display[(size_t)m->hall_index];

    /* The selected version's region drives the media pack folder; a missing
     * folder falls back to the game's preferred region inside path_for(). */
    std::string region_override;
    if (const pm::GameVersion *v = g.version(m->version_index)) {
        if (!v->region.empty()) region_override = v->region;
    }

    m->front_.clear(); m->back_.clear(); m->spine_.clear();
    m->label_.clear(); m->screen_.clear();
    m->fw_ = m->fh_ = m->bw_ = m->bh_ = m->sw_ = m->sh_ = 0;

    auto load = [&](pm::MediaKind kind, std::vector<uint8_t> *out, int *w, int *h) {
        std::string path = m->media.path_for(g, kind, region_override);
        if (path.empty()) return;
        pm::Media::decode_rgba(path, out, w, h);
    };
    load(pm::MediaKind::BoxFront, &m->front_, &m->fw_, &m->fh_);
    load(pm::MediaKind::BoxBack, &m->back_, &m->bw_, &m->bh_);
    load(pm::MediaKind::BoxSpine, &m->spine_, &m->sw_, &m->sh_);
    int lw = 0, lh = 0;
    pm::Media::decode_rgba(m->media.path_for(g, pm::MediaKind::Label, region_override),
                           &m->label_, &lw, &lh);
    m->stage.set_label_texture(m->label_.empty() ? nullptr : m->label_.data(), lw, lh);

    std::string shot = m->media.path_for(g, pm::MediaKind::Screenshot, region_override);
    if (shot.empty()) shot = m->media.path_for(g, pm::MediaKind::Title, region_override);
    int pw = 0, ph = 0;
    if (!shot.empty()) pm::Media::decode_rgba(shot, &m->screen_, &pw, &ph);
    m->stage.set_screen_texture(m->screen_.empty() ? nullptr : m->screen_.data(), pw, ph);

    m->stage.set_box_art(m->front_.empty() ? nullptr : m->front_.data(), m->fw_, m->fh_,
                         m->back_.empty() ? nullptr : m->back_.data(), m->bw_, m->bh_,
                         m->spine_.empty() ? nullptr : m->spine_.data(), m->sw_, m->sh_);
    /* Without box art the case is a dark slab; show the cartridge instead. */
    m->stage.set_exhibit_mode(m->front_.empty() && m->layout_mode == 1 ? 0 : m->layout_mode);
    m->stage.set_show_console(true);
    m->stage.invalidate();
}

TaijiMum *taiji_mum_create(SDL_Window *window, int width, int height,
                           const char *data_dir, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    if (!window) return nullptr;
    TaijiMum *m = new TaijiMum();
    std::string err;
    m->gpu = pm::create_gpu_renderer(pm::GpuApi::Auto, window, &err);
    if (!m->gpu) {
        if (error) std::snprintf(error, error_size, "%s", err.empty() ? "no GPU backend" : err.c_str());
        delete m;
        return nullptr;
    }
    std::snprintf(m->gpu_name, sizeof(m->gpu_name), "%s", m->gpu->name());
    m->stage.set_gpu(m->gpu);
    m->stage.resize(width, height);
    if (data_dir && *data_dir) {
        m->stage.load_models(data_dir);
        m->stage.load_emblems(data_dir);
        std::string db = std::string(data_dir) + "/db/catalog.sqlite";
        std::string cerr;
        if (!m->catalog.open(db, &cerr))
            std::fprintf(stderr, "[taiji-mum] catalog: %s\n", cerr.c_str());
        else
            std::fprintf(stderr, "[taiji-mum] catalog: %d games\n", m->catalog.count());
        char py[1024];
        std::snprintf(py, sizeof(py), "%s/db/pinyin.tsv", data_dir);
        m->catalog.load_pinyin(py);
        const char *media_env = std::getenv("TAIJI_MUM_MEDIA");
        std::string media_root = media_env && *media_env ? media_env
                                                        : std::string(data_dir) + "/media";
        if (m->media.open(media_root))
            std::fprintf(stderr, "[taiji-mum] media: %d files (%s)\n",
                         m->media.files(), media_root.c_str());
    }
    m->stage.set_picker(true, 0);
    m->stage.set_enabled(false);
    return m;
}

void taiji_mum_destroy(TaijiMum *m)
{
    delete m;
}

bool taiji_mum_valid(const TaijiMum *m)
{
    return m && m->gpu;
}

const char *taiji_mum_gpu_name(const TaijiMum *m)
{
    return m ? m->gpu_name : "";
}

void taiji_mum_resize(TaijiMum *m, int width, int height)
{
    if (!m || !m->gpu) return;
    m->gpu->resize(width, height);
    m->stage.resize(width, height);
}

void taiji_mum_set_enabled(TaijiMum *m, bool enabled)
{
    if (!m) return;
    m->enabled = enabled;
    m->stage.set_enabled(enabled);
}

void taiji_mum_set_picker(TaijiMum *m, bool on, int index)
{
    if (!m) return;
    m->stage.set_picker(on, index);
}

void taiji_mum_set_theme_accent(TaijiMum *m, uint32_t accent, uint32_t accent2,
                                uint32_t bg_top, uint32_t bg_bottom)
{
    if (!m) return;
    /* The museum scene reads the same accent table for the halo, floor pool,
     * particles and light shafts; keep it in sync with Taiji's palette. */
    pm::palette::g_platform_accent[0] = accent;
    pm::palette::g_platform_accent[1] = accent;
    pm::palette::g_platform_accent[2] = accent;
    pm::palette::g_platform_accent[3] = accent2;
    pm::StageTheme t;
    t.accent = accent;
    t.accent2 = accent2;
    t.bg_top = bg_top;
    t.bg_bottom = bg_bottom;
    {
        const int r = (int)((bg_top >> 16) & 0xff);
        const int g = (int)((bg_top >> 8) & 0xff);
        const int b = (int)(bg_top & 0xff);
        t.light_bg = (r + g + b) / 3 > 140;
    }
    m->stage.set_theme(t);
}

void taiji_mum_set_media_root(TaijiMum *m, const char *dir)
{
    if (!m) return;
    if (!dir || !*dir) {
        m->media.close();
        return;
    }
    m->loaded_game = -1;
    m->thumbs.clear();
    if (m->media.open(dir))
        std::fprintf(stderr, "[taiji-mum] media: %d files (%s)\n",
                     m->media.files(), dir);
    else
        std::fprintf(stderr, "[taiji-mum] media: missing %s\n", dir);
}

int taiji_mum_game_count(TaijiMum *m)
{
    if (!m) return 0;
    ensure_display(m);
    return (int)m->display.size();
}

bool taiji_mum_game_info(TaijiMum *m, int index, char *title, size_t title_size,
                         int *year, char *genre, size_t genre_size)
{
    const pm::GameEntry *g = entry_at(m, index);
    if (!g) return false;
    if (title && title_size) std::snprintf(title, title_size, "%s", g->title_zh.c_str());
    if (year) *year = g->year;
    if (genre && genre_size) std::snprintf(genre, genre_size, "%s", g->genre_zh.c_str());
    return true;
}

void taiji_mum_select_game(TaijiMum *m, int index)
{
    if (!m) return;
    if (m->hall_index != index) m->version_index = 0;
    m->hall_index = index;
    taiji_mum_load_game(m);
}

void taiji_mum_set_hall(TaijiMum *m, int platform)
{
    if (!m) return;
    if (m->hall_platform != platform) m->stage.reset_view();
    m->hall_platform = platform;
    m->stage.set_picker(false, 0);
    m->stage.set_exhibit_mode(1);
    taiji_mum_load_game(m);
}

void taiji_mum_set_layout(TaijiMum *m, int mode)
{
    if (!m) return;
    m->layout_mode = mode < 0 ? 0 : (mode > 2 ? 2 : mode);
    m->loaded_game = -1;
    if (m->enabled) taiji_mum_load_game(m);
}

bool taiji_mum_game_meta(TaijiMum *m, int index, char *publisher, size_t publisher_size,
                         char *series, size_t series_size)
{
    const pm::GameEntry *g = entry_at(m, index);
    if (!g) return false;

    if (publisher && publisher_size)
        std::snprintf(publisher, publisher_size, "%s", g->publisher_zh.c_str());
    if (series && series_size)
        std::snprintf(series, series_size, "%s", g->series_zh.c_str());
    return true;
}

bool taiji_mum_game_detail(TaijiMum *m, int index, MuseumGameDetail *out)
{
    if (!out) return false;
    std::memset(out, 0, sizeof(*out));
    const pm::GameEntry *g = entry_at(m, index);
    if (!g) return false;

    out->id = g->id;
    std::snprintf(out->title, sizeof(out->title), "%s", g->title_zh.c_str());
    std::snprintf(out->title_en, sizeof(out->title_en), "%s", g->title_en.c_str());
    std::snprintf(out->original_name, sizeof(out->original_name), "%s",
                  g->title_original.c_str());
    std::snprintf(out->series, sizeof(out->series), "%s", g->series_zh.c_str());
    std::snprintf(out->publisher, sizeof(out->publisher), "%s", g->publisher_zh.c_str());
    std::snprintf(out->genres, sizeof(out->genres), "%s", g->genre_zh.c_str());
    const std::string &summary = g->summary_zh.empty() ? g->summary_en : g->summary_zh;
    std::snprintf(out->summary, sizeof(out->summary), "%s", summary.c_str());
    out->year = g->year;

    const int n = g->version_count();
    out->version_count = n > 0 ? n : 1;
    int vi = index == m->hall_index ? m->version_index : 0;
    if (vi < 0) vi = 0;
    if (vi >= out->version_count) vi = out->version_count - 1;
    out->version_index = vi;
    const pm::GameVersion *v = g->version(vi);
    std::string region = v && !v->region.empty() ? v->region : g->region;
    int rev = v ? v->rev : 0;
    std::snprintf(out->region, sizeof(out->region), "%s", region.c_str());
    const std::string label = version_label_for(region, rev);
    std::snprintf(out->version_label, sizeof(out->version_label), "%s", label.c_str());
    out->favorite = m->favorites.count(g->id) > 0 ? 1 : 0;
    out->media_mask = taiji_mum_game_media_mask(m, index);
    return true;
}

int taiji_mum_version_count(TaijiMum *m, int index)
{
    const pm::GameEntry *g = entry_at(m, index);
    if (!g) return 0;
    const int n = g->version_count();
    return n > 0 ? n : 1; /* truncated catalog: treat as a single version */
}

bool taiji_mum_version_info(TaijiMum *m, int index, int version,
                            char *region, size_t region_size, int *rev,
                            char *note, size_t note_size,
                            char *filename, size_t filename_size)
{
    const pm::GameEntry *g = entry_at(m, index);
    if (!g) return false;
    const pm::GameVersion *v = g->version(version);
    if (!v) return false;
    if (region && region_size) std::snprintf(region, region_size, "%s", v->region.c_str());
    if (rev) *rev = v->rev;
    if (note && note_size) std::snprintf(note, note_size, "%s", v->note.c_str());
    if (filename && filename_size)
        std::snprintf(filename, filename_size, "%s", v->nointro_name.c_str());
    return true;
}

int taiji_mum_version(TaijiMum *m)
{
    return m ? m->version_index : 0;
}

void taiji_mum_set_version(TaijiMum *m, int version)
{
    if (!m) return;
    if (version < 0) version = 0;
    m->version_index = version;
    m->loaded_game = -1;
    m->loaded_version = -1;
    if (m->enabled) taiji_mum_load_game(m);
}

int taiji_mum_cycle_version(TaijiMum *m, int index, int dir)
{
    if (!m) return 0;
    const pm::GameEntry *g = entry_at(m, index);
    if (!g) return 0;
    const int n = g->version_count();
    if (n < 2 || dir == 0) return m->version_index;
    int next = (m->version_index + dir) % n;
    if (next < 0) next += n;
    m->hall_index = index;
    m->version_index = next;
    m->loaded_game = -1;
    m->loaded_version = -1;
    if (m->enabled) taiji_mum_load_game(m);
    return next;
}

void taiji_mum_game_title_latin(TaijiMum *m, int index, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    const pm::GameEntry *g = entry_at(m, index);
    if (!g) return;
    const std::string &latin = !g->title_en.empty() ? g->title_en : g->title_original;
    std::snprintf(out, out_size, "%s", latin.empty() ? g->title_zh.c_str() : latin.c_str());
}

bool taiji_mum_series_meta(TaijiMum *m, const char *series_zh, int lang,
                           char *name, size_t name_size,
                           char *summary, size_t summary_size)
{
    if (name && name_size) name[0] = '\0';
    if (summary && summary_size) summary[0] = '\0';
    if (!m || !series_zh || !*series_zh) return false;
    const pm::Lang l = lang == 1 ? pm::Lang::En : pm::Lang::Zh;
    for (const pm::GameEntry &g : m->catalog.all()) {
        if (g.series_zh != series_zh) continue;
        if (name && name_size)
            std::snprintf(name, name_size, "%s", g.series_name(l).c_str());
        if (summary && summary_size)
            std::snprintf(summary, summary_size, "%s", g.series_summary(l).c_str());
        return true;
    }
    return false;
}

/* Favourites file: one catalog game id per line.  Missing/unreadable files are
 * simply an empty set, so the hall stays usable before the first save. */
static void favorites_load(TaijiMum *m)
{
    m->favorites.clear();
    if (m->favorites_path.empty()) return;
    FILE *f = std::fopen(m->favorites_path.c_str(), "r");
    if (!f) return;
    char line[64];
    while (std::fgets(line, sizeof(line), f)) {
        char *end = nullptr;
        const long long id = std::strtoll(line, &end, 10);
        if (end != line && id > 0) m->favorites.insert((int64_t)id);
    }
    std::fclose(f);
}

static void favorites_save(TaijiMum *m)
{
    if (m->favorites_path.empty()) return;
    FILE *f = std::fopen(m->favorites_path.c_str(), "w");
    if (!f) return;
    for (int64_t id : m->favorites) std::fprintf(f, "%lld\n", (long long)id);
    std::fclose(f);
}

void taiji_mum_set_favorites_file(TaijiMum *m, const char *path)
{
    if (!m) return;
    const std::string next = path ? path : "";
    if (next == m->favorites_path) return;
    m->favorites_path = next;
    favorites_load(m);
    if (m->filter_mode == TAIJI_MUM_FILTER_FAVORITES) {
        m->display_ready = false;
        ensure_display(m);
    }
}

bool taiji_mum_game_is_favorite(TaijiMum *m, int index)
{
    const pm::GameEntry *g = entry_at(m, index);
    return g && m->favorites.count(g->id) > 0;
}

int taiji_mum_game_toggle_favorite(TaijiMum *m, int index)
{
    const pm::GameEntry *g = entry_at(m, index);
    if (!g) return -1;
    const bool was = m->favorites.count(g->id) > 0;
    if (was)
        m->favorites.erase(g->id);
    else
        m->favorites.insert(g->id);
    favorites_save(m);
    if (m->filter_mode == TAIJI_MUM_FILTER_FAVORITES) {
        m->display_ready = false;
        ensure_display(m);
        if (m->hall_index >= (int)m->display.size())
            m->hall_index = m->display.empty() ? 0 : (int)m->display.size() - 1;
        if (m->enabled) taiji_mum_load_game(m);
    }
    return was ? 0 : 1;
}

void taiji_mum_set_filter(TaijiMum *m, int mode, const char *value)
{
    if (!m) return;
    std::string next = value ? value : "";
    if (m->filter_mode == mode && m->filter_value == next) return;
    m->filter_mode = mode;
    m->filter_value = std::move(next);
    m->display_ready = false;
    m->hall_index = 0;
    m->version_index = 0;
    m->loaded_game = -1;
    m->loaded_version = -1;
    m->loaded_platform = -1;
    ensure_display(m);
    if (m->enabled) taiji_mum_load_game(m);
}

int taiji_mum_filter_mode(TaijiMum *m)
{
    return m ? m->filter_mode : TAIJI_MUM_FILTER_ALL;
}

const char *taiji_mum_filter_value(TaijiMum *m)
{
    return m ? m->filter_value.c_str() : "";
}

static const std::vector<pm::GenreCount> *facet_for(TaijiMum *m, int mode)
{
    if (!m) return nullptr;
    pm::CatalogField field;
    if (!field_for_mode(mode, &field)) return nullptr;
    auto it = m->facets.find(mode);
    if (it == m->facets.end())
        it = m->facets.emplace(mode, m->catalog.values(field)).first;
    return &it->second;
}

int taiji_mum_filter_value_count(TaijiMum *m, int mode)
{
    const std::vector<pm::GenreCount> *v = facet_for(m, mode);
    return v ? (int)v->size() : 0;
}

bool taiji_mum_filter_value_at(TaijiMum *m, int mode, int index,
                               char *value, size_t value_size, int *count)
{
    const std::vector<pm::GenreCount> *v = facet_for(m, mode);
    if (!v || index < 0 || index >= (int)v->size()) return false;
    const pm::GenreCount &c = (*v)[(size_t)index];
    if (value && value_size) std::snprintf(value, value_size, "%s", c.name.c_str());
    if (count) *count = c.count;
    return true;
}


void taiji_mum_game_stats(TaijiMum *m, int *games, int *genres, int *publishers)
{
    if (!m) return;
    if (!m->stats_ready) {
        std::set<std::string> gs, ps;
        for (const auto &g : m->catalog.all()) {
            if (!g.genre_zh.empty()) gs.insert(g.genre_zh);
            if (!g.publisher_zh.empty()) ps.insert(g.publisher_zh);
        }
        m->stat_games = m->catalog.count();
        m->stat_genres = (int)gs.size();
        m->stat_publishers = (int)ps.size();
        m->stats_ready = true;
    }
    if (games) *games = m->stat_games;
    if (genres) *genres = m->stat_genres;
    if (publishers) *publishers = m->stat_publishers;
}

static bool thumb_for(TaijiMum *m, const pm::GameEntry &g, const std::string &region_override,
                      pm::MediaKind kind, int bw, int bh,
                      std::vector<uint8_t> *rgb, int *ow, int *oh)
{
    std::vector<uint8_t> rgba;
    int fw = 0, fh = 0;
    const std::string path = m->media.path_for(g, kind, region_override);
    if (path.empty() || !pm::Media::decode_rgba(path, &rgba, &fw, &fh)) return false;
    if (fw <= 0 || fh <= 0) return false;
    double s = std::min((double)bw / fw, (double)bh / fh);
    /* Small shelf/facet thumbs still downscale only: their source is larger.
     * The detail page asks for a near-source size, so allow a gentle upscale
     * instead of leaving the art column mostly empty on big screens.  GBA
     * screenshots are 240x160; nearest-neighbour lets the media viewer show
     * them at a readable integer-ish size without inventing detail. */
    const double max_scale =
        (kind == pm::MediaKind::Screenshot || kind == pm::MediaKind::Title) ? 4.0 : 1.6;
    if (s > max_scale) s = max_scale;
    int tw = (int)(fw * s), th = (int)(fh * s);
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    rgb->assign((size_t)tw * th * 3, 0);
    for (int y = 0; y < th; ++y) {
        int sy = y * fh / th;
        for (int x = 0; x < tw; ++x) {
            int sx = x * fw / tw;
            const uint8_t *p = &rgba[((size_t)sy * fw + sx) * 4];
            uint8_t *d = &(*rgb)[((size_t)y * tw + x) * 3];
            d[0] = p[0]; d[1] = p[1]; d[2] = p[2];
        }
    }
    *ow = tw;
    *oh = th;
    return true;
}

/* Cached RGB copy of one art kind. Caller frees. */
static unsigned char *thumb_copy(TaijiMum *m, const pm::GameEntry &g,
                                 const std::string &region_override, pm::MediaKind kind,
                                 int bw, int bh, int *out_w, int *out_h)
{
    char keybuf[192];
    std::snprintf(keybuf, sizeof(keybuf), "%lld/%d/%dx%d/%s", (long long)g.id,
                  (int)kind, bw, bh, region_override.c_str());
    const std::string key = keybuf;
    TaijiMum::Thumb &c = m->thumbs[key];
    if (c.rgb.empty()) {
        if (!thumb_for(m, g, region_override, kind, bw, bh, &c.rgb, &c.w, &c.h)) {
            m->thumbs.erase(key);
            return nullptr;
        }
    }
    unsigned char *out = (unsigned char *)std::malloc(c.rgb.size());
    if (!out) return nullptr;
    std::memcpy(out, c.rgb.data(), c.rgb.size());
    if (out_w) *out_w = c.w;
    if (out_h) *out_h = c.h;
    return out;
}

/* The selected exhibit follows the current version; every other thumb (series
 * peeks, genre flanks, publisher rack) keeps the canonical first version so a
 * rack cannot change while the user cycles the exhibit. */
static std::string art_region(TaijiMum *m, const pm::GameEntry &g, int index)
{
    std::string region;
    if (index == m->hall_index) {
        if (const pm::GameVersion *v = g.version(m->version_index))
            if (!v->region.empty()) region = v->region;
    }
    return region;
}

unsigned char *taiji_mum_game_thumb(TaijiMum *m, int index, int bw, int bh,
                                    int *out_w, int *out_h)
{
    const pm::GameEntry *gp = entry_at(m, index);
    if (!gp) return nullptr;
    return thumb_copy(m, *gp, art_region(m, *gp, index), pm::MediaKind::BoxFront,
                      bw, bh, out_w, out_h);
}

static bool art_kind(int kind, pm::MediaKind *out)
{
    if (kind < TAIJI_MUM_ART_BOX_FRONT || kind > TAIJI_MUM_ART_TITLE) return false;
    *out = (pm::MediaKind)kind;
    return true;
}

unsigned char *taiji_mum_game_art(TaijiMum *m, int index, int kind, int bw, int bh,
                                  int *out_w, int *out_h)
{
    const pm::GameEntry *gp = entry_at(m, index);
    pm::MediaKind media_kind;
    if (!gp || !art_kind(kind, &media_kind)) return nullptr;
    return thumb_copy(m, *gp, art_region(m, *gp, index), media_kind, bw, bh,
                      out_w, out_h);
}

int taiji_mum_game_media_mask(TaijiMum *m, int index)
{
    const pm::GameEntry *gp = entry_at(m, index);
    if (!gp) return 0;
    const std::string region = art_region(m, *gp, index);
    int mask = 0;
    if (!m->media.path_for(*gp, pm::MediaKind::Screenshot, region).empty())
        mask |= MUSEUM_MEDIA_SCREENSHOT;
    if (!m->media.path_for(*gp, pm::MediaKind::Label, region).empty())
        mask |= MUSEUM_MEDIA_LABEL;
    if (!m->media.path_for(*gp, pm::MediaKind::BoxFront, region).empty())
        mask |= MUSEUM_MEDIA_BOX_FRONT;
    return mask;
}

/* Series peek source: all catalog games of `series`, oldest first. */
static std::vector<const pm::GameEntry *> *series_members(TaijiMum *m, const char *series)
{
    if (!m || !series || !*series) return nullptr;
    auto it = m->series_cache.find(series);
    if (it == m->series_cache.end()) {
        std::vector<const pm::GameEntry *> v =
            m->catalog.filtered_by(pm::CatalogField::Series, series);
        std::stable_sort(v.begin(), v.end(),
                         [](const pm::GameEntry *a, const pm::GameEntry *b) {
                             if (a->year != b->year) return a->year < b->year;
                             return a->id < b->id;
                         });
        it = m->series_cache.emplace(series, std::move(v)).first;
    }
    return &it->second;
}

int taiji_mum_series_count(TaijiMum *m, const char *series)
{
    std::vector<const pm::GameEntry *> *v = series_members(m, series);
    return v ? (int)v->size() : 0;
}

bool taiji_mum_series_info(TaijiMum *m, const char *series, int index,
                           char *title, size_t title_size, int *year,
                           char *genre, size_t genre_size)
{
    std::vector<const pm::GameEntry *> *v = series_members(m, series);
    if (!v || index < 0 || index >= (int)v->size()) return false;
    const pm::GameEntry *g = (*v)[(size_t)index];
    if (!g) return false;
    if (title && title_size) std::snprintf(title, title_size, "%s", g->title_zh.c_str());
    if (year) *year = g->year;
    if (genre && genre_size) std::snprintf(genre, genre_size, "%s", g->genre_zh.c_str());
    return true;
}

unsigned char *taiji_mum_series_thumb(TaijiMum *m, const char *series, int index,
                                      int bw, int bh, int *out_w, int *out_h)
{
    std::vector<const pm::GameEntry *> *v = series_members(m, series);
    if (!v || index < 0 || index >= (int)v->size()) return nullptr;
    return thumb_copy(m, *(*v)[(size_t)index], std::string(), pm::MediaKind::BoxFront,
                      bw, bh, out_w, out_h);
}

/* Publisher rack source: all catalog games of `publisher`, oldest first.
 * Same ordering for the selected rack and its frame-edge neighbours. */
static std::vector<const pm::GameEntry *> *publisher_members(TaijiMum *m,
                                                             const char *publisher)
{
    if (!m || !publisher || !*publisher) return nullptr;
    auto it = m->publisher_cache.find(publisher);
    if (it == m->publisher_cache.end()) {
        std::vector<const pm::GameEntry *> v =
            m->catalog.filtered_by(pm::CatalogField::Publisher, publisher);
        std::stable_sort(v.begin(), v.end(),
                         [](const pm::GameEntry *a, const pm::GameEntry *b) {
                             if (a->year != b->year) return a->year < b->year;
                             return a->id < b->id;
                         });
        it = m->publisher_cache.emplace(publisher, std::move(v)).first;
    }
    return &it->second;
}

int taiji_mum_publisher_count(TaijiMum *m, const char *publisher)
{
    std::vector<const pm::GameEntry *> *v = publisher_members(m, publisher);
    return v ? (int)v->size() : 0;
}

unsigned char *taiji_mum_publisher_thumb(TaijiMum *m, const char *publisher, int index,
                                         int bw, int bh, int *out_w, int *out_h)
{
    std::vector<const pm::GameEntry *> *v = publisher_members(m, publisher);
    if (!v || index < 0 || index >= (int)v->size()) return nullptr;
    return thumb_copy(m, *(*v)[(size_t)index], std::string(), pm::MediaKind::BoxFront,
                      bw, bh, out_w, out_h);
}

void taiji_mum_publisher_latin(TaijiMum *m, const char *publisher_zh, char *out,
                               size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!m || !publisher_zh || !*publisher_zh) return;
    for (const pm::GameEntry &g : m->catalog.all()) {
        if (g.publisher_zh != publisher_zh) continue;
        const std::string &latin = !g.publisher_en.empty() ? g.publisher_en
                                                           : g.publisher_original;
        std::snprintf(out, out_size, "%s", latin.empty() ? publisher_zh : latin.c_str());
        return;
    }
    std::snprintf(out, out_size, "%s", publisher_zh);
}

void taiji_mum_set_settings_mode(TaijiMum *m, bool on)
{
    if (m) m->stage.set_settings_mode(on);
}

void taiji_mum_set_shelf_mode(TaijiMum *m, bool on)
{
    if (m) m->stage.set_shelf_mode(on);
}

void taiji_mum_set_shelf_empty(TaijiMum *m, bool on)
{
    if (m) m->stage.set_shelf_empty(on);
}

void taiji_mum_set_shelf_slot(TaijiMum *m, int slot, const unsigned char *rgba,
                              int w, int h)
{
    if (m) m->stage.set_shelf_slot(slot, rgba, w, h);
}

void taiji_mum_set_series_row(TaijiMum *m, bool on, int count)
{
    if (m) m->stage.set_series_row(on, count);
}

void taiji_mum_set_series_slot(TaijiMum *m, int slot, const unsigned char *rgba,
                               int w, int h)
{
    if (m) m->stage.set_series_slot(slot, rgba, w, h);
}

void taiji_mum_set_genre_row(TaijiMum *m, bool on, const char *emblem,
                             const char *initial, int count)
{
    if (m) m->stage.set_genre_row(on, emblem, initial, count);
}

void taiji_mum_set_genre_slot(TaijiMum *m, int slot, const unsigned char *rgba,
                              int w, int h)
{
    if (m) m->stage.set_genre_slot(slot, rgba, w, h);
}

void taiji_mum_set_publisher_row(TaijiMum *m, bool on, int count)
{
    if (m) m->stage.set_publisher_row(on, count);
}

void taiji_mum_set_publisher_rack(TaijiMum *m, int slot, const unsigned char *rgba,
                                  int w, int h)
{
    if (m) m->stage.set_publisher_rack(slot, rgba, w, h);
}

void taiji_mum_set_hide_satellites(TaijiMum *m, bool on)
{
    if (m) m->stage.set_hide_satellites(on);
}

void taiji_mum_set_side_dim(TaijiMum *m, float amount)
{
    if (!m) return;
    m->stage.set_side_dim(amount);
}

void taiji_mum_shelf_swap(TaijiMum *m, int dir)
{
    /* Tab switch, phase 1: the old hall slides out for SWAP_OUT while the
     * overlay that is still on screen does its own out-tween.  dir 0 (or
     * reduce_motion) settles it in place. */
    if (m) m->stage.shelf_swap(dir);
}

void taiji_mum_shelf_bring_on(TaijiMum *m)
{
    /* Tab switch, phase 2, after the rebuild installed the new hall: slide
     * it back in from the frame edge (SWAP_IN, ease-out). */
    if (m) m->stage.shelf_bring_on();
}

void taiji_mum_shelf_move(TaijiMum *m, int dir)
{
    if (!m) return;
    m->stage.shelf_move(dir);
}

void taiji_mum_shelf_motion(TaijiMum *m, bool on)
{
    if (m) m->stage.shelf_motion(on);
}
void taiji_mum_reset_view(TaijiMum *m)
{
    if (m) m->stage.reset_view();
}

void taiji_mum_spin(TaijiMum *m, float radians)
{
    if (!m) return;
    m->stage.spin_drag(radians, 0.016);
}

void taiji_mum_update(TaijiMum *m, double dt)
{
    if (!m || !m->enabled) return;
    m->stage.update(dt, 0.0f, 0.0f);
}

void taiji_mum_present(TaijiMum *m, const uint32_t *overlay, int width,
                       int height, int stride)
{
    taiji_mum_present_region(m, overlay, width, height, stride, 0, 0, width, height);
}

void taiji_mum_present_region(TaijiMum *m, const uint32_t *overlay, int width,
                              int height, int stride, int x, int y, int rw, int rh)
{
    if (!m || !m->gpu) return;
    if (!m->enabled) {
        m->stage.set_enabled(false);
    }
    if (overlay && width > 0 && height > 0)
        m->gpu->set_overlay_region(overlay, width, height, stride, x, y, rw, rh);
    m->stage.render();
}

bool taiji_mum_animating(const TaijiMum *m)
{
    /* The hall keeps animating (exhibits, particles, transitions) whenever it
     * is on screen; the flat data pages are static and only need a frame when
     * LVGL reports a change. */
    return m && m->enabled;
}
