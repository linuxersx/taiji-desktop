/*
 * pm_stage.cpp -- GPU scene submission for the holographic exhibit hall.
 *
 * Composition (metres):
 *   - indigo fog backdrop
 *   - brushed pedestal disc
 *   - translucent crystal cartridge floating above it, slowly turning
 *   - two thin orbital rings picking up the accent colour
 *
 * The CPU side is only: update a few matrices and emit ~6 draw calls.
 */
#include "pm_stage.h"

#include "../ui/pm_theme.h"
#include "museum_series_layout.h"

#include "generated/pm_cart_mesh.h"
#include "pm_model.h"
#include "generated/pm_console_decal.h"
#include "generated/pm_console_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace pm {
namespace {

constexpr double kTau = 6.283185307179586;

/* Cubic ease-out (the showcase's TRANS_CUBIC / EASE_OUT). */
static float ease_out_cubic(float p)
{
    p = p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p);
    const float q = 1.0f - p;
    return 1.0f - q * q * q;
}

/* Quadratic ease-in (the showcase's TRANS_QUAD / EASE_IN). */
static float ease_in_quad(float p)
{
    p = p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p);
    return p * p;
}

/* Game box dimensions (metres). Width and thickness are fixed; the height
 * follows the cover art so the print is never stretched: the pack stores box
 * fronts in several shapes (680x423 landscape, 705x700 square, ...). */
constexpr float kBoxMaxW = 1.45f;
constexpr float kBoxMaxH = 1.30f;
constexpr float kBoxD = 0.17f;
/* Faces sit a hair outside the body so they never z-fight with it. */
constexpr float kFaceLift = 0.002f;

/* Texture rectangle that maps `iw x ih` onto a face of another aspect without
 * stretching it: the shorter axis is letterboxed. */
struct UvRect {
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
};

UvRect contain_uv(int iw, int ih, float face_w, float face_h)
{
    UvRect r;
    if (iw <= 0 || ih <= 0) return r;
    const float face_aspect = face_w / face_h;
    const float art_aspect = (float)iw / (float)ih;
    if (art_aspect > face_aspect) {
        const float keep = face_aspect / art_aspect;
        const float m = (1.0f - keep) * 0.5f;
        r.u0 = m;
        r.u1 = 1.0f - m;
    } else {
        const float keep = art_aspect / face_aspect;
        const float m = (1.0f - keep) * 0.5f;
        r.v0 = m;
        r.v1 = 1.0f - m;
    }
    return r;
}

uint32_t accent_for_slot(int slot)
{
    /* Picker slots use the platform accents; keep one table for everything so a
     * new theme only touches pm_theme.h. */
    return palette::platform_accent(slot);
}

GpuLight make_light(const Vec3& dir, const Color3& col)
{
    GpuLight l;
    l.direction = normalize(dir);
    l.color = col;
    return l;
}

/* Append `src` to `dst`, shifting every vertex by `offset`.  Used to bake the
 * publisher rack's frame bars and row rails into one draw mesh. */
void append_mesh(Mesh& dst, const Mesh& src, const Vec3& offset)
{
    const uint32_t base = (uint32_t)dst.positions.size();
    dst.positions.reserve(dst.positions.size() + src.positions.size());
    dst.normals.reserve(dst.normals.size() + src.normals.size());
    for (size_t i = 0; i < src.positions.size(); ++i) {
        dst.positions.push_back({src.positions[i].x + offset.x,
                                 src.positions[i].y + offset.y,
                                 src.positions[i].z + offset.z});
        dst.normals.push_back(src.normals[i]);
    }
    for (uint32_t idx : src.indices) dst.indices.push_back(base + idx);
}

void append_box(Mesh& dst, float w, float h, float d, float x, float y, float z)
{
    append_mesh(dst, make_box(w, h, d), {x, y, z});
}

/* ---- procedural marble ------------------------------------------------ */

float hash01(int x, int y)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xffffffu) / (float)0xffffffu;
}

float value_noise(float x, float y)
{
    const int xi = (int)std::floor(x), yi = (int)std::floor(y);
    const float fx = x - (float)xi, fy = y - (float)yi;
    const float sx = fx * fx * (3.0f - 2.0f * fx);
    const float sy = fy * fy * (3.0f - 2.0f * fy);
    const float a = hash01(xi, yi), b = hash01(xi + 1, yi);
    const float c = hash01(xi, yi + 1), d = hash01(xi + 1, yi + 1);
    return lerpf(lerpf(a, b, sx), lerpf(c, d, sx), sy);
}

float fbm(float x, float y)
{
    float v = 0.0f, amp = 0.5f;
    for (int i = 0; i < 5; ++i) {
        v += amp * value_noise(x, y);
        x *= 2.03f;
        y *= 2.01f;
        amp *= 0.5f;
    }
    return v;
}

/* Light marble: pale base, soft grey clouding, thin darker veins. */
std::vector<uint8_t> make_marble_texture(int size)
{
    std::vector<uint8_t> px((size_t)size * size * 4);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float u = (float)x / (float)size;
            const float v = (float)y / (float)size;

            /* Ridged iso-contours give the meandering filaments real marble has,
             * instead of the periodic bands a pure sine produces. */
            const float n1 = fbm(u * 2.2f + 3.0f, v * 2.2f + 7.0f);
            const float n2 = fbm(u * 5.5f + 21.0f, v * 5.5f + 13.0f);
            float vein = std::pow(1.0f - std::fabs(2.0f * n1 - 1.0f), 13.0f);
            vein = std::min(1.0f, vein + 0.55f * std::pow(1.0f - std::fabs(2.0f * n2 - 1.0f), 22.0f));

            const float cloud = fbm(u * 1.6f + 41.0f, v * 1.6f + 29.0f);
            const float base = 0.80f + 0.13f * cloud;
            Color3 c{base, base * 0.995f, base * 0.972f};
            const Color3 vc{0.34f, 0.33f, 0.38f};
            const float k = vein * 0.92f;
            c.r = lerpf(c.r, vc.r, k);
            c.g = lerpf(c.g, vc.g, k);
            c.b = lerpf(c.b, vc.b, k);

            const size_t i = ((size_t)y * size + x) * 4;
            px[i + 0] = (uint8_t)(std::min(1.0f, c.r) * 255.0f);
            px[i + 1] = (uint8_t)(std::min(1.0f, c.g) * 255.0f);
            px[i + 2] = (uint8_t)(std::min(1.0f, c.b) * 255.0f);
            px[i + 3] = 255;
        }
    }
    return px;
}

}  // namespace

/* ── voxel emblems ────────────────────────────────────────────────────────
 * The Pocket Museum showcase stores each genre emblem as a tiny voxel list:
 * {"size":[x,y,z],"voxels":[x,y,z,rgb,mask,...]} where the six low bits of
 * `mask` flag the cube faces that are exposed to air.  We rebuild those
 * cubes into one mesh per (colour, shade band) pair, so the pixel-art
 * speckle of the originals survives without a per-vertex colour channel. */

namespace {

struct VoxelFaceDef {
    Vec3 n, a, b;
};

/* Order matches make_box(): corners are (-a+b, -a-b, +a-b, +a+b), which is
 * the winding this renderer treats as front-facing. */
const VoxelFaceDef kVoxelFaces[6] = {
    {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},   /* +X */
    {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},  /* -X */
    {{0, 1, 0}, {0, 0, 1}, {1, 0, 0}},   /* +Y */
    {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},  /* -Y */
    {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},   /* +Z */
    {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}},  /* -Z */
};

void append_voxel_cube(Mesh& m, const Vec3& center, float unit, int mask)
{
    const float h = unit * 0.5f;
    for (int bit = 0; bit < 6; ++bit) {
        if ((mask & (1 << bit)) == 0) continue;
        const VoxelFaceDef& f = kVoxelFaces[bit];
        const Vec3 n = f.n;
        const Vec3 a = f.a * h;
        const Vec3 b = f.b * h;
        const Vec3 face{center.x + n.x * h, center.y + n.y * h, center.z + n.z * h};
        const Vec3 c[4] = {
            {face.x - a.x + b.x, face.y - a.y + b.y, face.z - a.z + b.z},
            {face.x - a.x - b.x, face.y - a.y - b.y, face.z - a.z - b.z},
            {face.x + a.x - b.x, face.y + a.y - b.y, face.z + a.z - b.z},
            {face.x + a.x + b.x, face.y + a.y + b.y, face.z + a.z + b.z},
        };
        const uint32_t base = (uint32_t)m.positions.size();
        for (int k = 0; k < 4; ++k) {
            m.positions.push_back(c[k]);
            m.normals.push_back(n);
        }
        m.indices.insert(m.indices.end(),
                         {base, base + 1, base + 2, base, base + 2, base + 3});
    }
}

bool read_text_file(const std::string& path, std::string* out)
{
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return false;
    }
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (16 << 20)) {
        std::fclose(f);
        return false;
    }
    out->resize((size_t)n);
    const size_t got = std::fread(&(*out)[0], 1, (size_t)n, f);
    std::fclose(f);
    out->resize(got);
    return got > 0;
}

/* Advance to the next integer inside a JSON array; stops at the closing
 * bracket.  The emblem files are machine-generated, so this tiny scanner is
 * enough and keeps the renderer free of a JSON dependency. */
const char* next_json_int(const char* p, long* value)
{
    while (*p) {
        if (*p == ']') return nullptr;
        if ((*p >= '0' && *p <= '9') || (*p == '-' && p[1] >= '0' && p[1] <= '9')) {
            char* end = nullptr;
            *value = std::strtol(p, &end, 10);
            return end;
        }
        ++p;
    }
    return nullptr;
}

const char* json_array(const char* doc, const char* key)
{
    const char* at = std::strstr(doc, key);
    if (!at) return nullptr;
    at = std::strchr(at, '[');
    return at ? at + 1 : nullptr;
}

/* 5x7 initial used when a genre has no voxel mesh. */
const char* const* voxel_glyph_rows(char ch)
{
    static const char* const kA[7] = {"01110", "10001", "10001", "11111", "10001", "10001", "10001"};
    static const char* const kB[7] = {"11110", "10001", "10001", "11110", "10001", "10001", "11110"};
    static const char* const kC[7] = {"01110", "10001", "10000", "10000", "10000", "10001", "01110"};
    static const char* const kD[7] = {"11110", "10001", "10001", "10001", "10001", "10001", "11110"};
    static const char* const kE[7] = {"11111", "10000", "10000", "11110", "10000", "10000", "11111"};
    static const char* const kF[7] = {"11111", "10000", "10000", "11110", "10000", "10000", "10000"};
    static const char* const kG[7] = {"01110", "10001", "10000", "10111", "10001", "10001", "01110"};
    static const char* const kH[7] = {"10001", "10001", "10001", "11111", "10001", "10001", "10001"};
    static const char* const kI[7] = {"01110", "00100", "00100", "00100", "00100", "00100", "01110"};
    static const char* const kJ[7] = {"00111", "00010", "00010", "00010", "00010", "10010", "01100"};
    static const char* const kK[7] = {"10001", "10010", "10100", "11000", "10100", "10010", "10001"};
    static const char* const kL[7] = {"10000", "10000", "10000", "10000", "10000", "10000", "11111"};
    static const char* const kM[7] = {"10001", "11011", "10101", "10101", "10001", "10001", "10001"};
    static const char* const kN[7] = {"10001", "11001", "10101", "10011", "10001", "10001", "10001"};
    static const char* const kO[7] = {"01110", "10001", "10001", "10001", "10001", "10001", "01110"};
    static const char* const kP[7] = {"11110", "10001", "10001", "11110", "10000", "10000", "10000"};
    static const char* const kQ[7] = {"01110", "10001", "10001", "10001", "10101", "10010", "01101"};
    static const char* const kR[7] = {"11110", "10001", "10001", "11110", "10100", "10010", "10001"};
    static const char* const kS[7] = {"01111", "10000", "10000", "01110", "00001", "00001", "11110"};
    static const char* const kT[7] = {"11111", "00100", "00100", "00100", "00100", "00100", "00100"};
    static const char* const kU[7] = {"10001", "10001", "10001", "10001", "10001", "10001", "01110"};
    static const char* const kV[7] = {"10001", "10001", "10001", "10001", "10001", "01010", "00100"};
    static const char* const kW[7] = {"10001", "10001", "10001", "10101", "10101", "10101", "01010"};
    static const char* const kX[7] = {"10001", "10001", "01010", "00100", "01010", "10001", "10001"};
    static const char* const kY[7] = {"10001", "10001", "01010", "00100", "00100", "00100", "00100"};
    static const char* const kZ[7] = {"11111", "00001", "00010", "00100", "01000", "10000", "11111"};
    static const char* const kQm[7] = {"01110", "10001", "00001", "00010", "00100", "00000", "00100"};
    const char up = (ch >= 'a' && ch <= 'z') ? (char)(ch - 'a' + 'A') : ch;
    switch (up) {
        case 'A': return kA;
        case 'B': return kB;
        case 'C': return kC;
        case 'D': return kD;
        case 'E': return kE;
        case 'F': return kF;
        case 'G': return kG;
        case 'H': return kH;
        case 'I': return kI;
        case 'J': return kJ;
        case 'K': return kK;
        case 'L': return kL;
        case 'M': return kM;
        case 'N': return kN;
        case 'O': return kO;
        case 'P': return kP;
        case 'Q': return kQ;
        case 'R': return kR;
        case 'S': return kS;
        case 'T': return kT;
        case 'U': return kU;
        case 'V': return kV;
        case 'W': return kW;
        case 'X': return kX;
        case 'Y': return kY;
        case 'Z': return kZ;
        default: return kQm;
    }
}

/* Extruded voxel glyph, normalised to roughly the same envelope as an
 * emblem: 1 unit tall, centred on the origin. */
Mesh make_voxel_glyph(char ch)
{
    const char* const* rows = voxel_glyph_rows(ch);
    Mesh m;
    /* Collect cells first so the mesh can be centred and normalised. */
    struct Cell { int x, y; };
    std::vector<Cell> cells;
    int minx = 99, maxx = -99, miny = 99, maxy = -99;
    for (int r = 0; r < 7; ++r) {
        for (int c = 0; c < 5; ++c) {
            if (rows[r][c] != '1') continue;
            cells.push_back({c, 6 - r});
            if (c < minx) minx = c;
            if (c > maxx) maxx = c;
            if (6 - r < miny) miny = 6 - r;
            if (6 - r > maxy) maxy = 6 - r;
        }
    }
    if (cells.empty()) return m;
    const float w = (float)(maxx - minx + 1);
    const float h = (float)(maxy - miny + 1);
    const float unit = 1.0f / std::max(w, h);
    const float cx = (float)(minx + maxx + 1) * 0.5f;
    const float cy = (float)(miny + maxy + 1) * 0.5f;
    for (const Cell& c : cells) {
        const Vec3 at{(c.x + 0.5f - cx) * unit, (c.y + 0.5f - cy) * unit, 0.0f};
        append_voxel_cube(m, at, unit, 0x3f);
    }
    return m;
}

}  // namespace


StageTheme theme_for_game(const GameEntry* g)
{
    StageTheme t;
    const int slot = g ? g->palette_slot : 0;
    t.accent = accent_for_slot(slot);
    t.accent2 = (slot & 1) ? 0x5B6DFF : 0x46E7FF;
    static const uint32_t kShell[] = {0x8FA8E8, 0x9BE7FF, 0xA79CFF, 0x8FF0D8};
    t.shell = kShell[(slot / 2) % 4];
    t.label = 0xD8FBFF;
    return t;
}

Stage::Stage()
{
    /* PM_LAYOUT=b brings the "case + cartridge" arrangement back for A/B
     * comparisons; the default is the original app's cartridge-only hall. */
    boot_ = std::getenv("PM_NOBOOT") == nullptr;
    const char* lay = std::getenv("PM_LAYOUT");
    /* PM_LAYOUT=a|b|c presets the exhibit arrangement. */
    if (lay) {
        const char c0 = (char)std::tolower(lay[0]);
        exhibit_mode_ = c0 == 'a' ? 0 : c0 == 'c' ? 2 : 1;
    }
    /* PM_SPIN presets the exhibit angle (radians); used to verify that the case,
     * cartridge and base are driven by one shared rotation. */
    if (const char* sp = std::getenv("PM_SPIN")) yaw_offset_ = (float)std::atof(sp);
}

Stage::~Stage() = default;

void Stage::set_gpu(GpuRenderer* gpu)
{
    gpu_ = gpu;
    uploaded_ = false;
    /* A fresh context has none of our handles: re-upload everything. */
    label_dirty_ = true;
    box_dirty_ = true;
    consoles_built_ = false;
    series_stand_built_ = false;
    series_row_ = false;
    series_count_ = 0;
    for (int i = 0; i < kSeriesSlots; ++i) series_slots_[i] = ShelfSlot{};
    genre_row_ = false;
    genre_count_ = 0;
    emblems_loaded_ = false;
    genre_built_ = false;
    emblems_.clear();
    emblem_keys_.clear();
    for (int i = 0; i < MUSEUM_GENRE_CASE_SLOTS; ++i) genre_slots_[i] = ShelfSlot{};
    publisher_row_ = false;
    publisher_count_ = 0;
    pub_built_ = false;
    for (int i = 0; i < 3; ++i) publisher_racks_[i] = PubRack{};
    dirty_ = true;
}

void Stage::set_label_texture(const uint8_t* rgba, int w, int h)
{
    if (rgba && w > 0 && h > 0) {
        pending_label_.assign(rgba, rgba + (size_t)w * (size_t)h * 4);
        pending_label_w_ = w;
        pending_label_h_ = h;
    } else {
        pending_label_.clear();
        pending_label_w_ = pending_label_h_ = 0;
    }
    label_dirty_ = true;
}

void Stage::set_box_art(const uint8_t* front, int fw, int fh, const uint8_t* back, int bw, int bh,
                        const uint8_t* spine, int sw, int sh)
{
    auto copy = [](std::vector<uint8_t>& dst, const uint8_t* src, int w, int h) {
        if (src && w > 0 && h > 0) {
            dst.assign(src, src + (size_t)w * (size_t)h * 4);
        } else {
            dst.clear();
        }
    };
    copy(pend_front_, front, fw, fh);
    copy(pend_back_, back, bw, bh);
    copy(pend_spine_, spine, sw, sh);
    pend_fw_ = front ? fw : 0;
    pend_fh_ = front ? fh : 0;
    pend_bw_ = back ? bw : 0;
    pend_bh_ = back ? bh : 0;
    pend_sw_ = spine ? sw : 0;
    pend_sh_ = spine ? sh : 0;

    /* The face follows the cover's aspect, fitted inside a common envelope so
     * a landscape scan makes a wide case and a portrait one a tall case. */
    const float art_aspect = (fw > 0 && fh > 0) ? (float)fw / (float)fh : 1.0f;
    if (art_aspect >= kBoxMaxW / kBoxMaxH) {
        box_w_ = kBoxMaxW;
        box_h_ = kBoxMaxW / art_aspect;
    } else {
        box_h_ = kBoxMaxH;
        box_w_ = kBoxMaxH * art_aspect;
    }
    box_dirty_ = true;
}

void Stage::destroy_box_faces()
{
    if (!gpu_) return;
    gpu_->destroy(box_body_);
    gpu_->destroy(box_front_);
    gpu_->destroy(box_back_);
    gpu_->destroy(box_spine_);
}

void Stage::set_shelf_slot(int slot, const uint8_t* rgba, int w, int h)
{
    if (!gpu_ || slot < 0 || slot >= 6) return;
    ShelfSlot& s = shelf_slots_[slot];
    if (s.tex.valid()) gpu_->destroy_texture(s.tex);
    if (s.body.index_count) gpu_->destroy(s.body);
    if (s.face.index_count) gpu_->destroy(s.face);
    s = ShelfSlot{};

    if (rgba && w > 0 && h > 0) {
        s.tex = gpu_->upload_texture(rgba, w, h);
        /* Shelf cases share one landscape footprint, like the reference row;
         * the cover is letterboxed inside the face instead of changing the
         * case shape. This keeps every neighbour the same width/height class
         * regardless of whether its scan is landscape, square or portrait. */
        s.w = kBoxMaxW;
        s.h = 0.95f;
        s.body = gpu_->upload(make_box(s.w, s.h, kBoxD));
        const UvRect uv = contain_uv(w, h, s.w, s.h);
        s.face = gpu_->upload(make_textured_quad(s.w, s.h, uv.u0, uv.v0, uv.u1, uv.v1));
    }
    dirty_ = true;
}

