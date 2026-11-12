/*
 * pm_render3d.h -- software 3D core for Pocket Museum.
 *
 * The scene is rendered into a linear colour + float depth buffer at a
 * (usually reduced) internal resolution, then bloom is applied and the result
 * is composited onto the SDL framebuffer underneath LVGL. LVGL then draws all
 * crisp 2D UI on top, so text stays perfectly sharp while the exhibit hall
 * gets proper lighting, translucency and glow.
 */
#ifndef PM_RENDER3D_H
#define PM_RENDER3D_H

#include <cstdint>
#include <string>
#include <vector>

#include "pm_math.h"

namespace pm {

enum class Blend : uint8_t {
    Opaque,   /* depth-tested, depth-written */
    Alpha,    /* depth-tested, not written (glass) */
};

enum class Shade : uint8_t {
    Lambert,  /* matte: diffuse only */
    Plastic,  /* glossy: Blinn-Phong specular (cartridge shells) */
    Glass,    /* fresnel rim + translucency (crystal cartridge) */
    Emissive, /* self-lit: screens, LEDs, labels */
    Flat,     /* unlit, no fog shading (backdrop) */
};

struct Mesh {
    std::vector<Vec3> positions;
    std::vector<Vec3> normals;
    std::vector<Vec2> uvs;            /* optional: empty means "no texture coords" */
    std::vector<uint32_t> indices;
};

struct Material {
    Color3 albedo{0.5f, 0.5f, 0.5f};
    Shade shade = Shade::Plastic;
    Blend blend = Blend::Opaque;
    float roughness = 0.35f;
    float opacity = 1.0f;
    bool double_sided = false;
};

struct DrawItem {
    const Mesh* mesh = nullptr;
    Material material;
    Mat4 model = Mat4::identity();
};

struct Camera {
    Vec3 eye{0.0f, 0.0f, 2.4f};
    Vec3 target{0.0f, 0.0f, 0.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    float fov_deg = 38.0f;
    float znear = 0.05f;
    float zfar = 40.0f;
};

struct RendererDesc {
    int width = 960;   /* internal render resolution */
    int height = 540;
    int msaa = 0;      /* reserved */
};

/*
 * Software rasteriser.
 *
 * Threading: rasterise() may be called once per frame from any single thread;
 * the framebuffer is reused between frames (no per-frame allocation once the
 * buffers are warm).
 */
class Renderer {
public:
    explicit Renderer(const RendererDesc& desc);
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void resize(int width, int height);

    int width() const { return width_; }
    int height() const { return height_; }

    /* Frame submission */
    void begin(const Color3& clear_top, const Color3& clear_bottom);
    void set_light(uint32_t key_color_hex, uint32_t fill_color_hex, uint32_t rim_color_hex,
                   float fog_strength);
    void set_floor(float y, uint32_t color_hex, float fade);
    void add(const DrawItem& item);
    void camera(const Camera& cam);
    void end();

    /* Post + composite (writes into an ARGB8888 buffer, row-major, top-down). */
    void composite(uint32_t* dst_argb, int dst_w, int dst_h, int dst_stride_px, float bloom);

    /* Stats from the last frame (dev overlay). */
    struct Stats {
        int triangles = 0;
        int drawn = 0;
        double ms_raster = 0.0;
        double ms_composite = 0.0;
    };
    const Stats& stats() const { return stats_; }

private:
    struct VertexOut {
        Vec3 world;
        Vec3 view;
        Vec3 normal;
        float x = 0, y = 0, z = 0, w = 0;
    };

    void clear();
    void draw_mesh(const DrawItem& item);
    void raster_tri(const VertexOut& a, const VertexOut& b, const VertexOut& c, const Material& mat,
                    float ndc_area);
    void shade(const VertexOut& v, const Material& mat, const Vec3& view_dir, float* r, float* g,
               float* b) const;
    float fog_factor(float view_z) const;
    void draw_floor();

    int width_ = 0;
    int height_ = 0;
    std::vector<float> color_; /* linear RGB, 3 floats/px */
    std::vector<float> depth_; /* view-space distance */
    std::vector<uint8_t> coverage_;
    bool any_geometry_ = false;

    std::vector<DrawItem> queue_;

    Camera cam_{};
    Mat4 view_ = Mat4::identity();
    Mat4 proj_ = Mat4::identity();
    Mat4 view_proj_ = Mat4::identity();

    Color3 clear_top_{};
    Color3 clear_bottom_{};

    Vec3 light_key_{0.6f, 0.9f, 1.0f};
    Color3 light_key_col_{1.0f, 1.0f, 1.0f};
    Color3 light_fill_col_{1.0f, 1.0f, 1.0f};
    Color3 light_rim_col_{1.0f, 1.0f, 1.0f};
    float fog_strength_ = 0.55f;

    bool floor_enabled_ = false;
    float floor_y_ = -1.0f;
    Color3 floor_col_{};
    float floor_fade_ = 0.6f;

    Stats stats_{};
    std::vector<float> bloom_tmp_;
};

/* Procedural mesh builders used by the UI layer. */
Mesh make_rounded_box(float w, float h, float d, float radius, int segments);
Mesh make_box(float w, float h, float d);
Mesh make_plane(float w, float d, int nx, int nz);

/* Single quad in the XY plane facing +Z, with an explicit texture rectangle.
 * (u0,v0) is the UV at the top-left corner, (u1,v1) at the bottom-right, so a
 * sub-rectangle keeps artwork undistorted when a face has another aspect. */
Mesh make_textured_quad(float w, float h, float u0, float v0, float u1, float v1);
Mesh make_pedestal(float radius, float height, int segments);

/* UV sphere: used as a soft additive light body (bloom turns it into a glow). */
Mesh make_sphere(float radius, int segments, int rings);
Mesh make_cartridge(float w, float h, float d, float corner, int segments);
Mesh make_torus(float major_r, float minor_r, int major_seg, int minor_seg);

}  // namespace pm

#endif /* PM_RENDER3D_H */
