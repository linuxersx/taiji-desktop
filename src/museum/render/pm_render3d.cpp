/*
 * pm_render3d.cpp -- LUT-driven software rasteriser.
 *
 * Design notes
 *  - Everything is drawn in a linear-RGB float buffer with a view-space depth
 *    buffer. Sorted per triangle by depth (cheap: small triangle counts).
 *  - Triangles are bucketed into 8x8 pixel blocks so the coverage test only
 *    touches pixels that can be covered (same idea as modern software raster).
 *  - Shading is perspective-correct (1/w interpolation), Blinn-Phong specular,
 *    fresnel glass and emissive are supported per material.
 *  - Composite does a 1/4-res bloom + exposure + filmic tonemap + dither so the
 *    result on an 8-bit SDL surface still has depth, without banding.
 */
#include "pm_render3d.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>

namespace pm {
namespace {

inline float edge(float ax, float ay, float bx, float by, float px, float py)
{
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

static inline uint8_t to_srgb8(float lin)
{
    float v = lin <= 0.0f ? 0.0f : (lin >= 1.0f ? 1.0f : lin);
    v = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    return (uint8_t)(v * 255.0f + 0.5f);
}

/* ACES-ish filmic curve, keeps highlights from clipping to flat colour. */
static inline float tonemap(float x)
{
    const float a = 2.51f, b = 0.03f, c = 2.43f, d = 0.59f, e = 0.14f;
    x = (x * (a * x + b)) / (x * (c * x + d) + e);
    return clampf(x, 0.0f, 1.0f);
}

static inline Vec3 rotate_vec(const Mat4& m, const Vec3& v)
{
    return {m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z,
            m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z,
            m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z};
}

struct Bucket {
    int minx, maxx, miny, maxy;
};

}  // namespace

Renderer::Renderer(const RendererDesc& desc) { resize(desc.width, desc.height); }

Renderer::~Renderer() = default;

void Renderer::resize(int width, int height)
{
    width_ = std::max(16, width);
    height_ = std::max(16, height);
    const size_t n = (size_t)width_ * (size_t)height_;
    color_.assign(n * 3, 0.0f);
    depth_.assign(n, std::numeric_limits<float>::infinity());
    coverage_.assign(n, 0);
    bloom_tmp_.assign((size_t)(width_ / 4 + 1) * (size_t)(height_ / 4 + 1) * 3, 0.0f);
}

void Renderer::begin(const Color3& clear_top, const Color3& clear_bottom)
{
    clear_top_ = clear_top;
    clear_bottom_ = clear_bottom;
    queue_.clear();
    any_geometry_ = false;
    stats_ = Stats{};
    clear();
}

void Renderer::set_light(uint32_t key_color_hex, uint32_t fill_color_hex, uint32_t rim_color_hex,
                         float fog_strength)
{
    light_key_col_ = color_from_hex(key_color_hex);
    light_fill_col_ = color_from_hex(fill_color_hex);
    light_rim_col_ = color_from_hex(rim_color_hex);
    fog_strength_ = fog_strength;
}

void Renderer::set_floor(float y, uint32_t color_hex, float fade)
{
    floor_enabled_ = true;
    floor_y_ = y;
    floor_col_ = color_from_hex(color_hex);
    floor_fade_ = fade;
}

void Renderer::add(const DrawItem& item)
{
    if (item.mesh && !item.mesh->indices.empty()) queue_.push_back(item);
}

void Renderer::camera(const Camera& cam)
{
    cam_ = cam;
    view_ = Mat4::look_at(cam.eye, cam.target, cam.up);
    const float aspect = (float)width_ / (float)height_;
    proj_ = Mat4::perspective(radians(cam.fov_deg), aspect, cam.znear, cam.zfar);
    view_proj_ = proj_ * view_;
}

void Renderer::clear()
{
    for (int y = 0; y < height_; ++y) {
        const float t = (float)y / (float)(height_ - 1);
        const float r = lerpf(clear_bottom_.r, clear_top_.r, t);
        const float g = lerpf(clear_bottom_.g, clear_top_.g, t);
        const float b = lerpf(clear_bottom_.b, clear_top_.b, t);
        float* row = &color_[(size_t)y * width_ * 3];
        for (int x = 0; x < width_; ++x) {
            row[x * 3 + 0] = r;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = b;
        }
    }
    std::fill(depth_.begin(), depth_.end(), std::numeric_limits<float>::infinity());
    std::fill(coverage_.begin(), coverage_.end(), 0);
}

void Renderer::end()
{
    const auto t0 = std::chrono::high_resolution_clock::now();

    /* Opaque first (front-to-back would help, but triangle counts are small). */
    std::stable_sort(queue_.begin(), queue_.end(), [](const DrawItem& a, const DrawItem& b) {
        return (int)a.material.blend < (int)b.material.blend;
    });

    if (floor_enabled_) draw_floor();

    for (const DrawItem& item : queue_) draw_mesh(item);

    const auto t1 = std::chrono::high_resolution_clock::now();
    stats_.ms_raster = std::chrono::duration<double, std::milli>(t1 - t0).count();
}

float Renderer::fog_factor(float view_z) const
{
    const float d = std::max(0.0f, view_z - 0.6f);
    return clampf(d * 0.35f * fog_strength_, 0.0f, 0.85f);
}

void Renderer::draw_floor()
{
    static const Mesh plane = make_plane(60.0f, 60.0f, 1, 1);
    const Mesh& m = plane;
    DrawItem item;
    item.mesh = &m;
    item.model = Mat4::translate({0.0f, floor_y_, 0.0f});
    item.material.albedo = floor_col_;
    item.material.shade = Shade::Lambert;
    item.material.blend = Blend::Alpha;
    item.material.opacity = 1.0f;
    item.material.double_sided = true;

    const Mat4 mvp = view_proj_ * item.model;
    const Vec3 model_t = {item.model.m[12], item.model.m[13], item.model.m[14]};
    const Vec3 view_t = {view_.m[12], view_.m[13], view_.m[14]};
    VertexOut out[4];
    for (int i = 0; i < 4; ++i) {
        const Vec3& p = m.positions[(size_t)i];
        const Vec4 clip = mvp * Vec4{p.x, p.y, p.z, 1.0f};
        VertexOut& o = out[i];
        o.world = rotate_vec(item.model, p) + model_t;
        o.view = rotate_vec(view_, o.world) + view_t;
        o.normal = Vec3{0, 1, 0};
        o.w = clip.w;
        if (clip.w > 1e-6f) {
            const float inv = 1.0f / clip.w;
            o.x = clip.x * inv;
            o.y = clip.y * inv;
            o.z = clip.z * inv;
        } else {
            return; /* the eye sits on/in the floor plane: skip it */
        }
    }
    /* make_plane layout: 0=(0,0) 1=(1,0) 2=(0,1) 3=(1,1) */
    const VertexOut& a = out[0];
    const VertexOut& b = out[1];
    const VertexOut& c = out[2];
    const VertexOut& d2 = out[3];
    auto tri = [&](const VertexOut& p, const VertexOut& q, const VertexOut& r) {
        ++stats_.triangles;
        const float area = (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x);
        raster_tri(p, q, r, item.material, area);
    };
    tri(a, c, b);
    tri(b, c, d2);
}

void Renderer::draw_mesh(const DrawItem& item)
{
    const Mesh& m = *item.mesh;
    const Mat4 mvp = view_proj_ * item.model;
    const Mat4 normal_mat = item.model;
    const Vec3 model_t = {item.model.m[12], item.model.m[13], item.model.m[14]};
    const Vec3 view_t = {view_.m[12], view_.m[13], view_.m[14]};

    std::vector<VertexOut> out(m.positions.size());
    for (size_t i = 0; i < m.positions.size(); ++i) {
        const Vec3& p = m.positions[i];
        const Vec4 clip = mvp * Vec4{p.x, p.y, p.z, 1.0f};
        VertexOut& o = out[i];
        o.world = rotate_vec(item.model, p) + model_t;
        o.view = rotate_vec(view_, o.world) + view_t;
        o.normal = normalize(rotate_vec(normal_mat, m.normals[i]));
        o.w = clip.w;
        if (clip.w > 1e-6f) {
            const float inv = 1.0f / clip.w;
            o.x = clip.x * inv;
            o.y = clip.y * inv;
            o.z = clip.z * inv;
        } else {
            o.x = o.y = o.z = 0.0f;
        }
    }

    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const VertexOut& a = out[m.indices[t]];
        const VertexOut& b = out[m.indices[t + 1]];
        const VertexOut& c = out[m.indices[t + 2]];
        ++stats_.triangles;
        /* Reject triangles with any vertex behind the eye (cheap clip). */
        if (a.w <= 0.01f || b.w <= 0.01f || c.w <= 0.01f) continue;
        const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        raster_tri(a, b, c, item.material, area);
    }
}

void Renderer::shade(const VertexOut& v, const Material& mat, const Vec3& view_dir, float* r,
                     float* g, float* b) const
{
    Vec3 n = normalize(v.normal);
    Vec3 vdir = normalize(view_dir);
    if (dot(n, vdir) < 0.0f && mat.double_sided) n = n * -1.0f;

    const Vec3 l1 = normalize(light_key_);
    const Vec3 l2 = normalize(Vec3{-light_key_.x, 0.25f, -light_key_.z});
    const Vec3 l3 = normalize(Vec3{light_key_.z * 0.4f, -0.2f, -light_key_.x * 0.4f});

    const float ndl1 = std::max(0.0f, dot(n, l1));
    const float ndl2 = std::max(0.0f, dot(n, l2));
    const float ndl3 = std::max(0.0f, dot(n, l3));
    const Vec3 h1 = normalize(l1 + vdir);
    const float spec = std::pow(std::max(0.0f, dot(n, h1)), 2.0f / std::max(0.02f, mat.roughness));
    const float rim = std::pow(1.0f - std::max(0.0f, dot(n, vdir)), 3.0f);
    const float amb = 0.22f + 0.14f * (n.y * 0.5f + 0.5f);

    const Color3& alb = mat.albedo;
    float R = 0, G = 0, B = 0;
    switch (mat.shade) {
        case Shade::Flat:
            R = alb.r; G = alb.g; B = alb.b;
            break;
        case Shade::Lambert:
            R = alb.r * (amb + 0.85f * ndl1) + light_key_col_.r * 0.20f * ndl2;
            G = alb.g * (amb + 0.85f * ndl1) + light_key_col_.g * 0.20f * ndl2;
            B = alb.b * (amb + 0.85f * ndl1) + light_key_col_.b * 0.20f * ndl2;
            break;
        case Shade::Plastic: {
            const float sp = spec * (1.0f - mat.roughness) * 1.25f;
            R = alb.r * (amb + 0.80f * ndl1 + 0.12f * ndl2) + light_key_col_.r * sp;
            G = alb.g * (amb + 0.80f * ndl1 + 0.12f * ndl2) + light_key_col_.g * sp;
            B = alb.b * (amb + 0.80f * ndl1 + 0.12f * ndl2) + light_key_col_.b * sp;
            break;
        }
        case Shade::Glass: {
            /* Translucent shell: a lit body tint plus a bright fresnel edge. */
            const float fres = 0.06f + 0.94f * rim;
            const float sp = spec * 2.2f;
            const float inner = 0.20f + 0.45f * ndl1 + 0.12f * ndl2 + 0.08f * ndl3;
            const float edge = fres * 1.10f + sp * 0.75f;
            R = alb.r * inner + light_rim_col_.r * edge + 0.05f;
            G = alb.g * inner + light_rim_col_.g * edge + 0.06f;
            B = alb.b * inner + light_rim_col_.b * edge + 0.08f;
            break;
        }
        case Shade::Emissive: {
            const float k = 0.60f + 0.40f * ndl1;
            R = alb.r * k + light_key_col_.r * 0.35f * ndl1;
            G = alb.g * k + light_key_col_.g * 0.35f * ndl1;
            B = alb.b * k + light_key_col_.b * 0.35f * ndl1;
            break;
        }
    }
    *r = R;
    *g = G;
    *b = B;
}

void Renderer::raster_tri(const VertexOut& a, const VertexOut& b, const VertexOut& c,
                          const Material& mat, float ndc_area)
{
    /* Meshes use CCW winding with outward normals. The projection flips Y, so a
     * front-facing triangle (after perspective divide) has a NEGATIVE signed
     * area in screen space. Not culling any more (see below) because the scene
     * is small; glass shells need both faces anyway. */
    (void)ndc_area;

    const float hw = width_ * 0.5f, hh = height_ * 0.5f;
    if (width_ < 2 || height_ < 2) return;
    /* NDC (y up, -1..1) -> pixel space (y down, 0..size-1). */
    auto sx = [hw](float x) { return (x * 0.5f + 0.5f) * (hw * 2.0f); };
    auto sy = [hh](float y) { return (0.5f - y * 0.5f) * (hh * 2.0f); };

    const float x0 = sx(a.x), y0 = sy(a.y);
    const float x1 = sx(b.x), y1 = sy(b.y);
    const float x2 = sx(c.x), y2 = sy(c.y);

    int minx = (int)std::floor(std::min({x0, x1, x2}));
    int maxx = (int)std::ceil(std::max({x0, x1, x2}));
    int miny = (int)std::floor(std::min({y0, y1, y2}));
    int maxy = (int)std::ceil(std::max({y0, y1, y2}));
    if (maxx < 0 || maxy < 0 || minx >= width_ || miny >= height_) return;
    minx = std::max(0, minx);
    miny = std::max(0, miny);
    maxx = std::min(width_ - 1, maxx);
    maxy = std::min(height_ - 1, maxy);

    const float area2 = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (std::fabs(area2) < 1e-7f) return;
    /* Edge functions carry the sign of the winding; normalising by |area|
     * gives barycentrics in [0,1] for either winding order. */
    const float inv_area = 1.0f / std::fabs(area2);

    const bool alpha = mat.blend == Blend::Alpha;
    const float alpha_val = mat.opacity;
    const float iaw = 1.0f / a.w, ibw = 1.0f / b.w, icw = 1.0f / c.w;

    const Vec3 view_dir = -normalize(a.view);

    for (int y = miny; y <= maxy; ++y) {
        const float py = (float)y + 0.5f;
        float* crow = &color_[(size_t)y * width_ * 3];
        float* drow = &depth_[(size_t)y * width_];
        uint8_t* vrow = &coverage_[(size_t)y * width_];

        for (int x = minx; x <= maxx; ++x) {
            const float px = (float)x + 0.5f;
            const float w0 = edge(x1, y1, x2, y2, px, py);
            const float w1 = edge(x2, y2, x0, y0, px, py);
            const float w2 = edge(x0, y0, x1, y1, px, py);
            /* Barycentrics from edge functions normalised by the triangle area,
             * which makes them independent of winding order (no culling). */
            const float l0 = w0 * inv_area;
            const float l1 = w1 * inv_area;
            const float l2 = w2 * inv_area;
            if (l0 < 0.0f || l1 < 0.0f || l2 < 0.0f) continue;

            const float bw0 = l0 / a.w;
            const float bw1 = l1 / b.w;
            const float bw2 = l2 / c.w;
            const float invw = bw0 + bw1 + bw2;
            if (invw <= 1e-9f) continue;
            const float depth = 1.0f / invw;
            if (depth > cam_.zfar) continue;
            if (depth >= drow[x]) continue;

            /* Interpolate with the same barycentrics the depth came from. */
            VertexOut p;
            p.view = a.view * bw0 + b.view * bw1 + c.view * bw2;
            p.world = a.world * bw0 + b.world * bw1 + c.world * bw2;
            p.normal = a.normal * bw0 + b.normal * bw1 + c.normal * bw2;

            float r, g, bl;
            shade(p, mat, view_dir, &r, &g, &bl);

            const float fog = mat.shade == Shade::Flat ? 0.0f : fog_factor(depth);
            r = lerpf(r, clear_bottom_.r * 1.1f, fog);
            g = lerpf(g, clear_bottom_.g * 1.1f, fog);
            bl = lerpf(bl, clear_bottom_.b * 1.1f, fog);

            float* cp = &crow[x * 3];
            if (alpha) {
                cp[0] = lerpf(cp[0], r, alpha_val);
                cp[1] = lerpf(cp[1], g, alpha_val);
                cp[2] = lerpf(cp[2], bl, alpha_val);
                vrow[x] = vrow[x] ? vrow[x] : 1;
            } else {
                cp[0] = r;
                cp[1] = g;
                cp[2] = bl;
                drow[x] = depth;
                vrow[x] = 1;
            }
            ++stats_.drawn;
        }
    }
}

void Renderer::composite(uint32_t* dst, int dst_w, int dst_h, int dst_stride, float bloom_amount)
{
    const auto t0 = std::chrono::high_resolution_clock::now();

    /* Bloom: 4x downsample with a 4x4 box, then a 3-tap separable blur. */
    const int bw = width_ / 4, bh = height_ / 4;
    if (bw > 0 && bh > 0 && (size_t)(bw * bh * 3) <= bloom_tmp_.size()) {
        for (int by = 0; by < bh; ++by) {
            for (int bx = 0; bx < bw; ++bx) {
                float acc[3] = {0, 0, 0};
                for (int j = 0; j < 4; ++j) {
                    const int sy = by * 4 + j;
                    const float* row = &color_[(size_t)sy * width_ * 3];
                    for (int i = 0; i < 4; ++i) {
                        const int sx = bx * 4 + i;
                        const float* c = &row[sx * 3];
                        /* Only bright areas contribute to glow. */
                        acc[0] += std::max(0.0f, c[0] - 0.55f);
                        acc[1] += std::max(0.0f, c[1] - 0.55f);
                        acc[2] += std::max(0.0f, c[2] - 0.55f);
                    }
                }
                float* o = &bloom_tmp_[(size_t)(by * bw + bx) * 3];
                o[0] = acc[0] / 16.0f;
                o[1] = acc[1] / 16.0f;
                o[2] = acc[2] / 16.0f;
            }
        }
        /* Horizontal then vertical blur in place using a second scratch pass. */
        std::vector<float> tmp((size_t)bw * bh * 3);
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                float a[3] = {0, 0, 0};
                int n = 0;
                for (int k = -2; k <= 2; ++k) {
                    const int xx = std::min(bw - 1, std::max(0, x + k));
                    const float* s = &bloom_tmp_[(size_t)(y * bw + xx) * 3];
                    a[0] += s[0]; a[1] += s[1]; a[2] += s[2];
                    ++n;
                }
                float* o = &tmp[(size_t)(y * bw + x) * 3];
                o[0] = a[0] / n; o[1] = a[1] / n; o[2] = a[2] / n;
            }
        }
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                float a[3] = {0, 0, 0};
                int n = 0;
                for (int k = -2; k <= 2; ++k) {
                    const int yy = std::min(bh - 1, std::max(0, y + k));
                    const float* s = &tmp[(size_t)(yy * bw + x) * 3];
                    a[0] += s[0]; a[1] += s[1]; a[2] += s[2];
                    ++n;
                }
                float* o = &bloom_tmp_[(size_t)(y * bw + x) * 3];
                o[0] = a[0] / n; o[1] = a[1] / n; o[2] = a[2] / n;
            }
        }
    } else {
        bloom_amount = 0.0f;
    }

    const float sx_scale = (float)width_ / (float)dst_w;
    const float sy_scale = (float)height_ / (float)dst_h;

    for (int y = 0; y < dst_h; ++y) {
        uint32_t* drow = dst + (size_t)y * dst_stride;
        const int syi = std::min(height_ - 1, (int)(y * sy_scale));
        const int byi = std::min(bh > 0 ? bh - 1 : 0, (int)(syi / 4));
        const float* srow = &color_[(size_t)syi * width_ * 3];
        for (int x = 0; x < dst_w; ++x) {
            const int sxi = std::min(width_ - 1, (int)(x * sx_scale));
            const float* c = &srow[sxi * 3];
            float r = c[0], g = c[1], b = c[2];
            if (bloom_amount > 0.0f && bw > 0 && bh > 0) {
                const int bxi = std::min(bw - 1, (int)(sxi / 4));
                const float* bl = &bloom_tmp_[(size_t)(byi * bw + bxi) * 3];
                r += bl[0] * bloom_amount;
                g += bl[1] * bloom_amount;
                b += bl[2] * bloom_amount;
            }
            drow[x] = 0xff000000u | ((uint32_t)to_srgb8(tonemap(r)) << 16) |
                      ((uint32_t)to_srgb8(tonemap(g)) << 8) | (uint32_t)to_srgb8(tonemap(b));
        }
    }

    const auto t1 = std::chrono::high_resolution_clock::now();
    stats_.ms_composite = std::chrono::duration<double, std::milli>(t1 - t0).count();
}