void Stage::set_series_row(bool on, int count)
{
    if (series_row_ && !on) {
        for (int i = 0; i < kSeriesSlots; ++i) {
            ShelfSlot& s = series_slots_[i];
            if (s.tex.valid()) gpu_->destroy_texture(s.tex);
            if (s.body.index_count) gpu_->destroy(s.body);
            if (s.face.index_count) gpu_->destroy(s.face);
            s = ShelfSlot{};
        }
        series_count_ = 0;
    }
    if (series_row_ != on || series_count_ != count) dirty_ = true;
    series_row_ = on;
    if (on) series_count_ = count < 0 ? 0 : count;
}

void Stage::set_series_slot(int slot, const uint8_t* rgba, int w, int h)
{
    if (!gpu_ || slot < 0 || slot >= kSeriesSlots) return;
    ShelfSlot& s = series_slots_[slot];
    if (s.tex.valid()) gpu_->destroy_texture(s.tex);
    if (s.body.index_count) gpu_->destroy(s.body);
    if (s.face.index_count) gpu_->destroy(s.face);
    s = ShelfSlot{};

    if (rgba && w > 0 && h > 0) {
        s.tex = gpu_->upload_texture(rgba, w, h);
        /* Unit cube/quad: the draw path applies the count-dependent case
         * aspect and world height, so one mesh serves every row length. */
        s.w = 1.0f;
        s.h = 1.0f;
        s.body = gpu_->upload(make_box(1.0f, 1.0f, kBoxD));
        const int visible = museum_series_visible(series_count_);
        const float face_aspect = visible > 0 ? museum_series_box_aspect(visible) : 1.2f;
        const UvRect uv = contain_uv(w, h, face_aspect, 1.0f);
        s.face = gpu_->upload(make_textured_quad(1.0f, 1.0f, uv.u0, uv.v0, uv.u1, uv.v1));
    }
    dirty_ = true;
}

/* ── genre hall ───────────────────────────────────────────────────────── */

void Stage::load_emblems(const std::string& data_dir)
{
    if (emblems_loaded_ || !gpu_ || data_dir.empty()) return;
    emblems_loaded_ = true;
    /* Walk the shared genre -> emblem table, de-duplicating repeated keys. */
    std::vector<std::string> keys;
    for (const MuseumGenreEmblem& m : kMuseumGenreEmblems) {
        const std::string key = m.emblem ? m.emblem : "";
        if (key.empty()) continue;
        if (std::find(keys.begin(), keys.end(), key) == keys.end())
            keys.push_back(key);
    }
    for (const std::string& key : keys) {
        const std::string path = data_dir + "/emblems/" + key + ".json";
        std::string doc;
        if (!read_text_file(path, &doc)) {
            std::fprintf(stderr, "[taiji-mum] emblem missing: %s\n", path.c_str());
            continue;
        }
        const char* size_at = json_array(doc.c_str(), "\"size\"");
        long size[3] = {0, 0, 0};
        const char* p = size_at;
        bool size_ok = p != nullptr;
        for (int i = 0; i < 3 && size_ok; ++i) {
            p = next_json_int(p, &size[i]);
            size_ok = p != nullptr;
        }
        const char* vox = json_array(doc.c_str(), "\"voxels\"");
        if (!size_ok || !vox) {
            std::fprintf(stderr, "[taiji-mum] emblem parse failed: %s\n", path.c_str());
            continue;
        }
        const float max_dim = (float)std::max(size[0], std::max(size[1], size[2]));
        if (max_dim < 1.0f) continue;
        const float unit = 1.0f / max_dim;

        struct Bucket {
            uint32_t key = 0;
            Mesh mesh;
            Color3 color{1.0f, 1.0f, 1.0f};
        };
        std::vector<Bucket> buckets;
        long v[5];
        const char* q = vox;
        while ((q = next_json_int(q, &v[0])) != nullptr) {
            if ((q = next_json_int(q, &v[1])) == nullptr) break;
            if ((q = next_json_int(q, &v[2])) == nullptr) break;
            if ((q = next_json_int(q, &v[3])) == nullptr) break;
            if ((q = next_json_int(q, &v[4])) == nullptr) break;
            const int mask = (int)v[4];
            if (mask == 0) continue;
            const Vec3 center{
                ((float)v[0] + 0.5f - (float)size[0] * 0.5f) * unit,
                ((float)v[1] + 0.5f - (float)size[1] * 0.5f) * unit,
                ((float)v[2] + 0.5f - (float)size[2] * 0.5f) * unit,
            };
            const uint32_t rgb = (uint32_t)v[3] & 0xFFFFFFu;
            /* Three shade bands recreate the original's per-cube jitter
             * without a vertex colour channel. */
            const uint32_t h = (uint32_t)((v[0] * 73856093) ^ (v[1] * 19349663) ^
                                         (v[2] * 83492791));
            const uint32_t band = h % 3u;
            const uint32_t key32 = rgb | (band << 24);
            int at = -1;
            for (size_t i = 0; i < buckets.size(); ++i)
                if (buckets[i].key == key32) { at = (int)i; break; }
            if (at < 0) {
                Bucket b;
                b.key = key32;
                const Color3 base = color_from_hex(rgb);
                const float jit = band == 0 ? 0.96f : (band == 1 ? 1.0f : 1.04f);
                b.color = Color3{base.r * jit, base.g * jit, base.b * jit};
                buckets.push_back(std::move(b));
                at = (int)buckets.size() - 1;
            }
            append_voxel_cube(buckets[(size_t)at].mesh, center, unit, mask);
        }
        if (buckets.empty()) continue;

        Emblem e;
        e.loaded = true;
        const float min_dim = (float)std::min(size[0], std::min(size[1], size[2]));
        e.fit = min_dim > max_dim * 0.60f ? 0.76f : 1.0f;
        e.parts.reserve(buckets.size());
        for (Bucket& b : buckets) {
            EmblemPart part;
            part.mesh = gpu_->upload(b.mesh);
            part.color = b.color;
            e.parts.push_back(part);
        }
        emblem_keys_.push_back(key);
        emblems_.push_back(std::move(e));
    }
    dirty_ = true;
}

const Stage::Emblem* Stage::genre_emblem_ptr() const
{
    if (genre_emblem_.empty()) return nullptr;
    for (size_t i = 0; i < emblem_keys_.size(); ++i)
        if (emblem_keys_[i] == genre_emblem_) return &emblems_[i];
    return nullptr;
}

void Stage::set_genre_row(bool on, const char* emblem, const char* initial, int count)
{
    if (genre_row_ && !on) {
        for (int i = 0; i < MUSEUM_GENRE_CASE_SLOTS; ++i) {
            ShelfSlot& s = genre_slots_[i];
            if (gpu_) {
                if (s.tex.valid()) gpu_->destroy_texture(s.tex);
                if (s.body.index_count) gpu_->destroy(s.body);
                if (s.face.index_count) gpu_->destroy(s.face);
                if (s.fill.index_count) gpu_->destroy(s.fill);
            }
            s = ShelfSlot{};
        }
        genre_count_ = 0;
        genre_emblem_.clear();
        genre_initial_.clear();
    }
    const std::string next = emblem ? emblem : "";
    const std::string next_initial = initial ? initial : "";
    if (genre_emblem_ != next || genre_initial_ != next_initial) {
        genre_emblem_ = next;
        genre_initial_ = next_initial;
        if (gpu_ && fallback_emblem_.index_count) {
            gpu_->destroy(fallback_emblem_);
            fallback_emblem_ = GpuMesh{};
        }
        fallback_key_.clear();
        dirty_ = true;
    }
    if (genre_row_ != on || genre_count_ != count) dirty_ = true;
    genre_row_ = on;
    if (on) genre_count_ = count < 0 ? 0 : count;
}

void Stage::set_genre_slot(int slot, const uint8_t* rgba, int w, int h)
{
    if (!gpu_ || slot < 0 || slot >= MUSEUM_GENRE_CASE_SLOTS) return;
    ShelfSlot& s = genre_slots_[slot];
    if (s.tex.valid()) gpu_->destroy_texture(s.tex);
    if (s.body.index_count) gpu_->destroy(s.body);
    if (s.face.index_count) gpu_->destroy(s.face);
    if (s.fill.index_count) gpu_->destroy(s.fill);
    s = ShelfSlot{};

    if (rgba && w > 0 && h > 0) {
        s.tex = gpu_->upload_texture(rgba, w, h);
        s.w = 1.0f;
        s.h = 1.0f;
        s.body = gpu_->upload(make_box(1.0f, 1.0f, kBoxD));
        /* Two copies of the same front:
         *  - `fill` is cover-cropped across the whole case, dimmed, so the
         *    face never looks like a blank slab;
         *  - `face` is the whole art letterboxed on top, so nothing is cut. */
        const float face_aspect = MUSEUM_GENRE_CASE_ASPECT;
        const float art_aspect = (float)w / (float)h;
        const UvRect cover = contain_uv(w, h, face_aspect, 1.0f);
        s.fill = gpu_->upload(make_textured_quad(1.0f, 1.0f, cover.u0, cover.v0,
                                                 cover.u1, cover.v1));
        float qw = 1.0f, qh = 1.0f;
        if (art_aspect > face_aspect) qh = face_aspect / art_aspect;
        else if (art_aspect > 0.0f) qw = art_aspect / face_aspect;
        s.face = gpu_->upload(make_textured_quad(qw, qh, 0.0f, 0.0f, 1.0f, 1.0f));
    }
    dirty_ = true;
}


/* ── publisher hall ───────────────────────────────────────────────────── */

void Stage::set_publisher_row(bool on, int count)
{
    if (publisher_row_ && !on) {
        for (int i = 0; i < 3; ++i) {
            if (gpu_ && publisher_racks_[i].tex.valid())
                gpu_->destroy_texture(publisher_racks_[i].tex);
            publisher_racks_[i] = PubRack{};
        }
        publisher_count_ = 0;
    }
    if (publisher_row_ != on || publisher_count_ != count) dirty_ = true;
    publisher_row_ = on;
    if (on) publisher_count_ = count < 0 ? 0 : count;
}

void Stage::set_publisher_rack(int slot, const uint8_t* rgba, int w, int h)
{
    if (!gpu_ || slot < 0 || slot >= 3) return;
    PubRack& r = publisher_racks_[slot];
    if (r.tex.valid()) gpu_->destroy_texture(r.tex);
    r = PubRack{};
    if (rgba && w > 0 && h > 0) r.tex = gpu_->upload_texture(rgba, w, h);
    dirty_ = true;
}


void Stage::set_screen_texture(const uint8_t* rgba, int w, int h)
{
    if (rgba && w > 0 && h > 0) {
        pending_screen_.assign(rgba, rgba + (size_t)w * (size_t)h * 4);
        pending_screen_w_ = w;
        pending_screen_h_ = h;
    } else {
        pending_screen_.clear();
        pending_screen_w_ = pending_screen_h_ = 0;
    }
    screen_dirty_ = true;
}

void Stage::build_cart_meshes()
{
    if (!gpu_ || cart_built_) return;
    Mesh shell_mesh, label_mesh, screw_mesh;
    build_gba_cartridge(&shell_mesh, &label_mesh, &screw_mesh);
    cart_shell_ = gpu_->upload(shell_mesh);
    cart_label_ = gpu_->upload(label_mesh);
    cart_screw_ = gpu_->upload(screw_mesh);
    cart_built_ = true;
}

void Stage::load_models(const std::string& dir)
{
    static const char* kFiles[3] = {"gba.pmm", "gbc.pmm", "gb.pmm"};
    for (int i = 0; i < 3; ++i) {
        std::vector<ModelPart> parts;
        if (!load_pmm(dir + "/models/" + kFiles[i], &parts) || parts.empty()) {
            fprintf(stderr, "[model] failed to load %s\n", (dir + "/models/" + kFiles[i]).c_str());
            continue;
        }
        ModelEntry& m = models_[i];
        m.parts.reserve(parts.size());
        m.base.reserve(parts.size());
        m.role.reserve(parts.size());
        m.opacity.reserve(parts.size());
        for (ModelPart& p : parts) {
            m.parts.push_back(gpu_->upload(p.mesh));
            m.base.push_back(p.base);
            m.role.push_back(p.role);
            m.opacity.push_back(p.opacity);
        }
        /* Uniform per-model gain so a light grey DMG and a dark indigo GBA
         * read at a similar brightness without shifting either hue. */
        float sum = 0.0f;
        int count = 0;
        for (size_t k = 0; k < m.base.size(); ++k) {
            if (m.role[k] == 2) continue; /* skip screens / dark trim */
            sum += 0.299f * m.base[k].r + 0.587f * m.base[k].g + 0.114f * m.base[k].b;
            ++count;
        }
        const float mean = count ? sum / (float)count : 0.5f;
        m.gain = std::min(3.0f, std::max(1.0f, 0.50f / std::max(mean, 0.02f)));
        /* Largest part = the neutral master shell; the brightest role-0 part
         * gives the shell colour to paint it with. */
        size_t largest = 0;
        for (size_t k = 0; k < m.parts.size(); ++k) {
            if (m.parts[k].vertex_count > m.parts[largest].vertex_count) largest = k;
        }
        m.largest = (int)largest;
        m.shell_col = Color3{0.5f, 0.5f, 0.5f};
        int best = -1;
        for (size_t k = 0; k < m.base.size(); ++k) {
            if (m.role[k] != 0) continue;
            if (best < 0 || m.parts[k].vertex_count > m.parts[best].vertex_count) best = (int)k;
        }
        if (best >= 0) m.shell_col = m.base[best];
        m.loaded = true;
    }
}

void Stage::build_consoles()
{
    if (!gpu_) return;
    /* The shells are modelled by tools/gen_console.py: chamfered body, a real
     * display well, and the controls as their own meshes. */
    Mesh body, screen, controls;
    for (int i = 0; i < 3; ++i) {
        if (i == 0) build_gba_console(&body, &screen, &controls, &picker_dims_[i][0],
                                      &picker_dims_[i][1], &picker_dims_[i][2]);
        else if (i == 1) build_gbc_console(&body, &screen, &controls, &picker_dims_[i][0],
                                           &picker_dims_[i][1], &picker_dims_[i][2]);
        else build_dmg_console(&body, &screen, &controls, &picker_dims_[i][0],
                               &picker_dims_[i][1], &picker_dims_[i][2]);
        picker_shell_[i] = gpu_->upload(body);
        /* Front-face print (bezel, brand line, LED, grille) as a decal quad. */
        {
            const unsigned char* rgba = console_decal_rgba(i);
            if (rgba) {
                decal_tex_[i] = gpu_->upload_texture(rgba, kConsoleDecalSize, kConsoleDecalSize);
                Mesh quad = make_textured_quad(picker_dims_[i][0], picker_dims_[i][1],
                                               0.0f, 0.0f, 1.0f, 1.0f);
                picker_decal_[i] = gpu_->upload(quad);
            }
        }
        picker_screen_[i] = gpu_->upload(screen);
        picker_ctrl_[i] = gpu_->upload(controls);
    }
}

void Stage::rebuild_box_faces()
{
    if (!gpu_) return;
    destroy_box_faces();
    box_body_ = gpu_->upload(make_box(box_w_, box_h_, kBoxD));

    const UvRect f = contain_uv(pend_fw_, pend_fh_, box_w_, box_h_);
    box_front_ = gpu_->upload(make_textured_quad(box_w_, box_h_, f.u0, f.v0, f.u1, f.v1));

    const UvRect b = contain_uv(pend_bw_, pend_bh_, box_w_, box_h_);
    box_back_ = gpu_->upload(make_textured_quad(box_w_, box_h_, b.u0, b.v0, b.u1, b.v1));

    /* Spine: the pack stores it as a horizontal strip, so the quad is built
     * lying on its side and spun upright again by the model matrix. */
    const UvRect s = contain_uv(pend_sw_, pend_sh_, box_h_, kBoxD);
    box_spine_ = gpu_->upload(make_textured_quad(box_h_, kBoxD, s.u0, s.v0, s.u1, s.v1));
}

void Stage::upload_box_textures()
{
    if (!box_dirty_ || !gpu_) return;
    if (front_tex_.valid()) gpu_->destroy_texture(front_tex_);
    if (back_tex_.valid()) gpu_->destroy_texture(back_tex_);
    if (spine_tex_.valid()) gpu_->destroy_texture(spine_tex_);
    front_tex_ = pend_front_.empty() ? GpuTexture{}
                                     : gpu_->upload_texture(pend_front_.data(), pend_fw_,
                                                            pend_fh_);
    back_tex_ = pend_back_.empty() ? GpuTexture{}
                                   : gpu_->upload_texture(pend_back_.data(), pend_bw_, pend_bh_);
    spine_tex_ = pend_spine_.empty() ? GpuTexture{}
                                     : gpu_->upload_texture(pend_spine_.data(), pend_sw_,
                                                            pend_sh_);
    rebuild_box_faces();
    box_dirty_ = false;
}

void Stage::resize(int out_w, int out_h)
{
    if (out_w < 64 || out_h < 64) return;
    if (out_w == out_w_ && out_h == out_h_) return;
    out_w_ = out_w;
    out_h_ = out_h;
    if (gpu_) gpu_->resize(out_w_, out_h_);
    dirty_ = true;
}

void Stage::reset_view()
{
    t_ = 0.0;
    yaw_offset_ = 0.0f;
    spin_vel_ = 0.0f;
    spin_idle_ = 1.0f;
    dirty_ = true;
}

void Stage::spin_drag(float radians, double dt)
{
    yaw_offset_ += radians;
    if (dt > 1e-4) {
        const float v = radians / (float)dt;
        spin_vel_ = lerpf(spin_vel_, v, 0.45f);
    }
    spin_idle_ = 0.0f;
}

void Stage::spin_rate(float radians_per_sec, double dt)
{
    yaw_offset_ += radians_per_sec * (float)dt;
    spin_vel_ = radians_per_sec;
    spin_idle_ = 0.0f;
}

void Stage::shelf_motion(bool on)
{
    if (shelf_anim_on_ == on) return;
    shelf_anim_on_ = on;
    if (!on) {
        /* reduce_motion: settle whatever is running, no animation from here. */
        trans_kind_ = kTransNone;
        trans_phase_ = kPhaseNone;
        trans_t_ = 0.0;
        trans_dur_ = 0.0;
        swap_slide_ = 1.0f;
        move_slide_ = 0.0f;
        pose_fade_ = 1.0f;
        dirty_ = true;
    }
}

void Stage::shelf_swap(int dir)
{
    swap_dir_ = dir >= 0 ? 1 : -1;

    if (dir == 0 || !shelf_anim_on_) {
        /* reduce_motion / no direction: no motion at all. */
        trans_kind_ = kTransNone;
        trans_phase_ = kPhaseNone;
        trans_t_ = 0.0;
        trans_dur_ = 0.0;
        return;
    }
    /* Out phase: the whole hall slides SWAP_OUT to the side (ease-in).  When
     * a swap is interrupted the new one re-times from the pose it is at, so a
     * quick double tap keeps speed instead of restarting. */
    trans_kind_ = kTransSwap;
    trans_phase_ = kPhaseOut;
    trans_t_ = 0.0;
    trans_dur_ = kSwapOut * (double)(1.0f - (1.0f - swap_slide_) * 0.75f);
    if (trans_dur_ < 0.04) trans_dur_ = 0.04;
    dirty_ = true;
}

void Stage::shelf_move(int dir)
{
    if (dir == 0 || !shelf_anim_on_) {
        trans_kind_ = kTransNone;
        trans_phase_ = kPhaseNone;
        trans_t_ = 0.0;
        trans_dur_ = 0.0;
        move_slide_ = 0.0f;
        pose_fade_ = 1.0f;
        return;
    }
    /* Cases travel one slot in the pressed direction over 0.42 s (ease-out).
     * A cancelled move keeps its live pose and carries on from there, so a
     * fast double press never jumps; a settled row starts from the edge. */
    trans_kind_ = kTransMove;
    trans_phase_ = kPhaseNone;
    trans_t_ = 0.0;
    /* Re-time so the remaining leg still runs at the showcase's speed. */
    trans_dur_ = kMoveTime * (double)(1.0f - move_slide_ * 0.7f);
    if (trans_dur_ < 0.05) trans_dur_ = 0.05;
    dirty_ = true;
}

