/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pm_catalog.h"

#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace pm {
namespace {

/* Deterministic placeholder art slot from the game id. */
int palette_slot_for(int64_t id) { return (int)((id * 7 + 3) % 16); }

std::string col_text(sqlite3_stmt* st, int i)
{
    const unsigned char* p = sqlite3_column_text(st, i);
    return p ? reinterpret_cast<const char*>(p) : std::string();
}

std::string to_lower_ascii(std::string s)
{
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

/* Display order for versions: jp before us before eu before wor, then any
 * other region alphabetically, unknown last.  The game's preferred region is
 * handled by the caller as a separate first key. */
int region_rank(const std::string& region)
{
    if (region == "jp") return 0;
    if (region == "us") return 1;
    if (region == "eu") return 2;
    if (region == "wor") return 3;
    if (region.empty() || region == "unk") return 8;
    return 5;
}

/* A version is a beta when either the note or the No-Intro name says so. */
bool is_beta(const GameVersion& v)
{
    const std::string hay = to_lower_ascii(v.note + " " + v.nointro_name);
    return hay.find("beta") != std::string::npos ||
           hay.find("prototype") != std::string::npos;
}

bool contains_ci(const std::string& hay, const std::string& needle_lower)
{
    return to_lower_ascii(hay).find(needle_lower) != std::string::npos;
}

}  // namespace

void Catalog::set_error(std::string* err, const char* msg)
{
    if (err) *err = msg;
}

bool Catalog::open(const std::string& db_path, std::string* err)
{
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(db_path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        set_error(err, db ? sqlite3_errmsg(db) : "cannot open catalog database");
        if (db) sqlite3_close(db);
        return false;
    }
    db_ = db;

    const char* sql =
        "SELECT g.game_id,"
        "       COALESCE(NULLIF(g.display_name_zh,''), g.display_name_zh, g.display_name),"
        "       COALESCE(NULLIF(g.display_name_en,''), NULLIF(g.original_name,''), g.display_name),"
        "       COALESCE(g.original_name,''),"
        "       COALESCE(s.name_zh,''), COALESCE(s.name_en,''), COALESCE(s.name_original,''),"
        "       COALESCE(cp.name_zh,''),"
        "       COALESCE(cp.name_en,''), COALESCE(cp.name_original,''),"
        "       COALESCE(ge.name,''),"
        "       COALESCE(g.summary_zh,''), COALESCE(g.summary_en,''),"
        "       COALESCE(s.summary_zh,''), COALESCE(s.summary_en,''),"
        "       COALESCE(g.release_year,0), COALESCE(g.preferred_region,''),"
        "       COALESCE(v.size,0), COALESCE(v.crc32,0), COALESCE(v.sha1,'')"
        " FROM game g"
        " LEFT JOIN series s  ON s.series_id = g.series_id"
        " LEFT JOIN company cp ON cp.company_id = g.publisher_id"
        " LEFT JOIN genre ge  ON ge.genre_id = g.primary_genre_id"
        " LEFT JOIN game_version v ON v.version_id ="
        "     (SELECT MIN(version_id) FROM game_version WHERE game_id = g.game_id)"
        " ORDER BY g.game_id";

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK) {
        set_error(err, sqlite3_errmsg(db));
        return false;
    }
    games_.reserve(2048);
    while (sqlite3_step(st) == SQLITE_ROW) {
        GameEntry e;
        e.id = sqlite3_column_int64(st, 0);
        e.title_zh = col_text(st, 1);
        e.title_en = col_text(st, 2);
        e.title_original = col_text(st, 3);
        e.series_zh = col_text(st, 4);
        e.series_en = col_text(st, 5);
        e.series_original = col_text(st, 6);
        e.publisher_zh = col_text(st, 7);
        e.publisher_en = col_text(st, 8);
        e.publisher_original = col_text(st, 9);
        e.genre_zh = col_text(st, 10);
        e.summary_zh = col_text(st, 11);
        e.summary_en = col_text(st, 12);
        e.series_summary_zh = col_text(st, 13);
        e.series_summary_en = col_text(st, 14);
        e.year = sqlite3_column_int(st, 15);
        e.region = col_text(st, 16);
        e.size = sqlite3_column_int64(st, 17);
        e.crc32 = (uint32_t)sqlite3_column_int64(st, 18);
        const void* blob = sqlite3_column_blob(st, 19);
        const int blob_len = sqlite3_column_bytes(st, 19);
        if (blob && blob_len == 20) {
            static const char* hexd = "0123456789ABCDEF";
            e.sha1_hex.reserve(40);
            for (int i = 0; i < 20; ++i) {
                const uint8_t b = ((const uint8_t*)blob)[i];
                e.sha1_hex.push_back(hexd[b >> 4]);
                e.sha1_hex.push_back(hexd[b & 0xf]);
            }
        }
        e.palette_slot = palette_slot_for(e.id);
        if (e.title_zh.empty()) e.title_zh = e.title_original;
        if (e.title_en.empty()) e.title_en = e.title_original;
        games_.push_back(std::move(e));
    }
    sqlite3_finalize(st);

