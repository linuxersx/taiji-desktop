/*
 * pm_catalog.h -- offline game catalog backed by the (unencrypted) SQLite
 * database shipped with the original app.
 */
#ifndef PM_CATALOG_H
#define PM_CATALOG_H

#include <cstdint>
#include <unordered_map>
#include <string>
#include <vector>

namespace pm {

enum class Lang { Zh, En };

struct GameEntry {
    int64_t id = 0;
    std::string title_zh;
    std::string title_en;
    std::string title_original;
    std::string series_zh;
    std::string publisher_zh;
    std::string genre_zh;
    std::string summary_zh;
    std::string summary_en;
    int year = 0;
    std::string region;
    int64_t size = 0;
    uint32_t crc32 = 0;
    std::string sha1_hex;
    int palette_slot = 0; /* which placeholder tile to use (0..15) */

    const std::string& title(Lang lang) const
    {
        if (lang == Lang::Zh) return title_zh.empty() ? title_en : title_zh;
        if (!title_en.empty()) return title_en;
        return title_original;
    }
    const std::string& summary(Lang lang) const
    {
        return lang == Lang::Zh ? summary_zh : summary_en;
    }
};

struct GenreCount {
    std::string name;
    int count = 0;
};

class Catalog {
public:
    bool open(const std::string& db_path, std::string* err);

    /* Full library ordered by id (display order). */
    const std::vector<GameEntry>& all() const { return games_; }
    std::vector<GenreCount> genres() const;

    /* Genre filter; empty name means "everything". */
    std::vector<const GameEntry*> filtered(const std::string& genre) const;

    /* Substring search over zh/en/original titles (case-insensitive ASCII;
     * CJK matches exactly). */
    std::vector<const GameEntry*> search(const std::string& needle) const;

    /* Optional pinyin index (data/db/pinyin.tsv), so ASCII queries match CJK
     * titles by full pinyin or initials. */
    bool load_pinyin(const std::string& path);

    /* Identify a ROM file by content: SHA1 of the whole file, then CRC32. */
    const GameEntry* identify_file(const std::string& path, std::string* how) const;

    const GameEntry* by_id(int64_t id) const;

    int count() const { return (int)games_.size(); }

private:
    void set_error(std::string* err, const char* msg);

    void* db_ = nullptr;
    std::vector<GameEntry> games_;
    std::vector<std::pair<uint64_t, int>> by_crc_;     /* crc32 -> index */
    std::vector<std::pair<std::string, int>> by_sha1_; /* sha1 hex -> index */
    std::unordered_map<int64_t, std::string> pinyin_;  /* game_id -> search keys */
};

/* SHA1 of a file (streaming). Returns empty on IO failure. */
std::string sha1_file(const std::string& path);
uint32_t crc32_file(const std::string& path);

}  // namespace pm

#endif /* PM_CATALOG_H */
