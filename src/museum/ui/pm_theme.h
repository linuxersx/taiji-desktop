/* Taiji <-> Pocket Museum 3D theme bridge.
 * The 3D scene only needs the per-platform accent table; the rest of the
 * palette comes from Taiji's PAL when the UI is integrated. */
#ifndef PM_MUSEUM_THEME_H
#define PM_MUSEUM_THEME_H
#include <cstdint>
namespace pm {
namespace palette {
/* GBA / GBC / GB / cartridge-library accents. */
constexpr uint32_t kPlatformAccent[4] = {0x7C5CFF, 0xB45CFF, 0x5CB8FF, 0x46E7FF};
constexpr int kPlatformAccentCount = 4;
inline uint32_t platform_accent(int index)
{
    const int n = kPlatformAccentCount;
    return kPlatformAccent[((index % n) + n) % n];
}
}  // namespace palette
}  // namespace pm
#endif
