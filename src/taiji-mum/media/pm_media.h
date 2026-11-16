/* SPDX-License-Identifier: GPL-3.0-or-later
 * pm_media.h -- media pack lookup + WebP decode for the museum 3D layer.
 *
 * Pack layout (same as AYAMUM / Pocket Museum):
 *     <pack>/<game_id>/<region>/<kind>.webp
 * kind = box-front, box-back, box-spine, label, logo, screenshot, title.
 */
#ifndef PM_MEDIA_H
#define PM_MEDIA_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "pm_catalog.h"

namespace pm {

enum class MediaKind {
    BoxFront,
    BoxBack,
    BoxSpine,
    Label,
    Logo,
    Screenshot,
    Title,
};

class Media {
public:
    /* `root` is the unpacked media pack directory. */
    bool open(const std::string& root);
    void close();

    bool available() const { return !root_.empty(); }
    const std::string& root() const { return root_; }
    int files() const { return index_.size(); }

    /* Resolve the file for a game/kind.  `region_override` (a selected
     * version's region) wins, then the game's own preferred region, then the
     * first pack that exists for that game/kind. */
    std::string path_for(const GameEntry& g, MediaKind kind,
                         const std::string& region_override = std::string()) const;

    /* Decode WebP/PNG to RGBA8888 for GPU upload. */
    static bool decode_rgba(const std::string& path, std::vector<uint8_t>* out,
                            int* w, int* h);

private:
    void build_index();
    static const char* kind_name(MediaKind k);

    std::string root_;
    /* "<id>/<kind>" -> candidate paths, ordered by region preference. */
    std::map<std::string, std::vector<std::string>> index_;
};

}  // namespace pm

#endif /* PM_MEDIA_H */