    /* ── Versions ────────────────────────────────────────────────────────
     * The game query above keeps its MIN(version_id) join for the
     * identification index (sha1/crc32/size); that default must not follow
     * the display order.  Versions are a separate table read, then sorted per
     * game once. */
    {
        std::unordered_map<int64_t, int> by_id;
        by_id.reserve(games_.size());
        for (size_t i = 0; i < games_.size(); ++i)
            by_id[games_[i].id] = (int)i;

        const char* vsql =
            "SELECT version_id, game_id, COALESCE(region,''), COALESCE(rev,0),"
            "       COALESCE(kind,''), COALESCE(note,''), COALESCE(nointro_name,''),"
            "       size, crc32, sha1"
            " FROM game_version ORDER BY game_id, version_id";
        sqlite3_stmt* vst = nullptr;
        if (sqlite3_prepare_v2(db, vsql, -1, &vst, nullptr) == SQLITE_OK) {
            while (sqlite3_step(vst) == SQLITE_ROW) {
                auto it = by_id.find(sqlite3_column_int64(vst, 1));
                if (it == by_id.end()) continue;
                GameVersion v;
                v.id = sqlite3_column_int64(vst, 0);
                v.region = col_text(vst, 2);
                v.rev = sqlite3_column_int(vst, 3);
                v.kind = col_text(vst, 4);
                v.note = col_text(vst, 5);
                v.nointro_name = col_text(vst, 6);
                v.size = sqlite3_column_int64(vst, 7);
                v.crc32 = (uint32_t)sqlite3_column_int64(vst, 8);
                const void* blob = sqlite3_column_blob(vst, 9);
                const int blob_len = sqlite3_column_bytes(vst, 9);
                if (blob && blob_len == 20) {
                    static const char* hexd = "0123456789ABCDEF";
                    v.sha1_hex.reserve(40);
                    for (int i = 0; i < 20; ++i) {
                        const uint8_t b = ((const uint8_t*)blob)[i];
                        v.sha1_hex.push_back(hexd[b >> 4]);
                        v.sha1_hex.push_back(hexd[b & 0xf]);
                    }
                }
                games_[(size_t)it->second].versions.push_back(std::move(v));
            }
            sqlite3_finalize(vst);
        }

        /* Preferred region first, then region rank, then non-beta, then rev,
         * then version id.  Mirrors Rules.sort_roms without porting it. */
        for (GameEntry& g : games_) {
            std::stable_sort(g.versions.begin(), g.versions.end(),
                             [&g](const GameVersion& a, const GameVersion& b) {
                                 const bool ap = !a.region.empty() && a.region == g.region;
                                 const bool bp = !b.region.empty() && b.region == g.region;
                                 if (ap != bp) return ap;
                                 const int ar = region_rank(a.region);
                                 const int br = region_rank(b.region);
                                 if (ar != br) return ar < br;
                                 if (is_beta(a) != is_beta(b)) return !is_beta(a);
                                 if (a.rev != b.rev) return a.rev < b.rev;
                                 return a.id < b.id;
                             });
        }

        /* Languages do not affect the order; attach them after sorting so the
         * pointers stay valid. */
        std::unordered_map<int64_t, GameVersion*> version_by_id;
        version_by_id.reserve(8192);
        for (GameEntry& g : games_) {
            for (GameVersion& v : g.versions) version_by_id[v.id] = &v;
        }
        const char* lsql =
            "SELECT version_id, language FROM version_language"
            " ORDER BY version_id, language";
        sqlite3_stmt* lst = nullptr;
        if (sqlite3_prepare_v2(db, lsql, -1, &lst, nullptr) == SQLITE_OK) {
            while (sqlite3_step(lst) == SQLITE_ROW) {
                auto it = version_by_id.find(sqlite3_column_int64(lst, 0));
                if (it == version_by_id.end()) continue;
                it->second->languages.push_back(col_text(lst, 1));
            }
            sqlite3_finalize(lst);
        }
    }

