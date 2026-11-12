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

#include "generated/pm_cart_mesh.h"
#include "pm_model.h"
#include "generated/pm_console_decal.h"
#include "generated/pm_console_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace pm {
namespace {

constexpr double kTau = 6.283185307179586;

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

    if (std::fabs(dim_target_ - dim_) > 0.002f) {
        /* Separate, slower rate: the exhibit slide is the one motion the user
         * watches, so give it ~0.4 s instead of snapping with the camera. */
        const float kd = (float)std::min(1.0, dt * 4.2);
        dim_ = lerpf(dim_, dim_target_, kd);
    }
    /* The camera drifts continuously, so the hall animates while visible. */
    dirty_ = true;
}

void Stage::build_scene(float focus, float open_amount)
{
    if (!gpu_) return;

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
                    constexpr int kCols = 16, kRows = 48;
                    Mesh col;
                    auto smooth = [](float a, float b, float x) {
                        const float t = std::max(0.0f, std::min(1.0f, (x - a) / (b - a)));
                        return t * t * (3.0f - 2.0f * t);
                    };
                    for (int r = 0; r <= kRows; ++r) {
                        const float v = (float)r / (float)kRows;
                        const float fy = smooth(0.0f, 0.22f, v) * (1.0f - smooth(0.72f, 1.0f, v));
                        for (int cIdx = 0; cIdx <= kCols; ++cIdx) {
                            const float u = (float)cIdx / (float)kCols;
                            const float fx = smooth(0.0f, 0.30f, u) * (1.0f - smooth(0.70f, 1.0f, u));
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

                /* Vertical gradient for the cone: opaque at the emitter, gone at
                 * the top. (Per-vertex alpha was added to the shader but the
                 * additive path ignores it in this scene, so the gradient lives
                 * in the texture.) */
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
                    picker_beam_tex_[a] = gpu_->upload_texture(tex.data(), kTW, kTH);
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
            {
                constexpr int kN = 64;
                for (int a = 0; a < 4; ++a) {
                    /* Use the sRGB accent directly: the texture is authored in
                     * display space, and linear values came out too dark. */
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
                    accent_glow_[a] = gpu_->upload_texture(g.data(), kN, kN);
                }
            }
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
        gpu_->begin_frame(cam, color_from_hex(0x07060E), color_from_hex(0x0B0A16));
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
            GpuMaterial glow;
            glow.unlit = true;
            glow.additive = true;
            glow.albedo = Color3{acc.r * 2.3f, acc.g * 2.3f, acc.b * 2.3f};
            glow.opacity = 0.42f;
            glow.unlit = true;
            glow.additive = true;
            glow.vertex_alpha = true;
            glow.albedo = Color3{acc.r * 0.85f, acc.g * 0.85f, acc.b * 0.85f};
            glow.opacity = 0.40f;
            if (glow_bar_.index_count > 0) {
                gpu_->draw(glow_bar_, Mat4::translate({0.0f, 0.02f, -0.95f}) *
                                          Mat4::scale({3.10f, 3.10f, 1.0f}),
                           glow);
                triangles_ += glow_bar_.vertex_count / 3;
            }
        }

        /* Drifting dust: additive squares that give the dark shelf some life. */
        if (particle_quad_.index_count > 0) {
            GpuMaterial dust;
            dust.unlit = true;
            dust.additive = true;
            dust.texture = particle_tex_;
            {
                const Color3 acc = color_from_hex(palette::platform_accent(picker_index_));
                dust.albedo = Color3{0.55f + acc.r * 0.9f, 0.55f + acc.g * 0.9f,
                                     0.55f + acc.b * 0.9f};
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
                const float x = std::cos(ang) * radius * (0.4f + 0.6f * fy);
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
            const float x = pose.x;
            const float lift = pose.y;
            const float zz = pose.z;
            const float rot = rot_at(d);
            const float s = pose.w * 0.95f;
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

            if (sel) {
                /* Coloured glow around the hero: two additive layers of the
                 * accent-tinted radial texture (the shader takes textured
                 * surfaces' colour from the image, so tinting happens here). */
                GpuMaterial halo;
                halo.unlit = true;
                halo.additive = true;
                halo.texture = accent_glow_[picker_index_ % 4];
                halo.opacity = 0.95f;
                gpu_->draw(particle_quad_,
                           Mat4::translate({x, lift + 0.02f, zz - 0.55f}) *
                               Mat4::rotate_x(1.5707964f) * Mat4::scale({2.8f, 2.0f, 1.0f}),
                           halo);
                halo.opacity = 1.0f;
                gpu_->draw(particle_quad_,
                           Mat4::translate({x, lift + 0.02f, zz - 0.45f}) *
                               Mat4::rotate_x(1.5707964f) * Mat4::scale({1.8f, 1.3f, 1.0f}),
                           halo);
            }
            if (models_[i].loaded && i < 3) {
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
        gpu_->begin_frame(cam, color_from_hex(0x0B0A16), color_from_hex(0x07060E));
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

    const Color3 top = color_from_hex(0x0B0A16);
    const Color3 bottom = color_from_hex(0x07060E);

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
    /* Keep the horizontal field of view constant across screen shapes: a fixed
     * vertical FOV squeezes the exhibit into the side panel on 4:3. */
    {
        const float aspect = out_h_ > 0 ? (float)out_w_ / (float)out_h_ : 1.6f;
        const float ref = 1.60f, ref_fov = 34.0f;
        const float t = std::tan(ref_fov * 0.5f * 3.14159265f / 180.0f);
        float fov = 2.0f * std::atan(t * ref / aspect) * 180.0f / 3.14159265f;
        cam.fov_deg = std::max(26.0f, std::min(46.0f, fov));
    }
    cam.target = {shift * 0.1f + sway * 0.3f, 0.03f - lift * 0.35f, 0.0f};
    cam.fov_deg = 34.0f;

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
    gpu_->set_flags(0.65f, 0.6f);
    gpu_->set_exposure(1.0f);
    gpu_->set_fade(ease); /* boot fade-in covers the UI too */

    const float yaw =
        0.30f + (float)(t_ * 0.22) + focus_smooth_ * 0.35f + yaw_offset_ + 0.22f * slide;
    const float bob = std::sin((float)t_ * 0.9) * 0.006f;

    /* Two exhibit layouts share this scene:
     *   hall   -- the cartridge on its own, as in the original app
     *   detail -- the printed case, left of the data column
     * `open_amount` is 0 in the hall and 1 on the detail page. */
    const bool detail = open_amount > 0.5f;

    const float box_scale = 1.0f; /* the detail view scales the whole display */
    const float box_x = 0.0f;
    const float box_y = floor_y + box_h_ * 0.5f * box_scale + bob;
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
    const bool want_box = exhibit_mode_ != 0;
    const bool want_cart = exhibit_mode_ != 2;
    const bool both = exhibit_mode_ == 1; /* case + cartridge leaning together */
    const float cart_scale = both ? 0.62f : 0.90f;
    Mat4 cart_model;
    if (both) {
        /* The cartridge leans on the case, so it rides the case's transform and
         * turns with it instead of pivoting on its own. */
        /* Tilt and depth are chosen so the cartridge's top-back corner clears
         * the case face (front at +kBoxD/2) instead of poking through it. */
        const Mat4 cart_local = Mat4::translate({0.40f, -box_h_ * 0.5f + 0.28f + bob, 0.215f}) *
                                Mat4::rotate_x(-0.14f) *
                                Mat4::scale({cart_scale, cart_scale, cart_scale}) *
                                Mat4::translate({0.0f, -0.0245f, -0.0277f});
        cart_model = box_model * cart_local;
    } else {
        const Vec3 cart_pos{0.26f, floor_y + 0.897f * cart_scale * 0.5f + bob, 0.10f};
        cart_model = cart_matrix(cart_pos, cart_scale, yaw * 1.15f, -0.06f);
    }

    auto W = [&](const Mat4& m) { return stage_xf * m; };

    /* --- pass 1: opaque geometry ------------------------------------- */
    {
        GpuMaterial m;
        m.albedo = color_from_hex(0x14122A);
        m.roughness = 1.0f;
        gpu_->draw(backplane_,
                   Mat4::translate({0.0f, 1.2f, -6.0f}) * Mat4::rotate_x(-1.5707964f), m);
        triangles_ += backplane_.vertex_count / 3;
    }

    /* Box body: dark card stock behind the printed faces. */
    if (want_box && box_body_.index_count > 0) {
        GpuMaterial m;
        m.albedo = color_from_hex(0x2E2A4A);
        m.roughness = 0.70f;
        gpu_->draw(box_body_, W(box_model), m);
        triangles_ += box_body_.vertex_count / 3;
    }

    /* Printed faces: art is taken from the texture, key light modulates it. */
    if (want_box) {
        GpuMaterial m;
        m.albedo = Color3{1.0f, 1.0f, 1.0f};
        m.roughness = 0.45f;
        m.unlit = true;

        const float hz = kBoxD * 0.5f + kFaceLift;
        const float hx = box_w_ * 0.5f + kFaceLift;

        if (front_tex_.valid()) {
            m.texture = front_tex_;
            gpu_->draw(box_front_, W(box_model * Mat4::translate({0.0f, 0.0f, hz})), m);
            triangles_ += box_front_.vertex_count / 3;
        }
        if (back_tex_.valid()) {
            m.texture = back_tex_;
            gpu_->draw(box_back_,
                       W(box_model * Mat4::translate({0.0f, 0.0f, -hz}) *
                         Mat4::rotate_y(3.1415927f)),
                       m);
            triangles_ += box_back_.vertex_count / 3;
        }
        if (spine_tex_.valid()) {
            m.texture = spine_tex_;
            gpu_->draw(box_spine_,
                       W(box_model * Mat4::translate({-hx, 0.0f, 0.0f}) *
                         Mat4::rotate_y(-1.5707964f) * Mat4::rotate_z(1.5707964f)),
                       m);
            triangles_ += box_spine_.vertex_count / 3;
        }
    }

    /* Hall exhibit: the cartridge shell, its sticker and the screw. */
    if (want_cart && cart_shell_.index_count > 0) {
        {
            GpuMaterial m;
            const Color3 shell = color_from_hex(theme_.shell);
            m.albedo = Color3{shell.r * 0.55f, shell.g * 0.55f, shell.b * 0.55f};
            m.roughness = 0.55f;
            gpu_->draw(cart_shell_, W(cart_model), m);
            triangles_ += cart_shell_.vertex_count / 3;
        }
        {
            GpuMaterial l;
            l.albedo = Color3{0.92f, 0.92f, 0.92f};
            l.unlit = true;
            l.roughness = 0.5f;
            l.texture = label_tex_;
            gpu_->draw(cart_label_, W(cart_model), l);
            triangles_ += cart_label_.vertex_count / 3;
        }
        {
            GpuMaterial s;
            s.albedo = Color3{0.48f, 0.45f, 0.37f};
            s.roughness = 0.38f;
            gpu_->draw(cart_screw_, W(cart_model), s);
            triangles_ += cart_screw_.vertex_count / 3;
        }
    }

    /* Pedestal. */
    {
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
     * catches the spot instead of fading into the backdrop. */
    if (rim_ring_.index_count > 0) {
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
        pool.albedo = Color3{1.0f, 0.94f, 0.82f};
        pool.unlit = true;
        pool.additive = true;
        pool.texture = glow_tex_;
        pool.opacity = 0.70f;
        gpu_->draw(shadow_quad_,
                   W(Mat4::translate({0.0f, floor_y + 0.010f, 0.02f}) *
                     Mat4::rotate_x(-1.5707964f) * Mat4::scale({1.95f, 1.75f, 1.0f})),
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
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({cart_ground.x, floor_y + 0.003f, cart_ground.z}) *
                         flat * Mat4::scale({cart_shadow_scale, 0.46f, 1.0f})),
                       sm);
            triangles_ += shadow_quad_.vertex_count / 3;
        }

        if (want_box) {
            /* Fainter pool under the case; it follows the case's x offset. */
            sm.opacity = 0.20f;
            gpu_->draw(shadow_quad_,
                       W(Mat4::translate({box_x, floor_y + 0.005f, 0.05f}) * flat *
                         Mat4::scale({1.05f, 0.62f, 1.0f})),
                       sm);
            triangles_ += shadow_quad_.vertex_count / 3;
        }
    }

    /* Console lying on the pedestal, screen up, behind the exhibit. */
    if (show_console_ && exhibit_mode_ != 1 && console_body_.index_count > 0) {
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
    for (int i = 0; i < 2; ++i) {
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
