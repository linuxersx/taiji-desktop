/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pm_media.h"

#include <webp/decode.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace pm {
namespace {

namespace fs = std::filesystem;

int region_rank(const std::string& region)
{
    if (region == "jp") return 0;
    if (region == "us") return 1;
    if (region == "eu") return 2;
    if (region == "wor") return 3;
    return 10;
}

bool is_kind(const std::string& name)
{
    static const char* const kinds[] = {
        "box-front", "box-back", "box-spine", "label", "logo", "screenshot", "title",
    };
    for (const char* k : kinds) {
        if (name == k) return true;
    }
    return false;
}

}  // namespace

const char* Media::kind_name(MediaKind k)
{
    switch (k) {
        case MediaKind::BoxFront: return "box-front";
        case MediaKind::BoxBack: return "box-back";
        case MediaKind::BoxSpine: return "box-spine";
        case MediaKind::Label: return "label";
        case MediaKind::Logo: return "logo";
        case MediaKind::Screenshot: return "screenshot";
        case MediaKind::Title: return "title";
    }
    return "box-front";
}

bool Media::open(const std::string& root)
{
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        close();
        return false;
    }
    root_ = root;
    build_index();
    return true;
}

void Media::close()
{
    index_.clear();
    root_.clear();
}

void Media::build_index()
{
    index_.clear();
    std::error_code ec;
    for (const auto& game_dir : fs::directory_iterator(root_, ec)) {
        if (!game_dir.is_directory()) continue;
        const std::string id = game_dir.path().filename().string();
        if (id.empty() || id[0] == '.') continue;
        for (const auto& region_dir : fs::directory_iterator(game_dir.path(), ec)) {
            if (!region_dir.is_directory()) continue;
            const std::string region = region_dir.path().filename().string();
            for (const auto& file : fs::directory_iterator(region_dir.path(), ec)) {
                if (!file.is_regular_file()) continue;
                const std::string name = file.path().filename().string();
                if (name.size() < 5 || name.compare(name.size() - 5, 5, ".webp") != 0)
                    continue;
                const std::string kind = name.substr(0, name.size() - 5);
                if (!is_kind(kind)) continue;
                index_[id + "/" + kind].push_back(file.path().string());
            }
        }
    }
    /* Stable region order: preferred region first, then jp/us/eu/wor. */
    for (auto& [key, paths] : index_) {
        std::sort(paths.begin(), paths.end(), [](const std::string& a, const std::string& b) {
            auto region = [](const std::string& p) {
                const size_t slash = p.find_last_of('/');
                const size_t prev = slash ? p.find_last_of('/', slash - 1) : std::string::npos;
                return prev == std::string::npos ? std::string()
                                                 : p.substr(prev + 1, slash - prev - 1);
            };
            return region_rank(region(a)) < region_rank(region(b));
        });
    }
}

std::string Media::path_for(const GameEntry& g, MediaKind kind,
                            const std::string& region_override) const
{
    const std::string key = std::to_string((long long)g.id) + "/" + kind_name(kind);
    auto it = index_.find(key);
    if (it == index_.end() || it->second.empty()) return {};
    auto path_in_region = [&](const std::string& region) -> std::string {
        if (region.empty()) return {};
        for (const std::string& p : it->second) {
            const size_t slash = p.find_last_of('/');
            const size_t prev = slash ? p.find_last_of('/', slash - 1) : std::string::npos;
            if (prev != std::string::npos &&
                p.compare(prev + 1, slash - prev - 1, region) == 0)
                return p;
        }
        return {};
    };
    std::string found = path_in_region(region_override);
    if (!found.empty()) return found;
    found = path_in_region(g.region);
    if (!found.empty()) return found;
    return it->second.front();
}

bool Media::decode_rgba(const std::string& path, std::vector<uint8_t>* out,
                        int* w, int* h)
{
    if (!out || !w || !h) return false;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        return false;
    }
    std::vector<uint8_t> file((size_t)size);
    const bool got = fread(file.data(), 1, file.size(), f) == file.size();
    fclose(f);
    if (!got) return false;

    int iw = 0, ih = 0;
    uint8_t* rgba = WebPDecodeRGBA(file.data(), file.size(), &iw, &ih);
    if (!rgba || iw <= 0 || ih <= 0) {
        if (rgba) WebPFree(rgba);
        return false;
    }
    out->assign(rgba, rgba + (size_t)iw * ih * 4);
    WebPFree(rgba);
    *w = iw;
    *h = ih;
    return true;
}

}  // namespace pm