    /* Indexes for identification. */
    by_crc_.reserve(games_.size());
    by_sha1_.reserve(games_.size());
    for (size_t i = 0; i < games_.size(); ++i) {
        if (games_[i].crc32 != 0) by_crc_.push_back({games_[i].crc32, (int)i});
        if (!games_[i].sha1_hex.empty()) by_sha1_.push_back({games_[i].sha1_hex, (int)i});
    }
    std::sort(by_crc_.begin(), by_crc_.end());
    std::sort(by_sha1_.begin(), by_sha1_.end());
    return true;
}

std::vector<GenreCount> Catalog::genres() const
{
    return values(CatalogField::Genre);
}

std::vector<GenreCount> Catalog::values(CatalogField field) const
{
    std::vector<GenreCount> out;
    for (const GameEntry& g : games_) {
        const std::string& name = field == CatalogField::Genre      ? g.genre_zh
                                  : field == CatalogField::Publisher ? g.publisher_zh
                                                                     : g.series_zh;
        if (name.empty()) continue;
        auto it = std::find_if(out.begin(), out.end(),
                               [&](const GenreCount& c) { return c.name == name; });
        if (it == out.end()) {
            out.push_back({name, 1});
        } else {
            ++it->count;
        }
    }
    std::sort(out.begin(), out.end(), [](const GenreCount& a, const GenreCount& b) {
        if (a.count != b.count) return a.count > b.count;
        return a.name < b.name;
    });
    return out;
}

std::vector<const GameEntry*> Catalog::filtered_by(CatalogField field,
                                                   const std::string& value) const
{
    std::vector<const GameEntry*> out;
    out.reserve(games_.size());
    for (const GameEntry& g : games_) {
        const std::string& name = field == CatalogField::Genre      ? g.genre_zh
                                  : field == CatalogField::Publisher ? g.publisher_zh
                                                                     : g.series_zh;
        if (value.empty() || name == value) out.push_back(&g);
    }
    return out;
}

std::vector<const GameEntry*> Catalog::filtered(const std::string& genre) const
{
    return filtered_by(CatalogField::Genre, genre);
}

namespace {

/* Pinyin keys are stored as pure [a-z0-9]; drop spaces and punctuation. */
std::string ascii_key(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        if (ch >= 'a' && ch <= 'z') out.push_back(ch);
        else if (ch >= '0' && ch <= '9') out.push_back(ch);
    }
    return out;
}

}  // namespace

std::vector<const GameEntry*> Catalog::search(const std::string& needle) const
{
    std::vector<const GameEntry*> out;
    if (needle.empty()) return out;
    const std::string lower = to_lower_ascii(needle);
    const bool ascii_query = lower.find_first_of("abcdefghijklmnopqrstuvwxyz0123456789") !=
                             std::string::npos;
    const std::string py_needle = ascii_key(lower);

    /* Rank: exact key > prefix > substring, so 恶魔城 leads for "emc". */
    std::vector<std::pair<int, const GameEntry*>> scored;
    for (const GameEntry& g : games_) {
        int score = 0;
        if (contains_ci(g.title_zh, lower) || contains_ci(g.title_en, lower) ||
            contains_ci(g.title_original, lower) || contains_ci(g.series_zh, lower) ||
            contains_ci(g.publisher_zh, lower)) {
            score = 1;
        }
        if (ascii_query && !py_needle.empty()) {
            auto it = pinyin_.find(g.id);
            if (it != pinyin_.end()) {
                const std::string& keys = it->second;
                size_t start = 0;
                while (start <= keys.size()) {
                    const size_t end = keys.find('\x1f', start);
                    const std::string part =
                        keys.substr(start, end == std::string::npos ? std::string::npos : end - start);
                    if (!part.empty()) {
                        if (part == py_needle) score = std::max(score, 5);
                        else if (part.rfind(py_needle, 0) == 0) score = std::max(score, 4);
                        else if (part.find(py_needle) != std::string::npos)
                            score = std::max(score, 2);
                    }
                    if (end == std::string::npos) break;
                    start = end + 1;
                }
            }
        }
        if (score > 0) scored.emplace_back(score, &g);
    }
    std::stable_sort(scored.begin(), scored.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });
    out.reserve(scored.size());
    for (const auto& s : scored) out.push_back(s.second);
    return out;
}