void Stage::shelf_bring_on()
{

    /* The rebuild installed the new hall; slide it back in from the frame
     * edge (SWAP_IN, ease-out) unless reduce_motion asks for a snap. */
    if (!shelf_anim_on_ || trans_kind_ != kTransSwap || trans_phase_ != kPhaseWait) {
        trans_kind_ = kTransNone;
        trans_phase_ = kPhaseNone;
        trans_t_ = 0.0;
        trans_dur_ = 0.0;
        swap_slide_ = 1.0f;
        dirty_ = true;
        return;
    }
    trans_phase_ = kPhaseIn;
    trans_t_ = 0.0;
    trans_dur_ = kSwapIn;
    swap_slide_ = 0.0f;
    dirty_ = true;
}

void Stage::update(double dt, float focus, float open_amount)
{
    t_ += dt;
    boot_t_ += dt;

    /* Coast after a drag or a stick flick, then let the idle rotation resume. */
    spin_idle_ += (float)dt;
    if (spin_idle_ > 0.06f && std::fabs(spin_vel_) > 0.02f) {
        spin_vel_ = std::max(-14.0f, std::min(14.0f, spin_vel_));
        yaw_offset_ += spin_vel_ * (float)dt;
        spin_vel_ *= std::exp(-2.1f * (float)dt);
    } else if (spin_idle_ > 0.06f) {
        spin_vel_ = 0.0f;
    }
    const float k = (float)std::min(1.0, dt * 8.0);
    focus_smooth_ = lerpf(focus_smooth_, focus, k);
    /* Platform picker: ease the slot position so switching slides instead of
     * snapping. Frame-rate independent, settles in ~0.25 s. */
    {
        const float ka = std::getenv("PM_NOANIM") ? 1.0f : (float)std::min(1.0, dt * 9.0);
        picker_anim_ += ((float)picker_index_ - picker_anim_) * ka;
        if (std::fabs((float)picker_index_ - picker_anim_) < 0.001f) {
            picker_anim_ = (float)picker_index_;
        }
    }

    {
        /* The settings page keeps the picker and slides it left, so the
         * machines, dust and light shafts all travel together. */
        const float target = settings_ ? 1.0f : 0.0f;
        const float ks = (float)std::min(1.0, dt * 7.5);
        settings_shift_ += (target - settings_shift_) * ks;
        if (std::fabs(target - settings_shift_) < 0.001f) settings_shift_ = target;
    }

    /* ── shelf transitions ──────────────────────────────────────────────
     * Swap:    out 0.14 s (ease-in) -> wait for the UI rebuild that installs
     *          the new hall (shelf_bring_on) -> in 0.30 s (ease-out).
     * Move:    one case slot over 0.42 s (ease-out).
     * swap_slide_ / move_slide_ are the eased poses build_scene() reads. */
    if (!shelf_anim_on_) {
        if (trans_kind_ != kTransNone || swap_slide_ != 1.0f || move_slide_ != 0.0f)
            dirty_ = true;
        trans_kind_ = kTransNone;
        trans_phase_ = kPhaseNone;
        trans_t_ = 0.0;
        trans_dur_ = 0.0;
        swap_slide_ = 1.0f;
        move_slide_ = 0.0f;
        pose_fade_ = 1.0f;
    } else if (trans_kind_ != kTransNone && trans_dur_ > 0.0) {
        dirty_ = true;
        trans_t_ += dt;
        float p = (float)(trans_t_ / trans_dur_);
        const bool done = p >= 1.0f;
        if (p > 1.0f) p = 1.0f;
        if (trans_kind_ == kTransSwap) {
            if (trans_phase_ == kPhaseOut) {
                swap_slide_ = 1.0f - ease_in_quad(p);
                if (done) {
                    /* Hall is out of frame: hold until the UI rebuild lands. */
                    swap_slide_ = 0.0f;
                    trans_phase_ = kPhaseWait;
                }
            } else if (trans_phase_ == kPhaseIn) {
                swap_slide_ = ease_out_cubic(p);
                if (done) {
                    swap_slide_ = 1.0f;
                    trans_kind_ = kTransNone;
                    trans_phase_ = kPhaseNone;
                }
            }
        } else if (trans_kind_ == kTransMove) {
            move_slide_ = 1.0f - ease_out_cubic(p);
            /* Cases that are still travelling read dimmer, as if the old row
             * were dissolving while the new one arrives. */
            pose_fade_ = 0.45f + 0.55f * (1.0f - move_slide_);
            if (done) {
                move_slide_ = 0.0f;
                pose_fade_ = 1.0f;
                trans_kind_ = kTransNone;
                trans_phase_ = kPhaseNone;
            }
        }
    }

    if (std::fabs(dim_target_ - dim_) > 0.002f) {
        /* Separate, slower rate: the exhibit slide is the one motion the user
         * watches, so give it ~0.4 s instead of snapping with the camera. */
        const float kd = (float)std::min(1.0, dt * 4.2);
        dim_ = lerpf(dim_, dim_target_, kd);
    }
    /* The camera drifts continuously, so the hall animates while visible. */
    dirty_ = true;
}

void Stage::upload_accent_textures()
{
    if (!gpu_) return;
    constexpr int kTW = 16, kTH = 128;
    for (int a = 0; a < 4; ++a) {
        const float tr = ((palette::platform_accent(a) >> 16) & 0xff) / 255.0f;
        const float tg = ((palette::platform_accent(a) >> 8) & 0xff) / 255.0f;
        const float tb = (palette::platform_accent(a) & 0xff) / 255.0f;
        std::vector<uint8_t> tex((size_t)kTW * kTH * 4);
        for (int y = 0; y < kTH; ++y) {
            const float v = (float)y / (float)(kTH - 1);
            const float fade = std::pow(1.0f - v, 1.9f);
            for (int x = 0; x < kTW; ++x) {
                uint8_t* p4 = &tex[((size_t)y * kTW + x) * 4];
                p4[0] = (uint8_t)(255.0f * tr);
                p4[1] = (uint8_t)(255.0f * tg);
                p4[2] = (uint8_t)(255.0f * tb);
                p4[3] = (uint8_t)(225.0f * fade);
            }
        }
        if (picker_beam_tex_[a].valid()) gpu_->destroy_texture(picker_beam_tex_[a]);
        picker_beam_tex_[a] = gpu_->upload_texture(tex.data(), kTW, kTH);
    }

    constexpr int kN = 64;
    for (int a = 0; a < 4; ++a) {
        /* Use the sRGB accent directly: the texture is authored in display
         * space, and linear values came out too dark. */
        const float tr = ((palette::platform_accent(a) >> 16) & 0xff) / 255.0f;
        const float tg = ((palette::platform_accent(a) >> 8) & 0xff) / 255.0f;
        const float tb = (palette::platform_accent(a) & 0xff) / 255.0f;
        std::vector<uint8_t> g((size_t)kN * kN * 4);
        for (int y = 0; y < kN; ++y) {
            for (int x = 0; x < kN; ++x) {
                const float dx = (x + 0.5f) / kN * 2.0f - 1.0f;
                const float dy = (y + 0.5f) / kN * 2.0f - 1.0f;
                const float r = std::sqrt(dx * dx + dy * dy);
                const float f = std::max(0.0f, 1.0f - r);
                const float e = f * f * (3.0f - 2.0f * f);
                g[((size_t)y * kN + x) * 4 + 0] = (uint8_t)(255.0f * tr * e);
                g[((size_t)y * kN + x) * 4 + 1] = (uint8_t)(255.0f * tg * e);
                g[((size_t)y * kN + x) * 4 + 2] = (uint8_t)(255.0f * tb * e);
                g[((size_t)y * kN + x) * 4 + 3] = (uint8_t)(255.0f * e);
            }
        }
        if (accent_glow_[a].valid()) gpu_->destroy_texture(accent_glow_[a]);
        accent_glow_[a] = gpu_->upload_texture(g.data(), kN, kN);
    }
    accent_dirty_ = false;
}