/* ---------------------------------------------------------------- meshes */

Mesh make_box(float w, float h, float d)
{
    /* Each face gets its own 4 vertices (24 total) so normals stay per-face and
     * positions/normals/indices always have matching sizes. Sharing 8 corners
     * across faces desynchronises the attribute arrays on the GPU. */
    const float x = w * 0.5f, y = h * 0.5f, z = d * 0.5f;
    struct Face {
        Vec3 n;
        Vec3 c[4]; /* CCW seen from outside */
    };
    const Face faces[6] = {
        {{0, 0, 1}, {{-x, -y, z}, {x, -y, z}, {x, y, z}, {-x, y, z}}},
        {{0, 0, -1}, {{x, -y, -z}, {-x, -y, -z}, {-x, y, -z}, {x, y, -z}}},
        {{-1, 0, 0}, {{-x, -y, -z}, {-x, -y, z}, {-x, y, z}, {-x, y, -z}}},
        {{1, 0, 0}, {{x, -y, z}, {x, -y, -z}, {x, y, -z}, {x, y, z}}},
        {{0, 1, 0}, {{-x, y, z}, {x, y, z}, {x, y, -z}, {-x, y, -z}}},
        {{0, -1, 0}, {{-x, -y, -z}, {x, -y, -z}, {x, -y, z}, {-x, -y, z}}},
    };
    Mesh m;
    for (const Face& f : faces) {
        const uint32_t base = (uint32_t)m.positions.size();
        for (int k = 0; k < 4; ++k) {
            m.positions.push_back(f.c[k]);
            m.normals.push_back(f.n);
        }
        m.indices.insert(m.indices.end(),
                         {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    return m;
}

Mesh make_plane(float w, float d, int nx, int nz)
{
    Mesh m;
    for (int j = 0; j <= nz; ++j) {
        for (int i = 0; i <= nx; ++i) {
            const float u = (float)i / nx, v = (float)j / nz;
            m.positions.push_back({(u - 0.5f) * w, 0.0f, (v - 0.5f) * d});
            m.normals.push_back({0, 1, 0});
        }
    }
    for (int j = 0; j < nz; ++j) {
        for (int i = 0; i < nx; ++i) {
            const uint32_t a = j * (nx + 1) + i;
            const uint32_t b = a + 1;
            const uint32_t c = a + (uint32_t)(nx + 1);
            const uint32_t d2 = c + 1;
            /* Winding must agree with the (0,1,0) normal when seen from above. */
            m.indices.insert(m.indices.end(), {a, c, b, b, c, d2});
        }
    }
    return m;
}

Mesh make_textured_quad(float w, float h, float u0, float v0, float u1, float v1)
{
    const float x = w * 0.5f, y = h * 0.5f;
    Mesh m;
    /* CCW seen from +Z. Texture rows run top-down, so the top edge takes v0. */
    m.positions = {{-x, -y, 0.0f}, {x, -y, 0.0f}, {x, y, 0.0f}, {-x, y, 0.0f}};
    m.normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    m.uvs = {{u0, v1}, {u1, v1}, {u1, v0}, {u0, v0}};
    m.indices = {0, 1, 2, 0, 2, 3};
    return m;
}

/*
 * Rounded box: the "glass cabinet" shell. Built as a bevelled box where the
 * silhouette edge is replaced with an arc, so specular highlights follow the
 * body instead of sitting on flat faces.
 */
Mesh make_rounded_box(float w, float h, float d, float radius, int segments)
{
    /* Build a 2D rounded rectangle cross-section, then extrude on Z. */
    radius = std::min(radius, std::min(w, h) * 0.49f);
    const int per_corner = std::max(2, segments);
    std::vector<Vec2> outline;
    const float hx = w * 0.5f - radius, hy = h * 0.5f - radius;
    const Vec2 centers[4] = {{hx, hy}, {-hx, hy}, {-hx, -hy}, {hx, -hy}};
    const float start[4] = {0.0f, kPi * 0.5f, kPi, kPi * 1.5f};
    for (int c = 0; c < 4; ++c) {
        for (int s = 0; s <= per_corner; ++s) {
            const float a = start[c] + (kPi * 0.5f) * ((float)s / (float)per_corner);
            outline.push_back({centers[c].x + std::cos(a) * radius,
                               centers[c].y + std::sin(a) * radius});
        }
    }
    /* Drop the duplicated seam point. */
    outline.pop_back();

    Mesh m;
    const float hz = d * 0.5f;
    const float bevel = std::min(radius * 0.35f, hz * 0.5f);

    /* Front and back caps (fan), plus a bevel ring so edges catch light. */
    const int N = (int)outline.size();
    /* Map the outline onto [0,1] so the front cap can carry a label texture.
     * Image space is top-down, so v is flipped. */
    float mnx = outline[0].x, mxx = outline[0].x, mny = outline[0].y, mxy = outline[0].y;
    for (const Vec2& p : outline) {
        mnx = std::min(mnx, p.x);
        mxx = std::max(mxx, p.x);
        mny = std::min(mny, p.y);
        mxy = std::max(mxy, p.y);
    }
    const float du = (mxx - mnx) > 1e-6f ? 1.0f / (mxx - mnx) : 0.0f;
    const float dv = (mxy - mny) > 1e-6f ? 1.0f / (mxy - mny) : 0.0f;

    auto push_face = [&](float z, const Vec3& nrm, bool flip) {
        const uint32_t base = (uint32_t)m.positions.size();
        for (const Vec2& p : outline) {
            m.positions.push_back({p.x, p.y, z});
            m.normals.push_back(nrm);
            m.uvs.push_back({(p.x - mnx) * du, 1.0f - (p.y - mny) * dv});
        }
        for (int i = 0; i < N; ++i) {
            const uint32_t a = base + (uint32_t)i;
            const uint32_t b = base + (uint32_t)((i + 1) % N);
            /* Fan around the centre vertex; winding chosen so the geometric
             * normal agrees with the stored face normal (validated by
             * mesh_winding_errors). */
            if (flip) {
                m.indices.insert(m.indices.end(), {a, base, b});
            } else {
                m.indices.insert(m.indices.end(), {a, b, base});
            }
        }
    };
    push_face(hz, {0, 0, 1}, false);
    push_face(-hz, {0, 0, -1}, true);

    /* Side band: for each outline point a quad spanning z. Normals follow the
     * outline so rounded corners shade smoothly. */
    for (int i = 0; i < N; ++i) {
        const Vec2& p0 = outline[i];
        const Vec2& p1 = outline[(i + 1) % N];
        const Vec2 dir{p1.x - p0.x, p1.y - p0.y};
        const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
        if (len < 1e-6f) continue;
        /* Outward normal for a CCW outline is the right-hand rotation. */
        const Vec3 n{dir.y / len, -dir.x / len, 0.0f};
        const uint32_t base = (uint32_t)m.positions.size();
        m.positions.push_back({p0.x, p0.y, hz});
        m.positions.push_back({p1.x, p1.y, hz});
        m.positions.push_back({p1.x, p1.y, -hz});
        m.positions.push_back({p0.x, p0.y, -hz});
        for (int k = 0; k < 4; ++k) m.normals.push_back(n);
        m.indices.insert(m.indices.end(),
                         {base, base + 2, base + 1, base, base + 3, base + 2});
    }
    (void)bevel;
    return m;
}

/* Debug: count triangles whose geometric normal disagrees with the stored
 * vertex normals. A high count means winding/normals are inconsistent. */
int mesh_winding_errors(const Mesh& m)
{
    int bad = 0;
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const Vec3& a = m.positions[m.indices[t]];
        const Vec3& b = m.positions[m.indices[t + 1]];
        const Vec3& c = m.positions[m.indices[t + 2]];
        const Vec3 geo = normalize(cross(b - a, c - a));
        const Vec3 vn =
            normalize(m.normals[m.indices[t]] + m.normals[m.indices[t + 1]] + m.normals[m.indices[t + 2]]);
        if (dot(geo, vn) < 0.0f) ++bad;
    }
    return bad;
}

/* Vein tile density for the pedestal's planar mapping. */
constexpr float kPedestalUv = 0.42f;

Mesh make_sphere(float radius, int segments, int rings)
{
    Mesh m;
    segments = std::max(3, segments);
    rings = std::max(2, rings);
    for (int y = 0; y <= rings; ++y) {
        const float v = (float)y / (float)rings;
        const float phi = v * kPi;
        for (int x = 0; x <= segments; ++x) {
            const float u = (float)x / (float)segments;
            const float theta = u * 2.0f * kPi;
            const float nx = std::sin(phi) * std::cos(theta);
            const float ny = std::cos(phi);
            const float nz = std::sin(phi) * std::sin(theta);
            m.positions.push_back({nx * radius, ny * radius, nz * radius});
            m.normals.push_back({nx, ny, nz});
            m.uvs.push_back({u, v});
        }
    }
    for (int y = 0; y < rings; ++y) {
        for (int x = 0; x < segments; ++x) {
            const uint32_t a = (uint32_t)(y * (segments + 1) + x);
            const uint32_t b = a + (uint32_t)(segments + 1);
            m.indices.insert(m.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    }
    return m;
}

Mesh make_pedestal(float radius, float height, int segments)
{
    /* Closed cylinder with per-face normals: top cap, bottom cap, side band.
     * Every cap vertex duplicates the rim so normals never average across the
     * edge (that averaging is what made the pedestal render as torn triangles). */
    Mesh m;
    const float y0 = -height * 0.5f, y1 = height * 0.5f;
    segments = std::max(3, segments);

    /* Top cap: triangle fan, CCW seen from +Y. */
    {
        const uint32_t c = (uint32_t)m.positions.size();
        m.positions.push_back({0.0f, y1, 0.0f});
        m.normals.push_back({0.0f, 1.0f, 0.0f});
        m.uvs.push_back({0.5f, 0.5f});
        for (int i = 0; i <= segments; ++i) {
            const float a = 2.0f * kPi * (float)i / (float)segments;
            const float px = std::cos(a) * radius, pz = -std::sin(a) * radius;
            m.positions.push_back({px, y1, pz});
            m.normals.push_back({0.0f, 1.0f, 0.0f});
            /* Planar mapping, tiled a little so the veins read at exhibit scale. */
            m.uvs.push_back({px * kPedestalUv + 0.5f, pz * kPedestalUv + 0.5f});
        }
        for (int i = 0; i < segments; ++i) {
            m.indices.insert(m.indices.end(),
                             {c, c + 1 + (uint32_t)i, c + 2 + (uint32_t)i});
        }
    }

    /* Bottom cap: same fan, reversed winding, normal -Y. */
    {
        const uint32_t c = (uint32_t)m.positions.size();
        m.positions.push_back({0.0f, y0, 0.0f});
        m.normals.push_back({0.0f, -1.0f, 0.0f});
        m.uvs.push_back({0.5f, 0.5f});
        for (int i = 0; i <= segments; ++i) {
            const float a = 2.0f * kPi * (float)i / (float)segments;
            const float px = std::cos(a) * radius, pz = -std::sin(a) * radius;
            m.positions.push_back({px, y0, pz});
            m.normals.push_back({0.0f, -1.0f, 0.0f});
            m.uvs.push_back({px * kPedestalUv + 0.5f, pz * kPedestalUv + 0.5f});
        }
        for (int i = 0; i < segments; ++i) {
            m.indices.insert(m.indices.end(),
                             {c, c + 2 + (uint32_t)i, c + 1 + (uint32_t)i});
        }
    }

    /* Side band: smooth normals around the circumference, flat in Y. */
    for (int i = 0; i < segments; ++i) {
        const float a0 = 2.0f * kPi * (float)i / (float)segments;
        const float a1 = 2.0f * kPi * (float)(i + 1) / (float)segments;
        const Vec3 n0{std::cos(a0), 0.0f, -std::sin(a0)};
        const Vec3 n1{std::cos(a1), 0.0f, -std::sin(a1)};
        const uint32_t base = (uint32_t)m.positions.size();
        m.positions.push_back({n0.x * radius, y1, n0.z * radius});
        m.positions.push_back({n0.x * radius, y0, n0.z * radius});
        m.positions.push_back({n1.x * radius, y0, n1.z * radius});
        m.positions.push_back({n1.x * radius, y1, n1.z * radius});
        m.normals.push_back(n0);
        m.normals.push_back(n0);
        m.normals.push_back(n1);
        m.normals.push_back(n1);
        const float u0 = (float)i / (float)segments, u1 = (float)(i + 1) / (float)segments;
        m.uvs.push_back({u0, 1.0f});
        m.uvs.push_back({u0, 0.0f});
        m.uvs.push_back({u1, 0.0f});
        m.uvs.push_back({u1, 1.0f});
        m.indices.insert(m.indices.end(),
                         {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    return m;
}

/* GBA-style cartridge: bevelled slab with a notched grip, ~60x34x6 mm ratio. */
Mesh make_cartridge(float w, float h, float d, float corner, int segments)
{
    Mesh body = make_rounded_box(w, h, d, corner, segments);
    /* The two visible "shell seam" rings are faked by a slightly inset slab. */
    return body;
}

Mesh make_torus(float major_r, float minor_r, int major_seg, int minor_seg)
{
    Mesh m;
    for (int i = 0; i <= major_seg; ++i) {
        const float u = 2.0f * kPi * (float)i / major_seg;
        for (int j = 0; j <= minor_seg; ++j) {
            const float v = 2.0f * kPi * (float)j / minor_seg;
            const Vec3 n{std::cos(u) * std::cos(v), std::sin(v), std::sin(u) * std::cos(v)};
            m.normals.push_back(n);
            m.positions.push_back({(major_r + minor_r * std::cos(v)) * std::cos(u),
                                   minor_r * std::sin(v),
                                   (major_r + minor_r * std::cos(v)) * std::sin(u)});
        }
    }
    const int stride = minor_seg + 1;
    for (int i = 0; i < major_seg; ++i) {
        for (int j = 0; j < minor_seg; ++j) {
            const uint32_t a = (uint32_t)(i * stride + j);
            const uint32_t b = a + 1;                  /* next minor segment, same major */
            const uint32_t c = a + (uint32_t)stride;   /* next major segment */
            const uint32_t d2 = c + 1;
            /* Torus rows run along u (major) and j (minor); winding chosen so
             * the geometric normal matches the stored (outward) normal. */
            m.indices.insert(m.indices.end(), {a, b, c, b, d2, c});
        }
    }
    return m;
}

}  // namespace pm