const GameEntry* Catalog::by_id(int64_t id) const
{
    for (const GameEntry& g : games_) {
        if (g.id == id) return &g;
    }
    return nullptr;
}

const GameEntry* Catalog::identify_file(const std::string& path, std::string* how) const
{
    const std::string sha = sha1_file(path);
    if (!sha.empty()) {
        auto it = std::lower_bound(by_sha1_.begin(), by_sha1_.end(), std::make_pair(sha, -1));
        if (it != by_sha1_.end() && it->first == sha) {
            if (how) *how = "sha1";
            return &games_[(size_t)it->second];
        }
    }
    const uint32_t crc = crc32_file(path);
    if (crc != 0) {
        auto it = std::lower_bound(by_crc_.begin(), by_crc_.end(), std::make_pair((uint64_t)crc, -1));
        if (it != by_crc_.end() && it->first == crc) {
            if (how) *how = "crc32";
            return &games_[(size_t)it->second];
        }
    }
    if (how) *how = "none";
    return nullptr;
}

/* ---------------------------------------------------------------- hashing */

namespace {

struct Sha1 {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint64_t total = 0;
    uint8_t buf[64];
    size_t buflen = 0;

    static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

    void process(const uint8_t* blk)
    {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
                   ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
        }
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }

    void update(const uint8_t* data, size_t n)
    {
        total += n;
        while (n > 0) {
            const size_t take = std::min(n, sizeof(buf) - buflen);
            std::memcpy(buf + buflen, data, take);
            buflen += take;
            data += take;
            n -= take;
            if (buflen == 64) {
                process(buf);
                buflen = 0;
            }
        }
    }

    std::string final_hex()
    {
        const uint64_t bits = total * 8u;
        const uint8_t pad = 0x80;
        update(&pad, 1);
        const uint8_t zero = 0;
        while (buflen != 56) update(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; ++i) len[i] = (uint8_t)((bits >> (56 - 8 * i)) & 0xff);
        update(len, 8);
        static const char* hexd = "0123456789ABCDEF";
        std::string out;
        out.reserve(40);
        for (int i = 0; i < 5; ++i) {
            for (int s = 28; s >= 0; s -= 4) out.push_back(hexd[(h[i] >> s) & 0xf]);
        }
        return out;
    }
};

struct Crc32Table {
    uint32_t t[256];
    Crc32Table()
    {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
    }
};

}  // namespace

std::string sha1_file(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    Sha1 s;
    std::array<uint8_t, 1 << 16> buf;
    while (f) {
        f.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)buf.size());
        const std::streamsize got = f.gcount();
        if (got <= 0) break;
        s.update(buf.data(), (size_t)got);
    }
    return s.final_hex();
}

uint32_t crc32_file(const std::string& path)
{
    static const Crc32Table table;
    std::ifstream f(path, std::ios::binary);
    if (!f) return 0;
    uint32_t crc = 0xFFFFFFFFu;
    std::array<uint8_t, 1 << 16> buf;
    while (f) {
        f.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)buf.size());
        const std::streamsize got = f.gcount();
        if (got <= 0) break;
        for (std::streamsize i = 0; i < got; ++i) {
            crc = table.t[(crc ^ buf[(size_t)i]) & 0xff] ^ (crc >> 8);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}


bool Catalog::load_pinyin(const std::string& path)
{
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    pinyin_.clear();
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t a = line.find('\t');
        if (a == std::string::npos) continue;
        const size_t b = line.find('\t', a + 1);
        if (b == std::string::npos) continue;
        const size_t c = line.find('\t', b + 1);
        const int64_t id = std::atoll(line.substr(0, a).c_str());
        /* Keys are joined with a separator that never appears in a query, so a
         * single substring test covers full pinyin, initials and ASCII titles. */
        std::string keys = line.substr(a + 1, b - a - 1);
        keys += '\x1f';
        keys += line.substr(b + 1, (c == std::string::npos ? line.size() : c) - b - 1);
        if (c != std::string::npos) {
            keys += '\x1f';
            keys += line.substr(c + 1);
        }
        pinyin_[id] = std::move(keys);
    }
    return !pinyin_.empty();
}

}  // namespace pm