void Stage::build_scene(float focus, float open_amount)
{
    if (!gpu_) return;

    if (accent_dirty_) upload_accent_textures();

    if (picker_) {
        if (!consoles_built_) {
            build_consoles();
            consoles_built_ = true;
        }
        if (particle_quad_.index_count == 0) {
            /* A crisp little square: matches the reference's drifting pixels. */
            std::vector<uint8_t> px(8 * 8 * 4, 255);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const int d = std::max(std::abs(x - 3), std::abs(y - 3));
                    const uint8_t a = (uint8_t)(d <= 2 ? 255 : (d == 3 ? 140 : 0));
                    px[(y * 8 + x) * 4 + 3] = a;
                }
            }
            particle_tex_ = gpu_->upload_texture(px.data(), 8, 8);
            /* Light cone: side surface only, UV v = height fraction, so a
             * vertical gradient texture fades the beam out towards the top. */
            {
                constexpr int kSeg = 48;
                Mesh beam;
                const float h = 1.95f;
                for (int i = 0; i <= kSeg; ++i) {
                    const float a = 2.0f * 3.14159265f * (float)i / (float)kSeg;
                    const float ca = std::cos(a), sa = std::sin(a);
                    const float r0 = 0.10f, r1 = 0.88f;
                    beam.positions.push_back({ca * r0, 0.0f, sa * r0});
                    beam.normals.push_back({ca, 0.0f, sa});
                    beam.uvs.push_back({std::fabs(std::sin(a)), 1.0f});
                    beam.positions.push_back({ca * r1, h, sa * r1});
                    beam.normals.push_back({ca, 0.0f, sa});
                    beam.uvs.push_back({std::fabs(std::sin(a)), 0.0f});
                    if (i < kSeg) {
                        const uint32_t b = (uint32_t)(i * 2);
                        beam.indices.insert(beam.indices.end(),
                                            {b, b + 1, b + 3, b, b + 3, b + 2});
                    }
                }
                beam_mesh_ = gpu_->upload(beam);
                glow_sphere_ = gpu_->upload(make_sphere(1.0f, 48, 32));
                glow_ring_ = gpu_->upload(make_torus(0.42f, 0.030f, 96, 8));
                /* Soft glow disc: UV.x carries (1 - radius) so the shader can
                 * fade alpha per vertex -- a real additive light blob instead of
                 * a hard-edged shape. */
                {
                    /* Vertical column: subdivided quad, uv.x = side falloff (flat
                     * in the middle, soft at the edges), uv.y = top/bottom fade. */
                    constexpr int kCols = 32, kRows = 64;
                    Mesh col;
                    for (int r = 0; r <= kRows; ++r) {
                        const float v = (float)r / (float)kRows;
                        /* Soft vertical falloff: brightest just above centre,
                         * still present at both screen edges like the desktop
                         * backdrop instead of a hard column. */
                        const float cy = (v - 0.48f) * 2.0f;
                        /* Smooth cosine bell: no cusp at the centre, otherwise
                         * the column shows a bright hairline down its middle. */
                        const float fy = 0.30f +
                                         0.70f * std::pow(std::cos(cy * 0.5f * 3.14159265f), 1.2f);
                        for (int cIdx = 0; cIdx <= kCols; ++cIdx) {
                            const float u = (float)cIdx / (float)kCols;
                            const float cx = (u - 0.5f) * 2.0f;
                            const float fx = std::pow(std::max(0.0f, std::cos(cx * 0.5f * 3.14159265f)), 2.0f);
                            col.positions.push_back({u - 0.5f, v - 0.5f, 0.0f});
                            col.normals.push_back({0.0f, 0.0f, 1.0f});
                            col.uvs.push_back({fx, fy});
                        }
                    }
                    for (int r = 0; r < kRows; ++r) {
                        for (int cIdx = 0; cIdx < kCols; ++cIdx) {
                            const uint32_t a = (uint32_t)(r * (kCols + 1) + cIdx);
                            const uint32_t b = a + (uint32_t)(kCols + 1);
                            col.indices.insert(col.indices.end(),
                                               {a, b, a + 1, a + 1, b, b + 1});
                        }
                    }
                    glow_bar_ = gpu_->upload(col);
                }
                {
                    constexpr int kSeg = 64, kRings = 12;
                    Mesh disc;
                    disc.positions.push_back({0.0f, 0.0f, 0.0f});
                    disc.normals.push_back({0.0f, 0.0f, 1.0f});
                    disc.uvs.push_back({1.0f, 1.0f});
                    for (int ring = 1; ring <= kRings; ++ring) {
                        const float r = (float)ring / (float)kRings;
                        for (int i = 0; i <= kSeg; ++i) {
                            const float a = 2.0f * 3.14159265f * (float)i / (float)kSeg;
                            disc.positions.push_back({std::cos(a) * r, std::sin(a) * r, 0.0f});
                            disc.normals.push_back({0.0f, 0.0f, 1.0f});
                            disc.uvs.push_back({std::pow(1.0f - r, 1.6f), 1.0f});
                        }
                    }
                    for (int i = 0; i < kSeg; ++i) {
                        disc.indices.insert(disc.indices.end(),
                                            {0, (uint32_t)(1 + i), (uint32_t)(2 + i)});
                    }
                    for (int ring = 1; ring < kRings; ++ring) {
                        const uint32_t b0 = (uint32_t)(1 + (ring - 1) * (kSeg + 1));
                        const uint32_t b1 = (uint32_t)(1 + ring * (kSeg + 1));
                        for (int i = 0; i < kSeg; ++i) {
                            disc.indices.insert(disc.indices.end(),
                                                {b0 + (uint32_t)i, b1 + (uint32_t)i,
                                                 b0 + (uint32_t)i + 1, b0 + (uint32_t)i + 1,
                                                 b1 + (uint32_t)i, b1 + (uint32_t)i + 1});
                        }
                    }
                    glow_disc_ = gpu_->upload(disc);
                }
                /* Halo: concentric thin rings, drawn additively with decreasing
                 * alpha. Geometry-only, because textured quads do not survive
                 * this path, and this gives a smooth radial falloff. */
                for (int i = 0; i < 10; ++i) {
                    const float t = (float)i / 9.0f;
                    const float r = 0.46f + 0.40f * t;
                    glow_rings_[i] = gpu_->upload(make_torus(r, 0.018f + 0.022f * t, 96, 4));
                }

            }
            {
                std::vector<uint8_t> solid(8 * 8 * 4);
                for (size_t k = 0; k < solid.size(); k += 4) {
                    solid[k] = 255; solid[k + 1] = 0; solid[k + 2] = 0; solid[k + 3] = 255;
                }
                solid_tex_ = gpu_->upload_texture(solid.data(), 8, 8);
            }
            particle_quad_ = gpu_->upload(make_plane(1.0f, 1.0f, 1, 1));
            shadow_quad_ = gpu_->upload(make_textured_quad(1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f));
            if (!glow_tex_.valid()) {
                /* Soft radial falloff for the hero halo. */
                constexpr int kN = 64;
                std::vector<uint8_t> glow((size_t)kN * kN * 4, 255);
                for (int y = 0; y < kN; ++y) {
                    for (int x = 0; x < kN; ++x) {
                        const float dx = (x + 0.5f) / kN * 2.0f - 1.0f;
                        const float dy = (y + 0.5f) / kN * 2.0f - 1.0f;
                        const float r = std::sqrt(dx * dx + dy * dy);
                        const float a = std::max(0.0f, 1.0f - r);
                        glow[((size_t)y * kN + x) * 4 + 3] =
                            (uint8_t)(255.0f * a * a * (3.0f - 2.0f * a));
                    }
                }
                glow_tex_ = gpu_->upload_texture(glow.data(), kN, kN);
            }
        }
        build_cart_meshes();
        /* Platform picker: four machines in a row, the selected one lifted and
         * slightly turned. */
        GpuCamera cam;
        cam.eye = {0.0f, 0.42f, 4.55f};
        cam.target = {0.0f, 0.02f, 0.0f};
        cam.fov_deg = 32.0f;
        gpu_->begin_frame(cam, color_from_hex(theme_.bg_top),
                          color_from_hex(theme_.bg_bottom));
        {
            /* The picker is a bright shelf, unlike the hall: push the key and
             * fill well above 1.0 so the shells read against the dark backdrop. */
            const Color3 key_col = color_from_hex(0xFFFFFF);
            GpuLight key = make_light({0.10f, 0.30f, 0.95f}, key_col);
            key.intensity = 2.6f;
            gpu_->set_key_light(key);
        }
        {
            const Color3 fill_col = color_from_hex(0x5B6DFF);
            GpuLight fill = make_light({-0.60f, 0.20f, 0.30f}, fill_col);
            fill.intensity = 0.55f;
            gpu_->set_fill_light(fill);
        }
        /* Accent light: the selected machine is washed in its own colour, the
         * way the reference glows behind the hero item. */
        const uint32_t accent_hex = palette::platform_accent(picker_index_);
        {
            GpuLight rim = make_light({0.10f, -0.05f, -0.90f}, color_from_hex(accent_hex));
            rim.intensity = 1.3f;
            gpu_->set_rim_light(rim);
        }
        {
            /* Museum shelf spot above the hero: illuminates the shells at their
             * true colour instead of brightening the materials themselves. */
            GpuSpot spot;
            spot.position = {0.0f, 1.90f, 2.10f};
            spot.direction = normalize(Vec3{0.0f, -1.0f, -0.55f});
            spot.color = color_from_hex(0xFFF6E8);
            spot.inner_cos = 0.80f;
            spot.outer_cos = 0.30f;
            spot.intensity = 0.0f;   /* the picker relies on the unlit term only */
            spot.range = 12.0f;
            gpu_->set_spot_light(spot);
        }
        gpu_->set_flags(0.0f, 0.0f);  /* args are (fog, bloom) */
        gpu_->set_exposure(1.0f);
        gpu_->set_fade(1.0f);  /* the picker has no boot fade */

        /* Light cone rising from the pedestal behind the hero. Drawn twice — a
         * tight core plus a wider, fainter shell — so the left/right edges fade
         * into the background instead of ending on a hard silhouette. */
        /* Light body: an additive ellipsoid behind the hero. Its core is pushed
         * above the bloom threshold, so the post pass turns it into a soft halo
         * -- additive blending is what keeps the machine's own colours intact. */
        if (glow_sphere_.index_count > 0) {
            const Color3 acc = color_from_hex(palette::platform_accent(picker_index_));
            const bool light = theme_.light_bg;
            GpuMaterial glow;
            glow.unlit = true;
            glow.additive = !light;
            glow.albedo = light ? Color3{acc.r * 0.78f, acc.g * 0.78f, acc.b * 0.78f}
                                : Color3{acc.r * 2.3f, acc.g * 2.3f, acc.b * 2.3f};
            glow.opacity = light ? 0.55f : 0.42f;
            glow.vertex_alpha = true;
            if (light) glow.albedo = Color3{acc.r * 0.82f, acc.g * 0.82f, acc.b * 0.82f};
            else glow.albedo = Color3{acc.r * 0.85f, acc.g * 0.85f, acc.b * 0.85f};
            glow.opacity = light ? 0.72f : 0.40f;
            if (glow_bar_.index_count > 0) {
                /* One shaft shape for every theme. The paper-white look sets
                 * the reference footprint; dark themes are a touch narrower
                 * and dimmer so the shaft does not flood the screen. */
                const float wash_w = light ? 5.40f : 4.90f;
                const float core_w = light ? 3.00f : 2.40f;
                glow.opacity = light ? 0.46f : 0.30f;
                gpu_->draw(glow_bar_, Mat4::translate({-1.24f * settings_shift_,
                                                      0.02f, -0.95f}) *
                                          Mat4::scale({wash_w, 7.60f, 1.0f}),
                           glow);
                glow.opacity = light ? 0.30f : 0.18f;
                gpu_->draw(glow_bar_, Mat4::translate({-1.24f * settings_shift_,
                                                      0.02f, -0.90f}) *
                                          Mat4::scale({core_w, 5.60f, 1.0f}),
                           glow);
                triangles_ += glow_bar_.vertex_count / 3 * 2;
            }
        }

        /* Drifting dust: additive squares that give the dark shelf some life. */
        if (particle_quad_.index_count > 0) {
            GpuMaterial dust;
            const bool light = theme_.light_bg;
            dust.unlit = true;
            dust.additive = !light;
            dust.texture = light ? GpuTexture{} : particle_tex_;
            {
                const Color3 acc = color_from_hex(palette::platform_accent(picker_index_));
                if (light) {
                    dust.albedo = Color3{acc.r * 0.95f, acc.g * 0.95f, acc.b * 0.95f};
                    dust.opacity = 1.0f;
                } else {
                    dust.albedo = Color3{0.55f + acc.r * 0.9f, 0.55f + acc.g * 0.9f,
                                         0.55f + acc.b * 0.9f};
                }
            }
            for (int k = 0; k < 56; ++k) {
                /* Deterministic scatter + slow upward drift. */
                const float h1 = std::sin((float)(k * 12.9898)) * 43758.5453f;
                const float h2 = std::sin((float)(k * 78.233)) * 12345.6789f;
                const float fx = (h1 - std::floor(h1));
                const float fy = (h2 - std::floor(h2));
                const float speed = 0.05f + 0.09f * fx;
                /* Motes live inside the beam: from the emitter up past the top. */
                constexpr float kY0 = -1.30f, kY1 = 1.25f, kSpan = kY1 - kY0;
                float y = kY0 + fy * kSpan + (float)std::fmod(t_ * speed, kSpan);
                y = std::fmod(y - kY0, kSpan) + kY0;
                /* Confine the dust to the beam's cone so it reads as motes in
                 * the light rather than random noise. */
                const float t01 = std::max(0.0f, std::min(1.0f, (y - kY0) / kSpan));
                const float radius = 0.35f + 0.55f * t01;
                const float ang = fx * 6.28318f;
                const float x = std::cos(ang) * radius * (0.4f + 0.6f * fy) +
                                settings_shift_ * -1.24f;
                const float z = -0.25f + std::sin(ang) * radius * (0.4f + 0.6f * fy);
                const float sz = 0.018f + 0.022f * fy;
                const float tw = 0.35f + 0.45f * (0.5f + 0.5f * std::sin((float)t_ * 1.7f + k));
                dust.opacity = tw * (fy > 0.25f ? 1.0f : 0.45f);
                /* make_plane lies in XZ; turn it to face the camera. */
                gpu_->draw(particle_quad_,
                           Mat4::translate({x, y, z}) * Mat4::rotate_x(1.5707964f) *
                               Mat4::scale({sz, sz, sz}),
                           dust);
            }
            triangles_ += 0;
        }

        /* Hero plus satellites: the selected machine stands in the middle and
         * the others hover smaller and further back, the way the original
         * arranges its shelf. */
        /* Slot poses at displacement d = -2..2 (0 = hero). The draw interpolates
         * between neighbouring poses using the eased picker_anim_, so a left or
         * right press slides the whole row instead of swapping instantly. */
        static const struct {
            float x, y, z, s, rot;
        } kPose[5] = {
            {-2.55f, 0.10f, -1.35f, 0.30f, 0.60f},  /* d = -2 */
            {-1.72f, 0.10f, -0.70f, 0.44f, 0.38f},  /* d = -1 */
            {0.00f, -0.02f, 0.00f, 1.00f, 0.00f},   /* d =  0 */
            {1.62f, 0.12f, -0.55f, 0.46f, -0.35f},  /* d =  1 */
            {2.35f, -0.08f, -1.20f, 0.32f, -0.58f}, /* d =  2 */
        };
        auto pose_at = [&](float d) {
            const float clamped = std::max(-2.0f, std::min(2.0f, d));
            const float f = std::floor(clamped);
            const float t = clamped - f;
            const int i0 = (int)(f + 2.0f);
            const int i1 = std::min(4, i0 + 1);
            const float a = t;
            return Vec4{
                kPose[i0].x + (kPose[i1].x - kPose[i0].x) * a,
                kPose[i0].y + (kPose[i1].y - kPose[i0].y) * a,
                kPose[i0].z + (kPose[i1].z - kPose[i0].z) * a,
                kPose[i0].s + (kPose[i1].s - kPose[i0].s) * a,
            };
        };
        auto rot_at = [&](float d) {
            const float clamped = std::max(-2.0f, std::min(2.0f, d));
            const float f = std::floor(clamped);
            const float t = clamped - f;
            const int i0 = (int)(f + 2.0f);
            const int i1 = std::min(4, i0 + 1);
            return kPose[i0].rot + (kPose[i1].rot - kPose[i0].rot) * t;
        };
        for (int i = 0; i < 4; ++i) {
            float d = (float)i - picker_anim_;
            while (d > 2.0f) d -= 4.0f;
            while (d < -2.0f) d += 4.0f;
            const bool sel = std::fabs(d) < 0.5f;
            const Vec4 pose = pose_at(d);
            const float x = pose.x + settings_shift_ * -1.24f;
            const float lift = pose.y + settings_shift_ * 0.04f;
            const float zz = pose.z;
            const float rot = rot_at(d);
            const float s = pose.w * (0.95f + settings_shift_ * 0.14f);
            const Mat4 base = Mat4::translate({x, lift, zz}) * Mat4::rotate_y(rot) *
                              Mat4::scale({s, s, s});

            if (i == 3) {
                /* The cartridge uses the baked model from the APK. */
                if (cart_shell_.index_count > 0) {
                    GpuMaterial m;
                    m.albedo = color_from_hex(0x8E9BE8);
                    m.roughness = 0.45f;
                    /* Stand it up so the label faces the viewer. */
                    const Mat4 cm = Mat4::translate({x, lift - 0.02f, zz}) *
                                    Mat4::rotate_y(rot) * Mat4::rotate_x(-1.30f) *
                                    Mat4::scale({s * 0.72f, s * 0.72f, s * 0.72f}) *
                                    Mat4::translate({0.0f, -0.0245f, -0.0277f});
                    gpu_->draw(cart_shell_, cm, m);
                    GpuMaterial l;
                    l.albedo = Color3{0.9f, 0.9f, 0.9f};
                    l.unlit = true;
                    l.texture = label_tex_;
                    gpu_->draw(cart_label_, cm, l);
                    triangles_ += (cart_shell_.vertex_count + cart_label_.vertex_count) / 3;
                }
                continue;
            }

            if (sel && !theme_.light_bg) {
                /* Coloured glow around the hero: two additive layers of the
                 * accent-tinted radial texture (the shader takes textured
                 * surfaces' colour from the image, so tinting happens here). */
                GpuMaterial halo;
                const bool light = theme_.light_bg;
                halo.unlit = true;
                halo.additive = !light;
                halo.texture = accent_glow_[picker_index_ % 4];
                halo.opacity = light ? 0.95f : 0.95f;
                gpu_->draw(particle_quad_,
                           Mat4::translate({x + settings_shift_ * -1.24f,
                                            lift + 0.02f, zz - 0.55f}) *
                               Mat4::rotate_x(1.5707964f) * Mat4::scale({2.8f, 2.0f, 1.0f}),
                           halo);
                halo.opacity = light ? 1.0f : 1.0f;
                gpu_->draw(particle_quad_,
                           Mat4::translate({x + settings_shift_ * -1.24f,
                                            lift + 0.02f, zz - 0.45f}) *
                               Mat4::rotate_x(1.5707964f) * Mat4::scale({1.8f, 1.3f, 1.0f}),
                           halo);
            }
            if (models_[i].loaded && i < 3) {
                /* Pages that own the right-hand column hide the side consoles
                 * so no machine ever sits on top of their text. */
                if (i > 0 && hide_sats_) continue;
                /* Real model from the app: one draw per material. The conversion
                 * bakes a Z-up rotation, so turn it to face the camera here. */
                const Mat4 facing = base;
                /* Draw order: detail/grey parts first, then the coloured CAD
                 * shell, so the shell wins where they coincide and the D-pad
                 * recess still shows the grey part behind it. */
                std::vector<size_t> order(models_[i].parts.size());
                for (size_t n = 0; n < order.size(); ++n) order[n] = n;
                std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                    return models_[i].role[a] > models_[i].role[b];
                });
                for (size_t oi = 0; oi < order.size(); ++oi) {
                    const size_t k = order[oi];
                    const GpuMesh& gm = models_[i].parts[k];
                    if (!gm.index_count) continue;
                    GpuMaterial mat;
                    /* glTF baseColorFactor is already linear, the engine's space:
                     * use it unchanged so the shell colours match the model. */
                    /* The scene path attenuates light heavily on these dense
                     * meshes, so scale the albedo uniformly (hue preserved) to
                     * land on the authored colour. */
                    /* These dense CAD meshes have no baked lighting: the lit path
                     * blows their dark albedo towards grey through the tone
                     * mapper, so the shells are drawn unlit and lit instead by
                     * the accent glow behind them (see the halo below). */
                    /* Draw the shells unlit at their authored material colour:
                     * measured against the GLB's baseColorFactor this is the only
                     * path that keeps the hue (the lit path drives the dark CAD
                     * albedo through the tone mapper and comes out grey). */
                    /* The opaque path attenuates these dense meshes to ~5% here,
                     * so the machines are drawn additively like holograms: the
                     * colour then lands as authored and the glow reads for free. */
                    /* Opaque unlit draw at the model's own material colour: the
                     * lit path pushes these dark CAD albedos through the tone
                     * mapper and they come out grey, while additive hides the
                     * screen. A uniform gain lifts them without shifting hue. */
                    mat.unlit = true;    /* unlit keeps the authored colours exact */
                    mat.additive = false;
                    static const float kGain[3] = {0.52f, 1.05f, 0.72f};
                    const float gain = kGain[i < 3 ? i : 0];
                    Color3 c = models_[i].base[k];
                    const int role = models_[i].role[k];
                    /* The model ships a neutral grey master shell next to the
                     * coloured CAD plates; wherever it peeks out (silhouette,
                     * D-pad recess) it must take the shell colour. */
                    const bool master_shell = (k == models_[i].largest);
                    if (master_shell) {
                        /* The model ships a neutral master shell that duplicates
                         * the whole front (buttons included). Draw it just inside
                         * the coloured CAD plates: it only shows through the
                         * button recesses, exactly where the white plastics are. */
                        c = Color3{0.58f, 0.57f, 0.55f};
                    } else if (role == 1) {
                        /* Neutral control plastics are drawn light grey (the real
                         * AGB-001 has white-ish buttons); tinted ones such as the
                         * DMG's wine-red A/B keep their own colour. */
                        const float spread = std::max({c.r, c.g, c.b}) -
                                             std::min({c.r, c.g, c.b});
                        if (spread < 0.10f) c = Color3{0.58f, 0.57f, 0.55f};
                    } else if (role == 4) {
                        c = Color3{0.015f, 0.016f, 0.018f};   /* cavity: near black */
                    } else if (role != 2) {
                        c.r = std::max(c.r, 0.10f);
                        c.g = std::max(c.g, 0.10f);
                        c.b = std::max(c.b, 0.10f);
                    }
                    mat.albedo = Color3{c.r * gain, c.g * gain, c.b * gain};
                    /* Depth resolution between the coincident shells: the master
                     * sits slightly inside, the screen/lens slightly outside, so
                     * neither z-fights with the CAD plates. */
                    Mat4 model_xf = facing;
                    if (master_shell) {
                        model_xf = facing * Mat4::scale({0.990f, 0.990f, 0.990f});
                    } else if (role == 2) {
                        model_xf = facing * Mat4::scale({1.006f, 1.006f, 1.006f});
                    }
                    gpu_->draw(gm, model_xf, mat);
                    /* Floor reflection under the selected machine. Culling is
                     * disabled in this backend, so the mirrored copy is solid. */
                    if (sel) {
                        GpuMaterial refl = mat;
                        refl.opacity = 0.09f;
                        /* Floor reflection: squashed in Y (foreshortening) and
                         * tilted back along Z, so it reads as lying on the
                         * ground behind the object rather than a plain flip. */
                        const Mat4 mirror = Mat4::translate({0.0f, -0.46f, 0.0f}) *
                                            Mat4::rotate_x(-0.55f) *
                                            Mat4::scale({0.90f, -0.40f, 1.0f});
                        gpu_->draw(gm, mirror * model_xf, refl);
                    }
                    triangles_ += gm.vertex_count / 3;
                }
            } else {
                GpuMaterial body;
                {
                    /* Brighter than the source swatch: the scene is exposed for
                     * the dark hall, so the picker lifts the shells to read. */
                    const Color3 base_col =
                        color_from_hex(i == 0 ? 0x9AA6E0 : (i == 1 ? 0xB98FD0 : 0xC6C6CE));
                    body.albedo = Color3{base_col.r * 2.6f, base_col.g * 2.6f, base_col.b * 2.6f};
                }
                body.roughness = 0.32f;
                gpu_->draw(picker_shell_[i], base, body);
                triangles_ += picker_shell_[i].vertex_count / 3;

                GpuMaterial scr;
                scr.albedo = color_from_hex(0x0E0F14);
                scr.roughness = 0.12f;
                gpu_->draw(picker_screen_[i], base, scr);
                triangles_ += picker_screen_[i].vertex_count / 3;

                GpuMaterial ctl;
                ctl.albedo = color_from_hex(0x3A3D4A);
                ctl.roughness = 0.30f;
                gpu_->draw(picker_ctrl_[i], base, ctl);
                triangles_ += picker_ctrl_[i].vertex_count / 3;

                if (false && decal_tex_[i].valid()) {
                    GpuMaterial d;
                    d.albedo = Color3{1.9f, 1.9f, 1.9f}; /* print reads at scene exposure */
                    d.unlit = true;
                    d.texture = decal_tex_[i];
                    gpu_->draw(picker_decal_[i],
                               base * Mat4::translate({0.0f, 0.0f, picker_dims_[i][2] * 0.5f + 0.004f}),
                               d);
                    triangles_ += picker_decal_[i].vertex_count / 3;
                }
            }
        }
        gpu_->end_frame();
        dirty_ = false;
        return;
    }

    if (!enabled_) {
        /* Data pages: clear to the hall's backdrop so the UI sits on a clean
         * gradient instead of a half-visible exhibit. */
        GpuCamera cam;
        cam.eye = {0.0f, 0.0f, 4.0f};
        cam.target = {0.0f, 0.0f, 0.0f};
        /* No 3D behind the UI means no bloom: end_frame() then skips the
         * bright-pass and both blur passes. */
        gpu_->set_flags(0.0f, 0.0f);
        gpu_->begin_frame(cam, color_from_hex(theme_.bg_top),
                          color_from_hex(theme_.bg_bottom));
        gpu_->end_frame();
        return;
    }

    if (label_dirty_ && gpu_) {
        if (label_tex_.valid()) gpu_->destroy_texture(label_tex_);
        label_tex_ = pending_label_.empty()
                         ? GpuTexture{}
                         : gpu_->upload_texture(pending_label_.data(), pending_label_w_,
                                                pending_label_h_);
        label_dirty_ = false;
    }

    if (!uploaded_) {
        shell_ = gpu_->upload(make_cartridge(0.62f, 0.9f, 0.11f, 0.06f, 4));
        plate_ = gpu_->upload(make_rounded_box(0.55f, 0.64f, 0.02f, 0.03f, 3));
        /* GBA sticker: 512x262 -> 1.95:1, sitting in the upper part of the shell. */
        label_quad_ = gpu_->upload(make_textured_quad(0.54f, 0.276f, 0.0f, 0.0f, 1.0f, 1.0f));
        shadow_quad_ = gpu_->upload(make_textured_quad(1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f));
        build_cart_meshes();
        {
            /* Soft radial blob: black, alpha falling to zero at the rim. The
             * fragment shader multiplies opacity by the texture alpha. */
            constexpr int kBlob = 64;
            std::vector<uint8_t> blob((size_t)kBlob * kBlob * 4, 0);
            for (int y = 0; y < kBlob; ++y) {
                for (int x = 0; x < kBlob; ++x) {
                    const float u = ((float)x + 0.5f) / kBlob * 2.0f - 1.0f;
                    const float v = ((float)y + 0.5f) / kBlob * 2.0f - 1.0f;
                    const float r = std::sqrt(u * u + v * v);
                    float a = std::max(0.0f, 1.0f - r);
                    a = a * a * (3.0f - 2.0f * a);
                    blob[((size_t)y * kBlob + x) * 4 + 3] = (uint8_t)(a * 255.0f);
                }
            }
            shadow_tex_ = gpu_->upload_texture(blob.data(), kBlob, kBlob);
            /* Additive light pools need white RGB: a textured fragment takes its
             * colour from the image, so a black blob adds nothing. */
            std::vector<uint8_t> glow = blob;
            for (size_t i = 0; i < glow.size(); i += 4) {
                glow[i] = glow[i + 1] = glow[i + 2] = 255;
            }
            glow_tex_ = gpu_->upload_texture(glow.data(), kBlob, kBlob);
        }
        {
            /* Light shaft: a cone-shaped alpha ramp, widest at the pedestal and
             * fading out at the top and along both edges. */
            constexpr int kW = 64, kH = 128;
            std::vector<uint8_t> beam((size_t)kW * kH * 4, 255);
            for (int y = 0; y < kH; ++y) {
                const float vt = (float)y / (float)(kH - 1); /* 0 top, 1 bottom */
                const float half = 0.15f + 0.40f * vt;
                const float fade = 1.05f - 0.55f * vt;
                for (int x = 0; x < kW; ++x) {
                    const float u = ((float)x + 0.5f) / kW;
                    const float d = std::fabs(u - 0.5f);
                    float a = 1.0f - std::min(1.0f, d / half);
                    a = a * a * (3.0f - 2.0f * a);
                    a *= fade;
                    beam[((size_t)y * kW + x) * 4 + 3] = (uint8_t)(a * 255.0f);
                }
            }
            beam_tex_ = gpu_->upload_texture(beam.data(), kW, kH);
            beam_quad_ = gpu_->upload(make_textured_quad(1.85f, 2.55f, 0.0f, 0.0f, 1.0f, 1.0f));
        }
        ring_l_ = gpu_->upload(make_torus(0.62f, 0.006f, 72, 8));
        ring_s_ = gpu_->upload(make_torus(0.62f, 0.006f, 72, 8));
        pedestal_ = gpu_->upload(make_pedestal(1.18f, 0.10f, 72));
        rim_ring_ = gpu_->upload(make_torus(1.172f, 0.009f, 128, 8));
        /* Empty 收藏 / 最近: the reference's floor ellipse is a hairline, not
         * a lit torus.  Same radius, less than half the tube. */
        empty_ring_ = gpu_->upload(make_torus(1.172f, 0.0035f, 128, 8));
        /* Procedural AGB-001: wide body, screen bezel, D-pad, A/B, start/select. */
        build_consoles();
        console_body_ = gpu_->upload(make_rounded_box(1.36f, 0.86f, 0.20f, 0.09f, 5));
        console_bezel_ = gpu_->upload(make_rounded_box(0.62f, 0.52f, 0.02f, 0.02f, 3));
        console_screen_ = gpu_->upload(make_textured_quad(0.54f, 0.44f, 0.0f, 0.0f, 1.0f, 1.0f));
        console_dpad_ = gpu_->upload(make_box(0.20f, 0.07f, 0.035f));
        console_btn_ = gpu_->upload(make_rounded_box(0.11f, 0.11f, 0.035f, 0.05f, 4));
        console_pill_ = gpu_->upload(make_rounded_box(0.12f, 0.035f, 0.02f, 0.016f, 3));
        {
            std::vector<uint8_t> marble = make_marble_texture(256);
            marble_tex_ = gpu_->upload_texture(marble.data(), 256, 256);
            /* Room surfaces: the same veins at ~1/6 brightness so the exhibit
             * stays the only bright thing in the hall. */
            std::vector<uint8_t> dark = marble;
            for (size_t i = 0; i < dark.size(); i += 4) {
                dark[i + 0] = (uint8_t)(dark[i + 0] / 4);
                dark[i + 1] = (uint8_t)(dark[i + 1] / 4);
                dark[i + 2] = (uint8_t)(dark[i + 2] / 4);
            }
            dark_tex_ = gpu_->upload_texture(dark.data(), 256, 256);
        }
        backplane_ = gpu_->upload(make_plane(14.0f, 14.0f, 1, 1));
        room_wall_ = gpu_->upload(make_plane(22.0f, 10.0f, 1, 1));
        room_floor_ = gpu_->upload(make_plane(26.0f, 26.0f, 1, 1));
        room_column_ = gpu_->upload(make_pedestal(0.24f, 3.6f, 28));
        room_niche_ = gpu_->upload(make_rounded_box(5.0f, 3.2f, 0.12f, 0.10f, 4));
        room_strip_ = gpu_->upload(make_box(4.6f, 0.05f, 0.05f));
        uploaded_ = true;
    }

    upload_box_textures();

    if (screen_dirty_ && gpu_) {
        if (screen_tex_.valid()) gpu_->destroy_texture(screen_tex_);
        screen_tex_ = pending_screen_.empty()
                          ? GpuTexture{}
                          : gpu_->upload_texture(pending_screen_.data(), pending_screen_w_,
                                                 pending_screen_h_);
        screen_dirty_ = false;
    }

    const Color3 top = color_from_hex(theme_.bg_top);
    const Color3 bottom = color_from_hex(theme_.bg_bottom);

    /* Camera: hall shows the exhibit above the plate; detail pulls it left and
     * lifts it slightly so the data column on the right stays clear. */
    const float open = open_amount;
    const float shift = 0.05f - open * 1.16f;
    const float lift = 0.06f + open * 0.10f;
    const float sway = focus * 0.10f;

    /* Boot: the camera settles in from slightly further out. */
    const float boot_p = boot_ ? (float)std::min(1.0, boot_t_ / 1.5) : 1.0f;
    const float ease = boot_p * boot_p * (3.0f - 2.0f * boot_p);

    GpuCamera cam;
    cam.eye = {shift + sway, 0.46f + lift, 3.85f + 0.45f * (1.0f - ease)};
    const float aspect = out_h_ > 0 ? (float)out_w_ / (float)out_h_ : 1.6f;
    cam.target = {shift * 0.1f + sway * 0.3f, 0.03f - lift * 0.35f, 0.0f};
    /* The 16:9 framing is the accepted reference.  The plain 全部 / 收藏 / 最近
     * shelf has no 2D text pinned to the 3D props, so it keeps the *horizontal*
     * field of view constant: on 3:2/4:3/5:4 the vertical FOV grows and the
     * whole diorama scales down uniformly, keeping the neighbour cases inside
     * the frame instead of cropping the first one at each edge.
     * The 系列/类型/厂商 halls keep the fixed 34 degree vertical FOV because
     * museum_series/genre/publisher_layout.h un-project their x fractions with
     * that exact value; changing it there would peel the plaques off the props. */
    if (shelf_ && !series_row_ && !genre_row_ && !publisher_row_) {
        const float h = std::tan(34.0f * 0.5f * 3.14159265f / 180.0f) * 1.7778f;
        float fov = 2.0f * std::atan(h / aspect) * 180.0f / 3.14159265f;
        cam.fov_deg = std::max(30.0f, std::min(62.0f, fov));
    } else {
        cam.fov_deg = 34.0f;
    }

    gpu_->begin_frame(cam, top, bottom);

    const Color3 accent = color_from_hex(theme_.accent);
    const Color3 accent2 = color_from_hex(theme_.accent2);

    /* Display floor: the top face of the pedestal. */
    const float floor_y = -0.30f;

    /* Detail view: the whole display glides left and shrinks a little, animated
     * from `open_amount` (0 hall .. 1 detail) with a smoothstep so the motion
     * eases in and out instead of snapping. Everything the stage draws *and*
     * the overhead beam ride this matrix, so the light never stays behind. */
    const float open_e = std::max(0.0f, std::min(1.0f, open_amount));
    const float slide = open_e * open_e * (3.0f - 2.0f * open_e);
    const float stage_scale = 1.0f - 0.38f * slide;
    const Mat4 stage_xf =
        Mat4::translate({-1.08f * slide, floor_y * (1.0f - stage_scale), 0.0f}) *
        Mat4::scale({stage_scale, stage_scale, stage_scale});

    /* Overhead museum beam: the exhibit is lit from straight above, with the
     * key/fill lights dialled back so the pool of light reads. */
    {
        const Vec4 lamp = stage_xf * Vec4{0.0f, 1.95f, 0.38f, 1.0f};
        const Vec4 aim = stage_xf * Vec4{0.0f, 0.0f, 0.05f, 1.0f};
        GpuSpot spot;
        spot.position = {lamp.x, lamp.y, lamp.z};
        spot.direction = normalize(Vec3{aim.x - lamp.x, aim.y - lamp.y, aim.z - lamp.z});
        spot.color = color_from_hex(0xFFF4DE);
        spot.inner_cos = 0.955f; /* ~17 deg inner cone */
        spot.outer_cos = 0.78f;  /* ~39 deg outer cone */
        spot.intensity = 1.45f;  /* gamma curve brightens; keep the hall moody */
        spot.range = 6.0f;
        gpu_->set_spot_light(spot);
    }
    gpu_->set_key_light(make_light({0.35f, 0.75f, 0.55f}, color_from_hex(0xA9B2CC)));
    gpu_->set_fill_light(make_light({-0.55f, 0.25f, 0.35f}, accent2));
    gpu_->set_rim_light(make_light({0.1f, -0.2f, -0.9f}, accent));
    gpu_->set_flags(shelf_ ? 0.30f : 0.65f, 0.6f);
    gpu_->set_exposure(1.0f);
    gpu_->set_fade(ease); /* boot fade-in covers the UI too */

    float yaw =
        0.30f + (float)(t_ * 0.22) + focus_smooth_ * 0.35f + yaw_offset_ + 0.22f * slide;
    /* The shelf page keeps the selected case facing the viewer instead of
     * letting it drift round to the back cover. */
    if (shelf_) yaw = 0.12f + focus_smooth_ * 0.05f;
    const float bob = std::sin((float)t_ * 0.9) * 0.006f;

    /* Two exhibit layouts share this scene:
     *   hall   -- the cartridge on its own, as in the original app
     *   detail -- the printed case, left of the data column
     * `open_amount` is 0 in the hall and 1 on the detail page. */
    const bool detail = open_amount > 0.5f;

    float box_scale = 1.0f; /* the detail view scales the whole display */
    float box_x = 0.0f;
    /* Shelf framing from the reference. The hero sits on the near edge of
     * the display shelf; each neighbour sits a little lower in world space as
     * it recedes, which projects to one gently rising screen line. */
    const float kShelfHeroBottom = -0.155f;
    if (shelf_) { box_scale = 0.80f; box_x = -0.22f; }
    /* Without the pedestal the exhibit sits on the open floor. */
    const float box_y = (shelf_ ? kShelfHeroBottom + box_h_ * 0.5f * box_scale
                                : floor_y + box_h_ * 0.5f * box_scale) + bob;
    const Mat4 box_model = Mat4::translate({box_x, box_y, 0.0f}) * Mat4::rotate_y(yaw) *
                           Mat4::scale({box_scale, box_scale, box_scale});

    /* Hall hero: the cartridge itself, standing on the pedestal.
     * The baked model lies on its side (long axis X, 1.539 m long) and is not
     * centred, so it is recentred, spun upright and scaled to fit. */
    /* The APK model is authored lying down: long axis X, label facing +Z. The
     * pack's sticker art is stored in that same framing, so nothing is spun. */
    auto cart_matrix = [&](const Vec3& pos, float scale, float yaw_angle, float tilt) {
        return Mat4::translate(pos) * Mat4::rotate_y(yaw_angle) * Mat4::rotate_x(tilt) *
               Mat4::scale({scale, scale, scale}) *
               Mat4::translate({0.0f, -0.0245f, -0.0277f});
    };
    const bool want_box = (shelf_ && !shelf_empty_) || (!shelf_ && exhibit_mode_ != 0);
    const bool want_cart = (shelf_ && !shelf_empty_) || (!shelf_ && exhibit_mode_ != 2);
    const bool both = (shelf_ && !shelf_empty_) ||
                      (!shelf_ && exhibit_mode_ == 1); /* case + cartridge leaning together */
    const float cart_scale = shelf_ ? 0.49f : (both ? 0.62f : 0.90f);
    Mat4 cart_model;
    if (both) {
        /* The cartridge leans on the case, so it rides the case's transform and
         * turns with it instead of pivoting on its own. */
        /* Tilt and depth are chosen so the cartridge's top-back corner clears
         * the case face (front at +kBoxD/2) instead of poking through it. */
        const float cart_x = shelf_ ? 1.175f : 0.66f;
        const float cart_y = shelf_ ? -box_h_ * 0.5f - 0.065f + bob
                                    : -box_h_ * 0.5f + 0.22f + bob;
        const Mat4 cart_local = Mat4::translate({cart_x, cart_y, 0.36f}) *
                                Mat4::rotate_x(-0.12f) *
                                Mat4::scale({cart_scale, cart_scale * 1.18f, cart_scale}) *
                                Mat4::translate({0.0f, -0.0245f, -0.0277f});
        cart_model = box_model * cart_local;
    } else {
        const Vec3 cart_pos{0.26f, floor_y + 0.897f * cart_scale * 0.5f + bob, 0.10f};
        cart_model = cart_matrix(cart_pos, cart_scale, yaw * 1.15f, -0.06f);
    }

    /* Shelf page transitions ride the world matrix, exactly like the
     * showcase's stage.position.x tween: the whole hall slides one travel
     * towards the pressed side (out) and the next one arrives from the
     * opposite edge, starting `kSwapInLift` units towards its side (in).
     * Forward (+1) leaves to the left, so the incoming hall starts to the
     * right of its slot and travels left. */
    const float swap_d = swap_amount();
    const float swap_travel = shelf_ ? kSwapTravelHall : kSwapTravelRoom;
    const Mat4 swap_xf =
        swap_d != 0.0f
            ? Mat4::translate({(trans_phase_ == kPhaseIn ? -kSwapInLift : -swap_travel) *
                                   swap_d,
                               0.0f, 0.0f})
            : Mat4::identity();

    auto W = [&](const Mat4& m) { return swap_xf * stage_xf * m; };

    /* List move: one case slot (~1.6 units at the camera plane) towards the
     * pressed side over 0.42 s; the cartridge and the 全部 neighbour row ride
     * the same offset, and the cases fade while they travel. */
    const float shelf_move_slide =
        (shelf_ && move_slide_ > 0.0f) ? (move_slide_ * (float)swap_dir_ * 1.6f) : 0.0f;

    /* --- pass 1: opaque geometry ------------------------------------- */
    {
        GpuMaterial m;
        m.albedo = color_from_hex(0x14122A);
        m.roughness = 1.0f;
        gpu_->draw(backplane_,
                   Mat4::translate({0.0f, 1.2f, -6.0f}) * Mat4::rotate_x(-1.5707964f), m);
        triangles_ += backplane_.vertex_count / 3;
    }

    /* Shelf backdrop: a soft accent bloom behind the row, the way the
     * reference lights its shelf room. Additive and far enough back to sit
     * behind every case. */
    if (shelf_ && accent_glow_[0].valid() && shadow_quad_.index_count > 0) {
        GpuMaterial halo;
        halo.unlit = true;
        halo.additive = true;
        halo.texture = accent_glow_[0];
        if (shelf_empty_) {
            /* Empty 收藏 / 最近: the reference room is dark everywhere except
             * a purple haze behind the watermark at the top.  Keeping the big
             * mid-screen bloom here made the dashed frame sit on a bright
             * purple wash, so use two dim, high halos instead. */
            halo.opacity = 0.12f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({0.05f, 1.75f, -2.80f}) *
                         Mat4::scale({6.2f, 3.2f, 1.0f})),
                       halo);
            halo.opacity = 0.05f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({-0.85f, 1.20f, -2.20f}) *
                         Mat4::scale({4.2f, 2.2f, 1.0f})),
                       halo);
        } else {
            halo.opacity = 0.28f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({0.15f, 0.70f, -2.60f}) *
                         Mat4::scale({7.0f, 4.2f, 1.0f})),
                       halo);
            halo.opacity = 0.18f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({-0.90f, 0.45f, -1.80f}) *
                         Mat4::scale({4.5f, 2.8f, 1.0f})),
                       halo);
        }
        triangles_ += shadow_quad_.vertex_count / 3 * 2;
    }

    /* Shelf floor ring: drawn before the cases so the opaque cartridges
     * overwrite it wherever it would cross them. The hero and its cart then
     * read as sitting above the ring, exactly like the reference. */
    if (shelf_ && !genre_row_ && !publisher_row_ && rim_ring_.index_count > 0) {
        GpuMaterial ring;
        ring.albedo = accent;
        ring.emissive = accent;
        ring.unlit = true;
        ring.opacity = 0.28f;
        /* The empty 收藏 / 最近 hall must read as an unlit room: the
         * reference ring is a hairline barely above the floor, so swap in a
         * thinner torus and drop it to a whisper. */
        const GpuMesh &ring_mesh =
            (shelf_empty_ && empty_ring_.index_count > 0) ? empty_ring_ : rim_ring_;
        if (shelf_empty_) ring.opacity = 0.035f;
        /* The series row needs a flatter, slightly higher ring so it clears
         * the bottom caption on 4:3 instead of cutting through it. */
        const float ring_y = series_row_ ? -0.44f : -0.48f;
        const float ring_z = series_row_ ? 0.28f : 0.44f;
        const float ring_x = series_row_ ? 1.15f : 1.05f;
        gpu_->draw(ring_mesh, W(Mat4::translate({-0.03f, ring_y, 0.0f}) *
                                      Mat4::scale({ring_x, 1.0f, ring_z})),
                   ring);
        triangles_ += ring_mesh.vertex_count / 3;
    }

    /* ── genre hall ─────────────────────────────────────────────────────
     * A voxel emblem spins above a two-tier elliptical dais; the genre's
     * cases stand on low plinths either side.  Everything is positioned from
     * the shared constants in museum_genre_layout.h so the LVGL plaques and
     * title strips land on the props at every aspect ratio. */
    if (genre_row_ && genre_count_ > 0) {
        if (!genre_built_ && gpu_) {
            genre_pedestal_ = gpu_->upload(make_pedestal(1.0f, 1.0f, 96));
            genre_ring_ = gpu_->upload(make_torus(1.0f, 0.0075f, 128, 6));
            genre_stand_ = gpu_->upload(make_rounded_box(1.0f, 1.0f, 1.0f, 0.10f, 3));
            genre_built_ = true;
        }
        const float aspect = out_h_ > 0 ? (float)out_w_ / (float)out_h_ : 1.6f;
        const float floor = MUSEUM_GENRE_FLOOR_Y;
        const Color3 gold = color_from_hex(0xD8B36A);
        const Color3 lacquer = color_from_hex(0x252F45);
        const Color3 lacquer2 = color_from_hex(0x323D5A);
        const Color3 top_skin = color_from_hex(0x51665C);
        const Color3 top_skin2 = color_from_hex(0x667C70);

        auto tier = [&](float top, float height, float rx, float rz) {
            Mat4 m = W(Mat4::translate({0.0f, top - height * 0.5f, 0.0f}) *
                       Mat4::scale({rx, height, rz}));
            return m;
        };
        auto trim = [&](float y, float rx, float rz, float opacity) {
            GpuMaterial m;
            m.albedo = gold;
            m.emissive = color_from_hex(0x4A340F);
            m.roughness = 0.28f;
            m.metallic = 0.65f;
            m.opacity = opacity;
            gpu_->draw(genre_ring_,
                       W(Mat4::translate({0.0f, y, 0.0f}) * Mat4::scale({rx, 1.0f, rz})),
                       m);
            triangles_ += genre_ring_.vertex_count / 3;
        };
        /* A bright, self-lit ring just inside a tier's top rim: the reference
         * lights the dais edge and the specular alone is too soft. */
        auto lit_rim = [&](float y, float rx, float rz, float opacity) {
            GpuMaterial m;
            m.albedo = accent;
            m.emissive = accent;
            m.unlit = true;
            m.opacity = opacity;
            gpu_->draw(genre_ring_,
                       W(Mat4::translate({0.0f, y, 0.0f}) * Mat4::scale({rx, 1.0f, rz})),
                       m);
            triangles_ += genre_ring_.vertex_count / 3;
        };
        auto top_disc = [&](float top, float rx, float rz, const Color3& col) {
            GpuMaterial m;
            m.albedo = col;
            m.roughness = 0.22f;
            gpu_->draw(genre_pedestal_,
                       W(Mat4::translate({0.0f, top - 0.002f, 0.0f}) *
                         Mat4::scale({rx * 0.995f, 0.004f, rz * 0.995f})),
                       m);
            triangles_ += genre_pedestal_.vertex_count / 3;
        };

        /* Floor ring + accent pool under the dais. */
        if (genre_ring_.index_count) {
            GpuMaterial halo;
            halo.albedo = accent;
            halo.emissive = accent;
            halo.unlit = true;
            halo.opacity = 0.42f;
            gpu_->draw(genre_ring_,
                       W(Mat4::translate({0.0f, floor + 0.004f, 0.0f}) *
                         Mat4::scale({1.34f, 1.0f, 0.70f})),
                       halo);
            halo.opacity = 0.16f;
            gpu_->draw(genre_ring_,
                       W(Mat4::translate({0.0f, floor + 0.002f, 0.0f}) *
                         Mat4::scale({1.70f, 1.0f, 0.92f})),
                       halo);
            triangles_ += genre_ring_.vertex_count / 3 * 2;
        }
        if (shadow_tex_.valid()) {
            GpuMaterial pool;
            pool.albedo = Color3{accent.r * 0.75f, accent.g * 0.75f, accent.b * 0.75f};
            pool.unlit = true;
            pool.additive = true;
            pool.texture = accent_glow_[0];
            pool.opacity = 0.20f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({0.0f, floor + 0.006f, 0.1f}) *
                         Mat4::rotate_x(-1.5707964f) *
                         Mat4::scale({3.2f, 1.5f, 1.0f})),
                       pool);
            triangles_ += shadow_quad_.vertex_count / 3;
        }

        /* Two dais tiers + the little plinth puck under the emblem.  Each
         * tier gets a lighter top skin and a lit rim so the silhouette reads
         * as stacked discs rather than one tall black drum. */
        {
            GpuMaterial m;
            m.albedo = lacquer;
            m.roughness = 0.30f;
            gpu_->draw(genre_pedestal_,
                       tier(MUSEUM_GENRE_BASE_TOP, MUSEUM_GENRE_BASE_H,
                            MUSEUM_GENRE_BASE_RX, MUSEUM_GENRE_BASE_RZ),
                       m);
            triangles_ += genre_pedestal_.vertex_count / 3;
            top_disc(MUSEUM_GENRE_BASE_TOP, MUSEUM_GENRE_BASE_RX,
                     MUSEUM_GENRE_BASE_RZ, top_skin);
            trim(MUSEUM_GENRE_BASE_TOP + 0.002f, MUSEUM_GENRE_BASE_RX,
                 MUSEUM_GENRE_BASE_RZ, 1.0f);
            lit_rim(MUSEUM_GENRE_BASE_TOP + 0.004f, MUSEUM_GENRE_BASE_RX * 0.965f,
                    MUSEUM_GENRE_BASE_RZ * 0.965f, 0.55f);
            trim(floor + 0.003f, MUSEUM_GENRE_BASE_RX,
                 MUSEUM_GENRE_BASE_RZ, 0.85f);

            m.albedo = lacquer2;
            m.roughness = 0.28f;
            gpu_->draw(genre_pedestal_,
                       tier(MUSEUM_GENRE_UPPER_TOP, MUSEUM_GENRE_UPPER_H,
                            MUSEUM_GENRE_UPPER_RX, MUSEUM_GENRE_UPPER_RZ),
                       m);
            triangles_ += genre_pedestal_.vertex_count / 3;
            top_disc(MUSEUM_GENRE_UPPER_TOP, MUSEUM_GENRE_UPPER_RX,
                     MUSEUM_GENRE_UPPER_RZ, top_skin2);
            trim(MUSEUM_GENRE_UPPER_TOP + 0.002f, MUSEUM_GENRE_UPPER_RX,
                 MUSEUM_GENRE_UPPER_RZ, 1.0f);
            lit_rim(MUSEUM_GENRE_UPPER_TOP + 0.004f, MUSEUM_GENRE_UPPER_RX * 0.94f,
                    MUSEUM_GENRE_UPPER_RZ * 0.94f, 0.45f);

            GpuMaterial puck;
            puck.albedo = color_from_hex(0x384A40);
            puck.roughness = 0.26f;
            gpu_->draw(genre_pedestal_,
                       tier(MUSEUM_GENRE_SAUCER_TOP, MUSEUM_GENRE_SAUCER_H,
                            MUSEUM_GENRE_SAUCER_RX, MUSEUM_GENRE_SAUCER_RZ),
                       puck);
            triangles_ += genre_pedestal_.vertex_count / 3;
            top_disc(MUSEUM_GENRE_SAUCER_TOP, MUSEUM_GENRE_SAUCER_RX,
                     MUSEUM_GENRE_SAUCER_RZ, top_skin2);
            /* Accent rail on the puck rim, like the reference's glowing
             * turntable edge. */
            GpuMaterial rail;
            rail.albedo = accent;
            rail.emissive = accent;
            rail.unlit = true;
            rail.opacity = 0.75f;
            gpu_->draw(genre_ring_,
                       W(Mat4::translate({0.0f, MUSEUM_GENRE_SAUCER_TOP + 0.002f, 0.0f}) *
                         Mat4::scale({MUSEUM_GENRE_SAUCER_RX, 1.0f,
                                      MUSEUM_GENRE_SAUCER_RZ})),
                       rail);
            triangles_ += genre_ring_.vertex_count / 3;
        }

        /* Gold nameplate blank on the drum front; the LVGL pill and text sit
         * on top of it at MUSEUM_GENRE_PLAQUE_CY_FRAC.  Its width follows the
         * surface aspect so the 3D frame and the overlay pill agree on 16:9
         * and 4:3 alike. */
        {
            const float plate_w = 0.406f * aspect;
            const float plate_h = 0.114f;
            GpuMaterial m;
            m.albedo = color_from_hex(0xB29A72);
            m.emissive = color_from_hex(0x0E0A05);
            m.roughness = 0.44f;
            m.metallic = 0.18f;
            gpu_->draw(genre_stand_,
                       W(Mat4::translate({0.0f, -0.116f, 0.612f}) *
                         Mat4::scale({plate_w, plate_h, 0.018f})),
                       m);
            triangles_ += genre_stand_.vertex_count / 3;
        }

        /* Flanking cases: outer pair first, then the inner pair.  A list
         * move takes them one stand along in the pressed direction. */
        const float genre_slide = move_slide_ * (float)swap_dir_ * 0.9f;
        static const int kCaseOrder[MUSEUM_GENRE_CASE_SLOTS] = {1, 3, 0, 2};
        for (int oi = 0; oi < MUSEUM_GENRE_CASE_SLOTS; ++oi) {
            const int slot = kCaseOrder[oi];
            if (!museum_genre_case_used(slot, genre_count_)) continue;
            const Stage::ShelfSlot& s = genre_slots_[slot];
            if (!s.ready() || !s.face.index_count) continue;
            const bool outer = slot == 1 || slot == 3;
            const float h = museum_genre_case_h(slot);
            const float w = h * MUSEUM_GENRE_CASE_ASPECT;
            const float z = museum_genre_case_z(slot);
            /* List move: the cases chase the pressed side by one stand and
             * ease back while the new genre's covers arrive. */
            const float x = (slot >= 2 ? 1.0f : -1.0f) *
                                (outer ? MUSEUM_GENRE_CASE_OUTER_X
                                       : MUSEUM_GENRE_CASE_INNER_X) +
                            genre_slide;
            const float yaw = (slot >= 2 ? -1.0f : 1.0f) * (outer ? 0.34f : 0.24f);
            const float bottom = floor + MUSEUM_GENRE_CASE_STAND_H;
            const Mat4 model = Mat4::translate({x, bottom + h * 0.5f, z}) *
                               Mat4::rotate_y(yaw) * Mat4::scale({w, h, h});
            const Mat4 face_off =
                Mat4::translate({0.0f, 0.0f, kBoxD * 0.5f + kFaceLift});

            /* Low plinth. */
            GpuMaterial stand;
            stand.albedo = color_from_hex(0x14131A);
            stand.roughness = 0.78f;
            gpu_->draw(genre_stand_,
                       W(Mat4::translate({x, floor + MUSEUM_GENRE_CASE_STAND_H * 0.5f, z}) *
                         Mat4::rotate_y(yaw) *
                         Mat4::scale({w * 1.16f, MUSEUM_GENRE_CASE_STAND_H, 0.30f})),
                       stand);
            triangles_ += genre_stand_.vertex_count / 3;
            {
                GpuMaterial edge;
                edge.albedo = accent;
                edge.emissive = accent;
                edge.unlit = true;
                edge.opacity = 0.30f;
                gpu_->draw(genre_stand_,
                           W(Mat4::translate({x, floor + MUSEUM_GENRE_CASE_STAND_H - 0.004f, z}) *
                             Mat4::rotate_y(yaw) *
                             Mat4::scale({w * 1.10f, 0.008f, 0.29f})),
                           edge);
                triangles_ += genre_stand_.vertex_count / 3;
            }

            GpuMaterial body;
            body.albedo = color_from_hex(0x23212C);
            body.roughness = 0.70f;
            body.opacity = pose_fade_;
            gpu_->draw(s.body, W(model), body);

            const Mat4 fill_off =
                Mat4::translate({0.0f, 0.0f, kBoxD * 0.5f + kFaceLift * 0.4f});
            if (s.fill.index_count) {
                GpuMaterial fill;
                fill.albedo = Color3{1.0f, 1.0f, 1.0f};
                fill.unlit = true;
                fill.texture = s.tex;
                /* Dimmed cover crop behind the full art: the case reads as a
                 * printed box even when the source front is landscape. */
                fill.opacity = 0.50f * pose_fade_;
                gpu_->draw(s.fill, W(model * fill_off), fill);
            }

            GpuMaterial face;
            face.albedo = Color3{1.0f, 1.0f, 1.0f};
            face.unlit = true;
            face.texture = s.tex;
            gpu_->draw(s.face, W(model * face_off), face);
            triangles_ += (s.body.vertex_count + s.face.vertex_count +
                           s.fill.vertex_count) / 3;

            if (shadow_tex_.valid()) {
                GpuMaterial sh;
                sh.albedo = Color3{0.0f, 0.0f, 0.0f};
                sh.unlit = true;
                sh.texture = shadow_tex_;
                sh.opacity = 0.32f;
                gpu_->draw(shadow_quad_,
                           W(Mat4::translate({x, bottom + 0.003f, z}) *
                             Mat4::rotate_x(-1.5707964f) *
                             Mat4::scale({w * 1.05f, 0.30f, 1.0f})),
                           sh);
                triangles_ += shadow_quad_.vertex_count / 3;
            }

            /* Faint mirror image on the polished floor. */
            const Mat4 mirror = Mat4::translate({0.0f, floor, 0.0f}) *
                                Mat4::scale({1.0f, -0.18f, 1.0f}) *
                                Mat4::translate({0.0f, -floor, 0.0f});
            GpuMaterial rb = body;
            rb.opacity = 0.05f;
            gpu_->draw(s.body, W(mirror * model), rb);
            if (s.fill.index_count) {
                GpuMaterial rfill;
                rfill.albedo = Color3{1.0f, 1.0f, 1.0f};
                rfill.unlit = true;
                rfill.texture = s.tex;
                rfill.opacity = 0.03f;
                gpu_->draw(s.fill, W(mirror * model * fill_off), rfill);
            }
            GpuMaterial rf = face;
            rf.opacity = 0.06f;
            gpu_->draw(s.face, W(mirror * model * face_off), rf);
        }

        /* Emblem: voxel mesh from the asset pack, or a voxel initial. */
        const Stage::Emblem* em = genre_emblem_ptr();
        if (!em && !genre_initial_.empty() && gpu_) {
            char ch = genre_initial_[0];
            if ((unsigned char)ch >= 0x80) ch = '?';
            if (fallback_key_.size() != 1 || fallback_key_[0] != ch) {
                if (fallback_emblem_.index_count) gpu_->destroy(fallback_emblem_);
                fallback_emblem_ = gpu_->upload(make_voxel_glyph(ch));
                fallback_key_.assign(1, ch);
            }
        }
        const float bob = std::sin((float)t_ * 1.15f) * 0.012f;
        /* The reference emblem is not a turntable: it keeps its front pose
         * and only sways a few degrees, so the lightning / steps never
         * collapse to an edge-on sliver. */
        const float spin = std::sin((float)t_ * 0.60f) * 0.12f;
        const Mat4 emblem_xf = Mat4::translate({0.0f, MUSEUM_GENRE_EMBLEM_Y + bob,
                                               MUSEUM_GENRE_EMBLEM_Z}) *
                               Mat4::rotate_y(spin);

        /* Soft halo behind the emblem, then the voxel cubes themselves. */
        if (shadow_quad_.index_count) {
            GpuMaterial halo;
            halo.albedo = Color3{accent.r * 1.15f, accent.g * 1.15f, accent.b * 1.15f};
            halo.unlit = true;
            halo.additive = true;
            halo.texture = accent_glow_[0];
            halo.opacity = 0.30f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({0.0f, MUSEUM_GENRE_EMBLEM_Y, -0.55f}) *
                         Mat4::scale({1.55f, 1.70f, 1.0f})),
                       halo);
            triangles_ += shadow_quad_.vertex_count / 3;
        }
        GpuMaterial cube;
        cube.roughness = 0.48f;
        cube.metallic = 0.10f;
        if (em) {
            const float k = MUSEUM_GENRE_EMBLEM_SIZE * em->fit;
            const Mat4 m = emblem_xf * Mat4::scale({k, k, k});
            for (const Stage::EmblemPart& part : em->parts) {
                cube.albedo = part.color;
                gpu_->draw(part.mesh, W(m), cube);
                triangles_ += part.mesh.vertex_count / 3;
            }
        } else if (fallback_emblem_.index_count) {
            cube.albedo = Color3{accent.r * 1.25f, accent.g * 1.25f, accent.b * 1.25f};
            const float k = MUSEUM_GENRE_EMBLEM_SIZE * 0.82f;
            gpu_->draw(fallback_emblem_, W(emblem_xf * Mat4::scale({k, k, k})), cube);
            triangles_ += fallback_emblem_.vertex_count / 3;
        }
        /* Glow landing on the plinth top: the emblem's reflection reads as
         * light rather than a mirrored solid inside the opaque dais. */
        if (shadow_quad_.index_count && shadow_tex_.valid()) {
            GpuMaterial glow;
            glow.albedo = accent;
            glow.unlit = true;
            glow.additive = true;
            glow.texture = accent_glow_[0];
            glow.opacity = 0.30f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({0.0f, MUSEUM_GENRE_SAUCER_TOP + 0.004f, 0.0f}) *
                         Mat4::rotate_x(-1.5707964f) *
                         Mat4::scale({0.62f, 0.36f, 1.0f})),
                       glow);
            triangles_ += shadow_quad_.vertex_count / 3;
        }

        gpu_->end_frame();
        return;
    }

    /* ── publisher hall ─────────────────────────────────────────────────
     * One publisher as a slanted cartridge display rack: a gold-framed board
     * carrying a 5x5 atlas of 2:1 label cells, standing on a wooden plinth.
     * The previous/next publishers peek in from the frame edges. Every prop
     * is placed from museum_publisher_layout.h, the same fractions the LVGL
     * nameplate and caption use. */
    if (publisher_row_ && publisher_count_ > 0) {
        if (!pub_built_ && gpu_) {
            Mesh frame, gold;
            const float fx = MUSEUM_PUBLISHER_FRAME_X;
            const float fy = MUSEUM_PUBLISHER_FRAME_Y;
            const float iw = MUSEUM_PUBLISHER_INNER_W;
            const float ih = MUSEUM_PUBLISHER_INNER_H;
            const float ow = MUSEUM_PUBLISHER_OUTER_W;
            const float oh = MUSEUM_PUBLISHER_OUTER_H;
            /* Near-black lacquer frame: thick side posts, thinner top and
             * bottom bars, exactly the silhouette of the reference board. */
            append_box(frame, fx, oh, 0.115f, -(iw + fx) * 0.5f, 0.0f, 0.045f);
            append_box(frame, fx, oh, 0.115f, (iw + fx) * 0.5f, 0.0f, 0.045f);
            append_box(frame, ow, fy, 0.115f, 0.0f, (ih + fy) * 0.5f, 0.045f);
            append_box(frame, ow, fy, 0.115f, 0.0f, -(ih + fy) * 0.5f, 0.045f);

            /* Thin gold edges on the outside and inside of the frame. */
            const float t = MUSEUM_PUBLISHER_TRIM;
            const float tz = 0.104f;
            append_box(gold, t, oh, 0.012f, -(ow * 0.5f - 0.004f), 0.0f, tz);
            append_box(gold, t, oh, 0.012f, (ow * 0.5f - 0.004f), 0.0f, tz);
            append_box(gold, ow, t, 0.012f, 0.0f, (oh * 0.5f - 0.004f), tz);
            append_box(gold, ow, t, 0.012f, 0.0f, -(oh * 0.5f - 0.004f), tz);
            append_box(gold, t, ih, 0.012f, -(iw * 0.5f + 0.004f), 0.0f, tz);
            append_box(gold, t, ih, 0.012f, (iw * 0.5f + 0.004f), 0.0f, tz);
            append_box(gold, iw, t, 0.012f, 0.0f, (ih * 0.5f + 0.004f), tz);
            append_box(gold, iw, t, 0.012f, 0.0f, -(ih * 0.5f + 0.004f), tz);

            /* Thin brass rails between the five rows. */
            for (int r = 1; r < MUSEUM_PUBLISHER_ROWS; ++r) {
                const float y = -ih * 0.5f + (float)r * MUSEUM_PUBLISHER_CELL_H;
                append_box(gold, iw - 0.02f, MUSEUM_PUBLISHER_RAIL, 0.020f,
                           0.0f, y, 0.043f);
            }
            pub_frame_ = gpu_->upload(frame);
            pub_gold_ = gpu_->upload(gold);
            pub_back_ = gpu_->upload(make_box(ow + 0.02f, oh + 0.02f, 0.07f));
            pub_quad_ = gpu_->upload(make_textured_quad(iw, ih, 0.0f, 0.0f, 1.0f, 1.0f));
            pub_plinth_ = gpu_->upload(make_rounded_box(1.0f, 1.0f, 1.0f, 0.03f, 3));
            pub_ring_ = gpu_->upload(make_torus(1.0f, 0.0075f, 128, 6));
            pub_built_ = true;
        }

        const float aspect = out_h_ > 0 ? (float)out_w_ / (float)out_h_ : 1.6f;
        const float floor = MUSEUM_PUBLISHER_FLOOR_Y;
        const float side_x = museum_publisher_side_x(aspect);
        /* Thin brass edges and rails; the frame body is near-black lacquer
         * so the board never reads as a solid gold slab. */
        const Color3 gold = color_from_hex(0xB08A45);
        const Color3 gold_dark = color_from_hex(0x4A3512);
        const Color3 wood = color_from_hex(0x060509);
        const Color3 lacquer = color_from_hex(0x08080D);

        /* Floor ring + accent pool under the plinth, drawn first so the
         * opaque rack overwrites it where they overlap. */
        if (pub_ring_.index_count) {
            GpuMaterial halo;
            halo.albedo = accent;
            halo.emissive = accent;
            halo.unlit = true;
            halo.opacity = 0.34f;
            gpu_->draw(pub_ring_,
                       W(Mat4::translate({0.0f, floor + 0.004f, 0.12f}) *
                         Mat4::scale({1.02f, 1.0f, 0.38f})),
                       halo);
            halo.opacity = 0.14f;
            gpu_->draw(pub_ring_,
                       W(Mat4::translate({0.0f, floor + 0.002f, 0.12f}) *
                         Mat4::scale({1.50f, 1.0f, 0.62f})),
                       halo);
            triangles_ += pub_ring_.vertex_count / 3 * 2;
        }
        if (shadow_quad_.index_count && accent_glow_[0].valid()) {
            GpuMaterial pool;
            pool.albedo = Color3{accent.r * 0.75f, accent.g * 0.75f, accent.b * 0.75f};
            pool.unlit = true;
            pool.additive = true;
            pool.texture = accent_glow_[0];
            pool.opacity = 0.18f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({0.0f, floor + 0.006f, 0.20f}) *
                         Mat4::rotate_x(-1.5707964f) *
                         Mat4::scale({2.9f, 1.35f, 1.0f})),
                       pool);
            triangles_ += shadow_quad_.vertex_count / 3;
        }

        /* One rack: board back, label atlas, gold frame+rails, then the
         * flattened floor reflection. */
        auto draw_rack = [&](int slot, float x, float bottom_y, float z, float yaw,
                             float s, float lum) {
            if (!publisher_racks_[slot].tex.valid()) return;
            const Mat4 model = W(Mat4::translate({x, bottom_y, z}) *
                                 Mat4::rotate_y(yaw) *
                                 Mat4::rotate_x(-MUSEUM_PUBLISHER_TILT) *
                                 Mat4::scale({s, s, s}) *
                                 Mat4::translate({0.0f,
                                                  MUSEUM_PUBLISHER_OUTER_H * 0.5f,
                                                  0.0f}));
            /* List move: the selected rack dims while its label atlas is
             * swapped (the new publisher's labels dissolve in); the side
             * racks carry that dim too. */
            const float fade = slot == 0 ? pose_fade_ : (0.60f + 0.40f * pose_fade_);
            GpuMaterial back;
            back.albedo = Color3{lacquer.r * lum, lacquer.g * lum, lacquer.b * lum};
            back.roughness = 0.34f;
            back.unlit = true;
            back.opacity = fade;
            gpu_->draw(pub_back_, model, back);

            GpuMaterial face;
            face.albedo = Color3{1.0f, 1.0f, 1.0f};
            face.unlit = true;
            face.texture = publisher_racks_[slot].tex;
            face.opacity = fade;
            gpu_->draw(pub_quad_,
                       model * Mat4::translate({0.0f, 0.0f, 0.0365f}), face);

            GpuMaterial frame;
            frame.albedo = Color3{lacquer.r * lum, lacquer.g * lum, lacquer.b * lum};
            frame.roughness = 0.55f;
            frame.unlit = true;
            frame.opacity = fade;
            gpu_->draw(pub_frame_, model, frame);

            GpuMaterial g;
            g.albedo = Color3{gold.r * lum, gold.g * lum, gold.b * lum};
            g.emissive = color_from_hex(0x140D03);
            g.roughness = 0.58f;
            g.metallic = 0.25f;
            g.opacity = fade;
            gpu_->draw(pub_gold_, model, g);
            triangles_ += (pub_back_.vertex_count + pub_quad_.vertex_count +
                           pub_frame_.vertex_count + pub_gold_.vertex_count) / 3;

            const Mat4 mirror = W(Mat4::translate({0.0f, floor, 0.0f}) *
                                  Mat4::scale({1.0f, -0.18f, 1.0f}) *
                                  Mat4::translate({0.0f, -floor, 0.0f}));
            GpuMaterial rb = back;
            rb.opacity = 0.045f;
            gpu_->draw(pub_back_, mirror * model, rb);
            GpuMaterial rf = face;
            rf.opacity = 0.050f;
            gpu_->draw(pub_quad_,
                       mirror * model * Mat4::translate({0.0f, 0.0f, 0.0365f}), rf);
            GpuMaterial rfrm = frame;
            rfrm.opacity = 0.035f;
            gpu_->draw(pub_frame_, mirror * model, rfrm);
            GpuMaterial rg = g;
            rg.opacity = 0.030f;
            gpu_->draw(pub_gold_, mirror * model, rg);
        };

        auto draw_side_plinth = [&](float x, float yaw) {
            const float lum = 0.38f;
            const float s = MUSEUM_PUBLISHER_SIDE_SCALE;
            const float ph = MUSEUM_PUBLISHER_SIDE_PLINTH_TOP - floor;
            const float pw = MUSEUM_PUBLISHER_PLINTH_W * s;
            const float pd = MUSEUM_PUBLISHER_PLINTH_D * s;
            const float pz = MUSEUM_PUBLISHER_SIDE_Z + 0.03f - pd * 0.5f;
            GpuMaterial m;
            m.albedo = Color3{wood.r * lum, wood.g * lum, wood.b * lum};
            m.roughness = 0.90f;
            m.unlit = true;
            gpu_->draw(pub_plinth_,
                       W(Mat4::translate({x, floor + ph * 0.5f, pz}) *
                         Mat4::rotate_y(yaw) * Mat4::scale({pw, ph, pd})),
                       m);
            GpuMaterial trim;
            trim.albedo = Color3{gold_dark.r * lum, gold_dark.g * lum, gold_dark.b * lum};
            trim.roughness = 0.80f;
            trim.metallic = 0.10f;
            gpu_->draw(pub_plinth_,
                       W(Mat4::translate({x, MUSEUM_PUBLISHER_SIDE_PLINTH_TOP + 0.003f,
                                          pz}) *
                         Mat4::rotate_y(yaw) *
                         Mat4::scale({pw + 0.012f, 0.008f, pd + 0.012f})),
                       trim);
            triangles_ += pub_plinth_.vertex_count / 3 * 2;
        };

        /* Side racks first: left, then right, so the main rack wins where a
         * crop brings them close on 4:3.  A list move carries the peeks one
         * rack along in the pressed direction. */
        const float pub_slide = move_slide_ * (float)swap_dir_ * 1.3f;
        draw_side_plinth(-side_x + pub_slide, MUSEUM_PUBLISHER_SIDE_YAW);
        draw_rack(1, -side_x + pub_slide, MUSEUM_PUBLISHER_SIDE_PLINTH_TOP,
                  MUSEUM_PUBLISHER_SIDE_Z, MUSEUM_PUBLISHER_SIDE_YAW,
                  MUSEUM_PUBLISHER_SIDE_SCALE, 0.38f);
        draw_side_plinth(side_x + pub_slide, -MUSEUM_PUBLISHER_SIDE_YAW);
        draw_rack(2, side_x + pub_slide, MUSEUM_PUBLISHER_SIDE_PLINTH_TOP,
                  MUSEUM_PUBLISHER_SIDE_Z, -MUSEUM_PUBLISHER_SIDE_YAW,
                  MUSEUM_PUBLISHER_SIDE_SCALE, 0.38f);

        /* Selected rack. */
        draw_rack(0, 0.0f, MUSEUM_PUBLISHER_PLINTH_TOP,
                  MUSEUM_PUBLISHER_BOARD_BOTTOM_Z, 0.0f, 1.0f, 1.0f);

        /* Plinth body + top lip. */
        {
            const float ph = MUSEUM_PUBLISHER_PLINTH_H;
            const float pz = MUSEUM_PUBLISHER_PLINTH_FRONT_Z -
                             MUSEUM_PUBLISHER_PLINTH_D * 0.5f;
            GpuMaterial m;
            m.albedo = wood;
            m.roughness = 0.90f;
            m.unlit = true;
            gpu_->draw(pub_plinth_,
                       W(Mat4::translate({0.0f, floor + ph * 0.5f, pz}) *
                         Mat4::scale({MUSEUM_PUBLISHER_PLINTH_W, ph,
                                      MUSEUM_PUBLISHER_PLINTH_D})),
                       m);
            triangles_ += pub_plinth_.vertex_count / 3;

            GpuMaterial lip;
            lip.albedo = color_from_hex(0x0B0A10);
            lip.roughness = 0.45f;
            lip.unlit = true;
            gpu_->draw(pub_plinth_,
                       W(Mat4::translate({0.0f,
                                          MUSEUM_PUBLISHER_PLINTH_TOP + 0.005f, pz}) *
                         Mat4::scale({MUSEUM_PUBLISHER_PLINTH_W + 0.020f, 0.012f,
                                      MUSEUM_PUBLISHER_PLINTH_D + 0.020f})),
                       lip);

            GpuMaterial line;
            line.albedo = gold;
            line.emissive = color_from_hex(0x241705);
            line.roughness = 0.75f;
            line.metallic = 0.10f;
            gpu_->draw(pub_plinth_,
                       W(Mat4::translate({0.0f,
                                          MUSEUM_PUBLISHER_PLINTH_TOP + 0.012f,
                                          MUSEUM_PUBLISHER_PLINTH_FRONT_Z + 0.001f}) *
                         Mat4::scale({MUSEUM_PUBLISHER_PLINTH_W + 0.010f, 0.007f,
                                      0.012f})),
                       line);
            triangles_ += pub_plinth_.vertex_count / 3 * 2;
        }

        /* Gold nameplate blank on the plinth front; the LVGL pill sits on
         * top of it at MUSEUM_PUBLISHER_PLAQUE_CY_FRAC. */
        {
            const float plate_w = museum_publisher_world_w(
                MUSEUM_PUBLISHER_PLAQUE_W_FRAC, MUSEUM_PUBLISHER_PLINTH_FRONT_Z, aspect);
            const float plate_h = museum_publisher_world_h(
                MUSEUM_PUBLISHER_PLAQUE_H_FRAC, MUSEUM_PUBLISHER_PLINTH_FRONT_Z);
            const float plate_cy = museum_publisher_y_at(
                MUSEUM_PUBLISHER_PLAQUE_CY_FRAC, MUSEUM_PUBLISHER_PLINTH_FRONT_Z);
            GpuMaterial m;
            m.albedo = color_from_hex(0x9C835C);
            m.emissive = color_from_hex(0x0E0A05);
            m.roughness = 0.62f;
            m.metallic = 0.10f;
            gpu_->draw(pub_plinth_,
                       W(Mat4::translate({0.0f, plate_cy,
                                          MUSEUM_PUBLISHER_PLINTH_FRONT_Z + 0.001f}) *
                         Mat4::scale({plate_w, plate_h, 0.012f})),
                       m);
            triangles_ += pub_plinth_.vertex_count / 3;
        }

        /* Faint plinth reflection. */
        {
            const Mat4 mirror = W(Mat4::translate({0.0f, floor, 0.0f}) *
                                  Mat4::scale({1.0f, -0.18f, 1.0f}) *
                                  Mat4::translate({0.0f, -floor, 0.0f}));
            const float ph = MUSEUM_PUBLISHER_PLINTH_H;
            const float pz = MUSEUM_PUBLISHER_PLINTH_FRONT_Z -
                             MUSEUM_PUBLISHER_PLINTH_D * 0.5f;
            GpuMaterial m;
            m.albedo = wood;
            m.roughness = 0.90f;
            m.unlit = true;
            m.opacity = 0.035f;
            gpu_->draw(pub_plinth_,
                       mirror * Mat4::translate({0.0f, floor + ph * 0.5f, pz}) *
                           Mat4::scale({MUSEUM_PUBLISHER_PLINTH_W, ph,
                                        MUSEUM_PUBLISHER_PLINTH_D}),
                       m);
        }

        gpu_->end_frame();
        return;
    }

    /* ── series shelf row ───────────────────────────────────────────────
     * One series as a row of cases standing on a low curved rail. The cases
     * are placed by un-projecting the same screen fractions the LVGL overlay
     * uses for its year/title plaques, so the plaques stay glued to the
     * boxes at every aspect ratio. */
    if (series_row_ && series_count_ > 0) {
        const int visible = museum_series_visible(series_count_);
        const float wh = museum_series_world_height(visible);
        const float box_aspect = museum_series_box_aspect(visible);
        const float ww = box_aspect * wh;
        const float top = MUSEUM_SERIES_STAND_TOP;
        const float aspect = out_h_ > 0 ? (float)out_w_ / (float)out_h_ : 1.6f;
        const float world_per_frac = 2.354f * aspect; /* 2 * 3.85 * tan(17 deg) * aspect */

        /* Build the stand/rail/trim/ticks meshes once (unit width, top at y = 0). */
        if (!series_stand_built_) {
            Mesh body, rail, trim, ticks;
            auto quad = [](Mesh& m, const Vec3& a, const Vec3& b, const Vec3& c,
                           const Vec3& d, const Vec3& n) {
                const uint32_t base = (uint32_t)m.positions.size();
                m.positions.insert(m.positions.end(), {a, b, c, d});
                m.normals.insert(m.normals.end(), {n, n, n, n});
                m.indices.insert(m.indices.end(),
                                 {base, base + 1, base + 2, base, base + 2, base + 3});
            };
            auto front_z = [](float u) { return 0.46f - 0.28f * u * u; };
            constexpr int kSeg = 40;
            for (int i = 0; i < kSeg; ++i) {
                const float u0 = -1.0f + 2.0f * (float)i / (float)kSeg;
                const float u1 = -1.0f + 2.0f * (float)(i + 1) / (float)kSeg;
                const float f0 = front_z(u0), f1 = front_z(u1);
                quad(body, {u0, 0.0f, -0.30f}, {u1, 0.0f, -0.30f}, {u1, 0.0f, f1},
                     {u0, 0.0f, f0}, {0, 1, 0});
                quad(body, {u0, 0.0f, f0}, {u1, 0.0f, f1}, {u1, -1.0f, f1},
                     {u0, -1.0f, f0}, {0, 0, 1});
                quad(body, {u0, -1.0f, -0.30f}, {u1, -1.0f, -0.30f},
                     {u1, 0.0f, -0.30f}, {u0, 0.0f, -0.30f}, {0, 0, -1});
                /* Lit top edge along the front of the rail, with a brass
                 * trim below it so the stand reads as a physical shelf. */
                quad(rail, {u0, 0.006f, f0 - 0.050f}, {u1, 0.006f, f1 - 0.050f},
                     {u1, 0.006f, f1}, {u0, 0.006f, f0}, {0, 1, 0});
                quad(rail, {u0, 0.006f, f0}, {u1, 0.006f, f1}, {u1, -0.025f, f1},
                     {u0, -0.025f, f0}, {0, 0, 1});
                quad(trim, {u0, -0.025f, f0 + 0.004f}, {u1, -0.025f, f1 + 0.004f},
                     {u1, -0.050f, f1 + 0.004f}, {u0, -0.050f, f0 + 0.004f},
                     {0, 0, 1});
            }
            for (int side = 0; side < 2; ++side) {
                const float u = side ? 1.0f : -1.0f;
                const float f = front_z(u);
                const Vec3 n = {u, 0, 0};
                if (side)
                    quad(body, {u, -1.0f, f}, {u, -1.0f, -0.30f}, {u, 0.0f, -0.30f},
                         {u, 0.0f, f}, n);
                else
                    quad(body, {u, -1.0f, -0.30f}, {u, -1.0f, f}, {u, 0.0f, f},
                         {u, 0.0f, -0.30f}, n);
            }
            /* Ruler ticks every 6% of the stand width, longer every 5th. */
            for (int i = -16; i <= 16; ++i) {
                const float u = (float)i * 0.06f;
                const float f = front_z(u) + 0.005f;
                const float h = (i % 5 == 0) ? 0.100f : 0.055f;
                quad(ticks, {u - 0.0045f, -0.050f, f}, {u + 0.0045f, -0.050f, f},
                     {u + 0.0045f, -0.050f - h, f}, {u - 0.0045f, -0.050f - h, f},
                     {0, 0, 1});
            }
            series_stand_ = gpu_->upload(body);
            series_rail_ = gpu_->upload(rail);
            series_trim_ = gpu_->upload(trim);
            series_ticks_ = gpu_->upload(ticks);
            series_stand_built_ = true;
        }

        /* Screen-fraction -> world-X inversion using the live camera. */
        const Mat4 view = Mat4::look_at(cam.eye, cam.target, {0.0f, 1.0f, 0.0f});
        const Mat4 proj = Mat4::perspective(radians(cam.fov_deg), aspect, 0.05f, 100.0f);
        auto project_frac = [&](float wx, float wy, float wz) {
            const Vec4 clip = proj * view * Vec4{wx, wy, wz, 1.0f};
            return 0.5f + 0.5f * (clip.x / clip.w);
        };
        auto x_for_frac = [&](float frac, float wy, float wz) {
            float lo = -10.0f, hi = 10.0f;
            for (int k = 0; k < 36; ++k) {
                const float mid = 0.5f * (lo + hi);
                if (project_frac(mid, wy, wz) < frac)
                    lo = mid;
                else
                    hi = mid;
            }
            return 0.5f * (lo + hi);
        };

        const float box_wfrac = museum_series_width_frac(visible, aspect);
        const float first_frac = museum_series_center_frac(visible, 0, aspect);
        const float last_frac = museum_series_center_frac(visible, visible - 1, aspect);
        /* Keep the whole stand inside the frame on every aspect, including
         * 4:3 where the horizontal field of view is at its narrowest. */
        const float row_halffrac =
            0.5f * (last_frac - first_frac) + box_wfrac * 0.52f + 0.015f;
        const float stand_halfw = row_halffrac * world_per_frac;
        const float stand_band = 0.20f;

        /* Soft pool of light on the floor under the rail. */
        if (shadow_tex_.valid()) {
            GpuMaterial pool;
            pool.albedo = Color3{accent.r * 0.7f, accent.g * 0.7f, accent.b * 0.7f};
            pool.unlit = true;
            pool.additive = true;
            pool.texture = accent_glow_[0];
            pool.opacity = 0.18f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({0.0f, -0.30f, 0.10f}) *
                         Mat4::rotate_x(-1.5707964f) *
                         Mat4::scale({stand_halfw * 2.6f, 0.72f, 1.0f})),
                       pool);
            triangles_ += shadow_quad_.vertex_count / 3;
        }

        /* Previous/next series peeking in at the frame edges, on shorter,
         * dimmer stands set further back. Only two boxes per side: the inner
         * one sits just inside the edge and the outer one is half cropped. */
        auto draw_peek_group = [&](int first_slot, int n, bool left) {
            if (n <= 0) return;
            bool any = false;
            for (int i = 0; i < n; ++i)
                if (series_slots_[first_slot + i].ready()) any = true;
            if (!any) return;
            const float peek_scale = std::max(0.10f, wh * MUSEUM_SERIES_PEEK_SCALE);
            const float peek_aspect = box_aspect;
            const float peek_top = top - 0.05f;
            const float peek_wfrac = peek_aspect * peek_scale / world_per_frac;
            const float inner = peek_wfrac * 0.55f + 0.015f;
            const float step = peek_wfrac * 1.05f;
            const float group_center = inner - step * 0.5f;
            const float group_frac = left ? group_center : 1.0f - group_center;
            const float stand_x = x_for_frac(group_frac, peek_top, -0.55f);
            const float stand_half =
                (step * world_per_frac + peek_aspect * peek_scale) * 0.5f + 0.03f;
            /* Short stand under the peeks. */
            if (series_stand_.index_count) {
                GpuMaterial m;
                m.albedo = color_from_hex(0x121018);
                m.roughness = 0.88f;
                gpu_->draw(series_stand_,
                           W(Mat4::translate({stand_x, peek_top, -0.55f}) *
                             Mat4::scale({stand_half, 0.070f, 1.0f})),
                           m);
                triangles_ += series_stand_.vertex_count / 3;
            }
            for (int i = 0; i < n; ++i) {
                const Stage::ShelfSlot& s = series_slots_[first_slot + i];
                if (!s.ready() || !s.face.index_count) continue;
                const float frac = inner - step * (float)i;
                const float at = left ? frac : 1.0f - frac;
                const float x = x_for_frac(at, peek_top + peek_scale * 0.5f, -0.55f);
                const Mat4 model = Mat4::translate({x, peek_top + peek_scale * 0.5f, -0.55f}) *
                                   Mat4::rotate_y((left ? 1.0f : -1.0f) * 0.34f) *
                                   Mat4::scale({peek_aspect * peek_scale, peek_scale,
                                                peek_scale});
                GpuMaterial body;
                body.albedo = color_from_hex(0x16141E);
                body.roughness = 0.80f;
                gpu_->draw(s.body, W(model), body);
                GpuMaterial face;
                face.albedo = Color3{1, 1, 1};
                face.unlit = true;
                face.texture = s.tex;
                face.opacity = 0.42f;
                gpu_->draw(s.face, W(model * Mat4::translate({0.0f, 0.0f, kBoxD * 0.5f + kFaceLift})),
                           face);
                triangles_ += (s.body.vertex_count + s.face.vertex_count) / 3;
            }
        };
        /* Slots are ordered: previous tail first, then next head. */
        draw_peek_group(kSeriesOwnMax, kSeriesPeekMax, true);
        draw_peek_group(kSeriesOwnMax + kSeriesPeekMax, kSeriesPeekMax, false);

        /* The rail itself. */
        if (series_stand_.index_count) {
            GpuMaterial m;
            m.albedo = color_from_hex(0x17151F);
            m.roughness = 0.82f;
            gpu_->draw(series_stand_,
                       W(Mat4::translate({0.0f, top, 0.0f}) *
                         Mat4::scale({stand_halfw, stand_band, 1.0f})),
                       m);
            triangles_ += series_stand_.vertex_count / 3;

            GpuMaterial rail;
            rail.albedo = accent;
            rail.emissive = accent;
            rail.unlit = true;
            rail.opacity = 0.85f;
            gpu_->draw(series_rail_,
                       W(Mat4::translate({0.0f, top, 0.0f}) *
                         Mat4::scale({stand_halfw, stand_band, 1.0f})),
                       rail);
            triangles_ += series_rail_.vertex_count / 3;

            GpuMaterial trim;
            trim.albedo = color_from_hex(0xD8B36A);
            trim.emissive = color_from_hex(0x2A1D08);
            trim.roughness = 0.38f;
            gpu_->draw(series_trim_,
                       W(Mat4::translate({0.0f, top, 0.0f}) *
                         Mat4::scale({stand_halfw, stand_band, 1.0f})),
                       trim);
            triangles_ += series_trim_.vertex_count / 3;

            GpuMaterial tick;
            tick.albedo = color_from_hex(0xB79248);
            tick.roughness = 0.45f;
            gpu_->draw(series_ticks_,
                       W(Mat4::translate({0.0f, top, 0.0f}) *
                         Mat4::scale({stand_halfw, stand_band, 1.0f})),
                       tick);
            triangles_ += series_ticks_.vertex_count / 3;
        }

        {
            static int dbg_n;
            if (std::getenv("TAIJI_MUM_DBG") && (dbg_n++ % 30) == 0) {
                int ready = 0;
                for (int i = 0; i < kSeriesSlots; ++i)
                    if (series_slots_[i].ready()) ready++;
                std::fprintf(stderr, "[dbg] series draw kind=%d phase=%d slide=%.3f fade=%.2f ready=%d count=%d\n",
                             trans_kind_, trans_phase_, move_slide_, pose_fade_, ready, series_count_);
            }
        }
        /* The selected series' own cases.  A list move slides them towards
         * the pressed side: every case starts one slot past its goal (in the
         * direction the row is travelling) and eases back over 0.42 s, the
         * showcase's item-holder tween.  One slot is the row's own spacing;
         * its world width is taken at the stand's depth so the fan keeps its
         * proportions. */
        const float slot_frac = museum_series_spacing_frac(visible) > 0.0f
                                    ? museum_series_spacing_frac(visible)
                                    : museum_series_width_frac(visible, aspect);
        const float slot_world =
            slot_frac * world_per_frac * 0.62f; /* stand sits further back */
        const float slide = move_slide_ * (float)swap_dir_ * slot_world;
        for (int i = 0; i < visible; ++i) {
            const Stage::ShelfSlot& s = series_slots_[i];
            if (!s.ready() || !s.face.index_count) continue;
            const float frac = museum_series_center_frac(visible, i, aspect);
            const float x = x_for_frac(frac, top + wh * 0.5f, 0.0f) + slide;
            const float yaw = (frac - 0.5f) * 0.36f;
            const Mat4 model = Mat4::translate({x, top + wh * 0.5f, 0.0f}) *
                               Mat4::rotate_y(yaw) * Mat4::scale({ww, wh, wh});

            GpuMaterial body;
            body.albedo = color_from_hex(0x24222E);
            body.roughness = 0.70f;
            body.opacity = pose_fade_;
            gpu_->draw(s.body, W(model), body);
            GpuMaterial face;
            face.albedo = Color3{1, 1, 1};
            face.unlit = true;
            face.texture = s.tex;
            face.opacity = pose_fade_;
            gpu_->draw(s.face, W(model * Mat4::translate({0.0f, 0.0f, kBoxD * 0.5f + kFaceLift})),
                       face);
            triangles_ += (s.body.vertex_count + s.face.vertex_count) / 3;

            /* Contact shadow on the rail top. */
            if (shadow_tex_.valid()) {
                GpuMaterial sh;
                sh.albedo = Color3{0, 0, 0};
                sh.unlit = true;
                sh.texture = shadow_tex_;
                sh.opacity = 0.34f;
                gpu_->draw(shadow_quad_,
                           W(Mat4::translate({x, top + 0.004f, 0.16f}) *
                             Mat4::rotate_x(-1.5707964f) *
                             Mat4::scale({ww * 0.95f, 0.26f, 1.0f})),
                           sh);
                triangles_ += shadow_quad_.vertex_count / 3;
            }

            /* Faint mirrored copy on the polished floor in front of the rail. */
            const Mat4 mirror = Mat4::translate({0.0f, top, 0.0f}) *
                                Mat4::scale({1.0f, -0.11f, 1.0f}) *
                                Mat4::translate({0.0f, -top, 0.0f});
            const Mat4 refl = Mat4::translate({0.0f, -0.010f, 0.60f}) * mirror * model;
            GpuMaterial rb = body;
            rb.opacity = 0.026f;
            gpu_->draw(s.body, W(refl), rb);
            GpuMaterial rf = face;
            rf.opacity = 0.030f;
            gpu_->draw(s.face, W(refl * Mat4::translate({0.0f, 0.0f, kBoxD * 0.5f + kFaceLift})),
                       rf);
        }

        gpu_->end_frame();
        return;
    }


    const Mat4 shelf_shift = shelf_move_slide != 0.0f
                                 ? Mat4::translate({shelf_move_slide, 0.0f, 0.0f})
                                 : Mat4::identity();
    const Mat4 shelf_box_model = shelf_shift * box_model;
    if (want_box && box_body_.index_count > 0) {
        GpuMaterial m;
        m.albedo = color_from_hex(0x2E2A4A);
        m.roughness = 0.70f;
        m.opacity = shelf_ ? pose_fade_ : 1.0f;
        gpu_->draw(box_body_, W(shelf_box_model), m);
        triangles_ += box_body_.vertex_count / 3;
    }

    /* Printed faces: art is taken from the texture, key light modulates it. */
    if (want_box) {
        GpuMaterial m;
        m.albedo = Color3{1.0f, 1.0f, 1.0f};
        m.roughness = 0.45f;
        m.unlit = true;
        m.opacity = shelf_ ? pose_fade_ : 1.0f;

        const float hz = kBoxD * 0.5f + kFaceLift;
        const float hx = box_w_ * 0.5f + kFaceLift;

        if (front_tex_.valid()) {
            m.texture = front_tex_;
            gpu_->draw(box_front_, W(shelf_box_model * Mat4::translate({0.0f, 0.0f, hz})), m);
            triangles_ += box_front_.vertex_count / 3;
        }
        if (back_tex_.valid()) {
            m.texture = back_tex_;
            gpu_->draw(box_back_,
                       W(shelf_box_model * Mat4::translate({0.0f, 0.0f, -hz}) *
                         Mat4::rotate_y(3.1415927f)),
                       m);
            triangles_ += box_back_.vertex_count / 3;
        }
        if (spine_tex_.valid()) {
            m.texture = spine_tex_;
            gpu_->draw(box_spine_,
                       W(shelf_box_model * Mat4::translate({-hx, 0.0f, 0.0f}) *
                         Mat4::rotate_y(-1.5707964f) * Mat4::rotate_z(1.5707964f)),
                       m);
            triangles_ += box_spine_.vertex_count / 3;
        }
    }

    if (want_cart && cart_shell_.index_count > 0) {
        const Mat4 cart_m = shelf_shift * cart_model;
        {
            GpuMaterial m;
            if (shelf_) {
                /* The reference shelf uses neutral grey cartridges; the hall's
                 * theme tint would push them blue. */
                m.albedo = color_from_hex(0x4A4842);
            } else {
                const Color3 shell = color_from_hex(theme_.shell);
                m.albedo = Color3{shell.r * 0.55f, shell.g * 0.55f, shell.b * 0.55f};
            }
            m.roughness = 0.55f;
            m.opacity = shelf_ ? pose_fade_ : 1.0f;
            gpu_->draw(cart_shell_, W(cart_m), m);
            triangles_ += cart_shell_.vertex_count / 3;
        }
        {
            GpuMaterial l;
            l.albedo = Color3{0.92f, 0.92f, 0.92f};
            l.unlit = true;
            l.roughness = 0.5f;
            l.texture = label_tex_;
            l.opacity = shelf_ ? pose_fade_ : 1.0f;
            gpu_->draw(cart_label_, W(cart_m), l);
            triangles_ += cart_label_.vertex_count / 3;
        }
        {
            GpuMaterial s;
            s.albedo = Color3{0.48f, 0.45f, 0.37f};
            s.roughness = 0.38f;
            s.opacity = shelf_ ? pose_fade_ : 1.0f;
            gpu_->draw(cart_screw_, W(cart_m), s);
            triangles_ += cart_screw_.vertex_count / 3;
        }
    }

    /* ── shelf neighbours ───────────────────────────────────────────────
     * The reference displays the selected case with real covers receding on
     * both sides: each neighbour is a smaller, deeper case with a cartridge
     * tucked in front-right, and a faint mirrored copy on the floor. */
    if (shelf_ && !shelf_empty_ && cart_shell_.index_count > 0) {
        struct NbPose {
            float dx, dz, s, yaw, bottom, lum;
        };
        /* Pairs ordered |d| = 1, 2, 3. The screen line rises only a few
         * pixels from the hero to the farthest case, so each receding case
         * sits a little lower in world space than the one before it. `lum`
         * dims the case and its cart with depth. */
        static const NbPose kPose[3][2] = {
            {{-1.95f, -1.60f, 0.88f, -0.26f, -0.473f, 0.78f},
             { 2.13f, -2.00f, 0.88f,  0.26f, -0.463f, 0.78f}},
            {{-3.60f, -3.40f, 0.70f, -0.34f, -0.703f, 0.62f},
             { 3.85f, -3.80f, 0.70f,  0.34f, -0.763f, 0.62f}},
            {{-6.00f, -4.80f, 0.50f, -0.40f, -0.815f, 0.50f},
             { 5.00f, -5.00f, 0.50f,  0.40f, -0.825f, 0.50f}},
        };
        /* Slots 0..2 are the left-hand cases, 3..5 the right-hand ones. */
        static const int kSlot[3][2] = {{0, 3}, {1, 4}, {2, 5}};

        auto draw_nb = [&](int slot, const NbPose& p) {
            const Stage::ShelfSlot& s = shelf_slots_[slot];
            if (!s.ready()) return;
            const float y = p.bottom + s.h * p.s * 0.5f;
            /* List move: the whole neighbour row travels one case position
             * towards the pressed side and eases back during the rebuild. */
            const Mat4 model = Mat4::translate({box_x + p.dx + shelf_move_slide, y, p.dz}) *
                               Mat4::rotate_y(p.yaw) *
                               Mat4::scale({p.s, p.s, p.s});
            /* Mirror about this case's own bottom, so the reflection is
             * attached even though the display shelf slopes with depth. */
            const Mat4 mirror = Mat4::translate({0.0f, p.bottom, 0.0f}) *
                                Mat4::scale({1.0f, -0.24f, 1.0f}) *
                                Mat4::translate({0.0f, -p.bottom, 0.0f});

            /* Cartridge proportional to its case: ~55% of the case height,
             * and therefore much smaller than the hero's cartridge. */
            float nb_cart_scale = 0.50f * s.h * p.s / 1.181f;
            nb_cart_scale = std::max(0.20f, std::min(0.55f, nb_cart_scale));
            const Mat4 cart_local = Mat4::translate({0.78f, -s.h * 0.5f + 0.10f, 0.36f}) *
                                    Mat4::rotate_x(-0.12f) *
                                    Mat4::scale({nb_cart_scale, nb_cart_scale * 1.25f,
                                                 nb_cart_scale}) *
                                    Mat4::translate({0.0f, -0.0245f, -0.0277f});
            const Mat4 cm = model * cart_local;
            const Mat4 face_off = Mat4::translate({0.0f, 0.0f, kBoxD * 0.5f + kFaceLift});

            GpuMaterial body;
            body.albedo = color_from_hex(0x24222E);
            body.roughness = 0.70f;
            body.opacity = pose_fade_;
            gpu_->draw(s.body, W(model), body);

            GpuMaterial face;
            face.albedo = Color3{1.0f, 1.0f, 1.0f};
            face.unlit = true;
            face.texture = s.tex;
            /* Textured surfaces take their colour from the image, so the
             * depth dim is applied as blending with the dark card body. */
            face.opacity = p.lum * pose_fade_;
            gpu_->draw(s.face, W(model * face_off), face);

            GpuMaterial shell;
            shell.albedo = color_from_hex(0x6A675E);
            shell.albedo = Color3{shell.albedo.r * p.lum, shell.albedo.g * p.lum,
                                  shell.albedo.b * p.lum};
            shell.roughness = 0.55f;
            gpu_->draw(cart_shell_, W(cm), shell);

            GpuMaterial lbl;
            lbl.albedo = Color3{1.0f, 1.0f, 1.0f};
            lbl.unlit = true;
            lbl.texture = s.tex;
            lbl.opacity = p.lum;
            gpu_->draw(cart_label_, W(cm), lbl);

            /* Faint, flattened mirror image under the polished floor. */
            GpuMaterial rb = body;
            rb.opacity = 0.10f;
            gpu_->draw(s.body, W(mirror * model), rb);
            GpuMaterial rf = face;
            rf.opacity = 0.10f * p.lum;
            gpu_->draw(s.face, W(mirror * model * face_off), rf);
            GpuMaterial rs = shell;
            rs.opacity = 0.08f;
            const Vec4 cart_bottom = cm * Vec4{0.0f, -0.472f, 0.0f, 1.0f};
            const Mat4 cart_mirror = Mat4::translate({0.0f, cart_bottom.y, 0.0f}) *
                                     Mat4::scale({1.0f, -0.24f, 1.0f}) *
                                     Mat4::translate({0.0f, -cart_bottom.y, 0.0f});
            gpu_->draw(cart_shell_, W(cart_mirror * cm), rs);
            GpuMaterial rl = lbl;
            rl.opacity = 0.08f * p.lum;
            gpu_->draw(cart_label_, W(cart_mirror * cm), rl);

            /* Soft contact shadow so the case reads as standing on the
             * polished floor rather than hovering above its reflection. */
            if (shadow_tex_.valid()) {
                GpuMaterial sh;
                sh.albedo = Color3{0.0f, 0.0f, 0.0f};
                sh.unlit = true;
                sh.texture = shadow_tex_;
                sh.opacity = 0.30f;
                gpu_->draw(shadow_quad_,
                           W(Mat4::translate({box_x + p.dx, p.bottom + 0.004f, p.dz}) *
                             Mat4::rotate_x(-1.5707964f) *
                             Mat4::scale({1.35f * p.s, 0.50f, 1.0f})),
                           sh);
            }
        };

        /* Far cases first so nearer ones win the depth test cleanly. */
        for (int d = 2; d >= 0; --d) {
            draw_nb(kSlot[d][0], kPose[d][0]);
            draw_nb(kSlot[d][1], kPose[d][1]);
        }

        /* The selected exhibit also casts a faint mirror image, mirrored
         * about the hero's own bottom edge. */
        {
            const Mat4 hero_mirror =
                Mat4::translate({0.0f, kShelfHeroBottom, 0.0f}) *
                Mat4::scale({1.0f, -0.24f, 1.0f}) *
                Mat4::translate({0.0f, -kShelfHeroBottom, 0.0f});
            GpuMaterial body;
            body.albedo = color_from_hex(0x2E2A4A);
            body.roughness = 0.70f;
            body.opacity = 0.09f;
            gpu_->draw(box_body_, W(hero_mirror * box_model), body);
            if (front_tex_.valid()) {
                GpuMaterial face;
                face.albedo = Color3{1.0f, 1.0f, 1.0f};
                face.unlit = true;
                face.texture = front_tex_;
                face.opacity = 0.10f;
                gpu_->draw(box_front_,
                           W(hero_mirror * box_model *
                             Mat4::translate({0.0f, 0.0f, kBoxD * 0.5f + kFaceLift})),
                           face);
            }
            GpuMaterial shell;
            shell.albedo = color_from_hex(0x4A4842);
            shell.roughness = 0.55f;
            shell.opacity = 0.07f;
            const Vec4 cart_bottom = cart_model * Vec4{0.0f, -0.472f, 0.0f, 1.0f};
            const Mat4 cart_mirror = Mat4::translate({0.0f, cart_bottom.y, 0.0f}) *
                                     Mat4::scale({1.0f, -0.24f, 1.0f}) *
                                     Mat4::translate({0.0f, -cart_bottom.y, 0.0f});
            gpu_->draw(cart_shell_, W(cart_mirror * cart_model), shell);
            if (label_tex_.valid()) {
                GpuMaterial lbl;
                lbl.albedo = Color3{0.92f, 0.92f, 0.92f};
                lbl.unlit = true;
                lbl.texture = label_tex_;
                lbl.opacity = 0.07f;
                gpu_->draw(cart_label_, W(cart_mirror * cart_model), lbl);
            }
        }
    }

    /* Pedestal. */
    if (!shelf_) {
        /* Polished light marble: the texture carries the colour and veins. */
        GpuMaterial m;
        m.albedo = Color3{1.0f, 1.0f, 1.0f};
        m.texture = marble_tex_;
        m.roughness = 0.30f;
        /* Turntable base: it turns with the exhibit, which is visible in the
         * marble veins sweeping past. */
        gpu_->draw(pedestal_, W(Mat4::translate({0.0f, floor_y - 0.05f, 0.0f}) *
                                     Mat4::rotate_y(yaw)),
                   m);
        triangles_ += pedestal_.vertex_count / 3;
    }

    /* Thin metal trim around the stage edge: gives the platform an edge that
     * catches the spot instead of fading into the backdrop. (The shelf draws
     * its glow ring in the background pass so the cartridges sit above it.) */
    if (!shelf_ && rim_ring_.index_count > 0) {
        GpuMaterial m;
        m.albedo = color_from_hex(0x8E94A2);
        m.roughness = 0.26f;
        gpu_->draw(rim_ring_, W(Mat4::translate({0.0f, floor_y - 0.004f, 0.0f}) *
                                      Mat4::rotate_y(yaw)),
                   m);
        triangles_ += rim_ring_.vertex_count / 3;
    }

    /* Circular pool of light on the stage: the overhead beam landing on the
     * pedestal. Additive, so it only brightens the surface under it. */
    if (shadow_tex_.valid()) {
        GpuMaterial pool;
        const bool light = theme_.light_bg;
        const Color3 acc = color_from_hex(theme_.accent);
        pool.albedo = (light || shelf_)
                          ? Color3{acc.r * 0.70f, acc.g * 0.70f, acc.b * 0.70f}
                          : Color3{1.0f, 0.94f, 0.82f};
        pool.unlit = true;
        pool.additive = !light;
        pool.texture = (light || shelf_) ? accent_glow_[0] : glow_tex_;
        /* Halve the floor pool on the empty 收藏 / 最近 halls as well, so the
         * room stays dark under the dashed frame. */
        pool.opacity = shelf_empty_ ? 0.09f
                                   : shelf_ ? 0.18f
                                            : (light ? 0.62f : 0.70f);
        gpu_->draw(shadow_quad_,
                   W(Mat4::translate({shelf_ ? -0.03f : 0.0f,
                                      floor_y + (shelf_ ? 0.002f : 0.010f), 0.02f}) *
                     Mat4::rotate_x(-1.5707964f) *
                     Mat4::scale(shelf_ ? Vec3{2.40f, 1.70f, 1.0f}
                                        : Vec3{1.95f, 1.75f, 1.0f})),
                   pool);
        triangles_ += shadow_quad_.vertex_count / 3;
    }

    /* Contact shadows on the pedestal surface: one under the leaning cartridge,
     * a wider and fainter one under the floating case. */
    if (shadow_tex_.valid()) {
        const Mat4 flat = Mat4::rotate_x(-1.5707964f);
        GpuMaterial sm;
        sm.albedo = Color3{0.0f, 0.0f, 0.0f};
        sm.unlit = true;
        sm.texture = shadow_tex_;

        if (want_cart) {
            /* Contact shadow under the cartridge (its base moves with the case
             * when it leans on it). */
            Vec3 cart_ground{0.0f, 0.0f, 0.16f};
            float cart_shadow_scale = 0.62f;
            if (both) {
                const Vec4 p = box_model * Vec4{0.40f, -box_h_ * 0.5f, 0.21f, 1.0f};
                cart_ground = {p.x, 0.0f, p.z};
                cart_shadow_scale = 0.80f;
            }
            sm.opacity = 0.62f;
            const float cart_ground_y = shelf_ ? kShelfHeroBottom + 0.003f
                                               : floor_y + 0.003f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({cart_ground.x, cart_ground_y, cart_ground.z}) *
                         flat * Mat4::scale({cart_shadow_scale, 0.46f, 1.0f})),
                       sm);
            triangles_ += shadow_quad_.vertex_count / 3;
        }

        if (want_box) {
            /* Fainter pool under the case; it follows the case's x offset. */
            sm.opacity = 0.20f;
            const float box_shadow_y = shelf_ ? kShelfHeroBottom + 0.005f
                                              : floor_y + 0.005f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({box_x, box_shadow_y, 0.05f}) * flat *
                         Mat4::scale({1.05f, 0.62f, 1.0f})),
                       sm);
            triangles_ += shadow_quad_.vertex_count / 3;
        }
    }

    /* Console lying on the pedestal, screen up, behind the exhibit. */
    if (!shelf_ && show_console_ && exhibit_mode_ != 1 && console_body_.index_count > 0) {
        /* In the cartridge-only hall the machine itself stands behind it,
         * leaning back 20 degrees like a display unit. */
        constexpr float kConsoleScale = 0.58f;
        const Mat4 base = Mat4::translate({-0.62f, floor_y + 0.25f, -0.30f}) *
                          Mat4::rotate_y(0.62f + yaw * 0.20f) * Mat4::rotate_x(-0.12f) *
                          Mat4::scale({kConsoleScale, kConsoleScale, kConsoleScale});

        GpuMaterial body;
        const Color3 shell = color_from_hex(theme_.shell);
        body.albedo = Color3{shell.r * 0.85f, shell.g * 0.85f, shell.b * 0.85f};
        body.roughness = 0.38f;
        gpu_->draw(console_body_, W(base), body);
        triangles_ += console_body_.vertex_count / 3;

        GpuMaterial bezel;
        bezel.albedo = color_from_hex(0x15161C);
        bezel.roughness = 0.30f;
        gpu_->draw(console_bezel_, W(base * Mat4::translate({0.0f, 0.05f, 0.101f})), bezel);
        triangles_ += console_bezel_.vertex_count / 3;

        GpuMaterial screen;
        screen.albedo = Color3{1.0f, 1.0f, 1.0f};
        screen.unlit = true;
        screen.texture = screen_tex_;
        gpu_->draw(console_screen_, W(base * Mat4::translate({0.0f, 0.05f, 0.112f})), screen);
        triangles_ += console_screen_.vertex_count / 3;

        GpuMaterial btn;
        btn.albedo = color_from_hex(0x2A2C36);
        btn.roughness = 0.35f;
        gpu_->draw(console_dpad_, W(base * Mat4::translate({-0.42f, 0.02f, 0.105f})), btn);
        gpu_->draw(console_dpad_,
                   W(base * Mat4::translate({-0.42f, 0.02f, 0.105f}) *
                     Mat4::rotate_z(1.5707964f)),
                   btn);
        gpu_->draw(console_btn_, W(base * Mat4::translate({0.40f, 0.08f, 0.105f})), btn);
        gpu_->draw(console_btn_, W(base * Mat4::translate({0.50f, -0.02f, 0.105f})), btn);
        gpu_->draw(console_pill_, W(base * Mat4::translate({0.02f, -0.30f, 0.105f})), btn);
        gpu_->draw(console_pill_, W(base * Mat4::translate({0.20f, -0.30f, 0.105f})), btn);
        triangles_ += (console_dpad_.vertex_count + console_btn_.vertex_count) * 2 / 3;
    }

    /* --- pass 2: translucent geometry -------------------------------- */
    /* Orbital rings now circle the box rather than the card. */
    for (int i = 0; !shelf_ && i < 2; ++i) {
        const float phase = (float)t_ * (i ? -0.28f : 0.40f) + i * 1.7f;
        const float sc = 0.95f + std::max(box_w_, box_h_) * 0.55f + i * 0.22f;
        GpuMaterial m;
        m.albedo = i ? accent2 : accent;
        m.emissive = i ? accent2 : accent;
        m.unlit = true;
        m.opacity = i ? 0.32f : 0.45f;
        const Mat4 model = Mat4::translate({0.0f, box_y - 0.06f, 0.0f}) *
                           Mat4::rotate_y(yaw * 0.5f) *
                           Mat4::rotate_x(1.20f + (i ? 0.25f : -0.15f)) * Mat4::rotate_y(phase) *
                           Mat4::scale({sc, sc, sc});
        gpu_->draw(i ? ring_s_ : ring_l_, W(model), m);
        triangles_ += (i ? ring_s_ : ring_l_).vertex_count / 3;
    }

    gpu_->end_frame();
}

void Stage::render()
{
    if (!gpu_ || out_w_ <= 0) return;
    build_scene(focus_smooth_, dim_);
    dirty_ = false;
}

}  // namespace pm
