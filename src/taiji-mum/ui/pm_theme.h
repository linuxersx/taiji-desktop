/* Taiji <-> Pocket Museum 3D theme bridge.
 * The 3D scene only needs the per-platform accent table; the rest of the
 * palette comes from Taiji's PAL when the UI is integrated. */
#ifndef PM_MUSEUM_THEME_H
#define PM_MUSEUM_THEME_H
#include <cstdint>
namespace pm {
namespace palette {
/* GBA / GBC / GB / cartridge-library accents. */
extern uint32_t g_platform_accent[4];
constexpr int kPlatformAccentCount = 4;
inline uint32_t platform_accent(int index)
{
    const int n = kPlatformAccentCount;
    return g_platform_accent[((index % n) + n) % n];
}
}  // namespace palette
}  // namespace pm
#endif
