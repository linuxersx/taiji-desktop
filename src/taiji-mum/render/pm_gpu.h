/*
 * pm_gpu.h -- GPU scene renderer interface.
 *
 * The 3D exhibit hall is drawn on the GPU: the CPU only uploads the small
 * static meshes once and submits transform + draw calls per frame. Shading
 * (Blinn-Phong, glass fresnel, fog, tonemapping, bloom) runs in shaders, so
 * resolution does not cost CPU time.
 *
 * Two backends share this interface:
 *   pm_gpu_gl.cpp   OpenGL 3.3 core  (macOS + Linux desktop)
 *   pm_gpu_gles.cpp OpenGL ES 3.0    (ARM handhelds; the only GL the consoles expose)
 */
#ifndef PM_GPU_H
#define PM_GPU_H

#include <cstdint>
#include <string>
#include <vector>

#include "pm_math.h"
#include "pm_render3d.h"  /* Mesh, procedural builders */

namespace pm {

enum class GpuApi { Auto, OpenGL33, OpenGLES30, Vulkan12 };

/* One uploaded mesh: interleaved position + normal. */
struct GpuMesh {
    uint32_t vbo = 0;
    uint32_t ibo = 0;   /* element buffer: meshes are indexed, not expanded */
    uint32_t vao = 0;
    int vertex_count = 0;
    int index_count = 0;
};

/* Opaque GPU texture handle (backend specific, 0 = none). */
struct GpuTexture {
    uint32_t id = 0;
    int width = 0;
    int height = 0;
    bool valid() const { return id != 0; }
};

struct GpuMaterial {
    Color3 albedo{0.5f, 0.5f, 0.5f};
    GpuTexture texture{};   /* sampled with tiling UVs when valid */
    Color3 emissive{0.0f, 0.0f, 0.0f};
    float metallic = 0.0f;
    float roughness = 0.35f;
    float opacity = 1.0f;
    bool glass = false;   /* fresnel rim + translucency */
    bool unlit = false;   /* emissive-only (LEDs, labels) */
    bool additive = false; /* src*alpha + dst: light shafts, glows */
    bool vertex_alpha = false; /* use uv.x as a per-vertex alpha (soft beams) */
};

struct GpuLight {
    Vec3 direction{0.4f, 0.8f, 0.5f};   /* towards the light */
    Color3 color{1.0f, 1.0f, 1.0f};
    float intensity = 1.0f;
};

/* Overhead spotlight: a cone from `position` along `direction`, with a soft
 * inner/outer edge. Used for the museum beam over the exhibit. */
struct GpuSpot {
    Vec3 position{0.0f, 2.0f, 0.4f};
    Vec3 direction{0.0f, -1.0f, -0.2f};
    Color3 color{1.0f, 1.0f, 1.0f};
    float inner_cos = 0.96f; /* cos of the inner half angle */
    float outer_cos = 0.80f; /* cos of the outer half angle */
    float intensity = 1.0f;
    float range = 6.0f;
};

struct GpuCamera {
    Vec3 eye{0.0f, 0.0f, 3.0f};
    Vec3 target{0.0f, 0.0f, 0.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    float fov_deg = 34.0f;
    float znear = 0.05f;
    float zfar = 40.0f;
};

class GpuRenderer {
public:
    virtual ~GpuRenderer() = default;

    /* Backend identity, e.g. "GL 3.3 / Mesa" or "GLES 3.0". */
    virtual const char* name() const = 0;
    virtual GpuApi api() const = 0;

    /* Called when the drawable size changes. */
    virtual bool resize(int width, int height) = 0;

    /* Upload an 8-bit RGBA image as a texture (used for cartridge labels and
     * box art on the 3D model). */
    virtual GpuTexture upload_texture(const uint8_t* rgba, int w, int h) = 0;
    virtual void destroy_texture(GpuTexture& tex) = 0;

    /* Upload a static mesh built by the procedural builders. */
    virtual GpuMesh upload(const Mesh& mesh) = 0;
    virtual void destroy(GpuMesh& mesh) = 0;

    /* Frame */
    virtual void begin_frame(const GpuCamera& cam, const Color3& clear_top,
                             const Color3& clear_bottom) = 0;

    /* Upload the LVGL overlay (ARGB8888, top-down, `stride` px per row). The UI
     * is composited over the 3D scene in end_frame(). */
    virtual void set_overlay(const uint32_t* argb, int w, int h, int stride) = 0;

    /* Same, but only the (x, y, rw, rh) sub-rect changed. Used to avoid
     * re-uploading the whole 1080p UI texture every frame. Backends that do
     * not implement it fall back to a full upload. */
    virtual void set_overlay_region(const uint32_t* argb, int w, int h, int stride,
                                    int x, int y, int rw, int rh)
    {
        (void)x;
        (void)y;
        (void)rw;
        (void)rh;
        set_overlay(argb, w, h, stride);
    }
    virtual void set_key_light(const GpuLight& l) = 0;
    virtual void set_fill_light(const GpuLight& l) = 0;
    virtual void set_rim_light(const GpuLight& l) = 0;
    virtual void set_spot_light(const GpuSpot& s) = 0;
    virtual void set_flags(float fog_strength, float bloom) = 0;

    /* Multiplies the final composited frame (0 = black). Used for fade-ins. */
    virtual void set_fade(float f) = 0;

    /* Scene exposure applied before tone mapping (1.0 = as authored). */
    virtual void set_exposure(float e) { (void)e; }
    virtual void draw(const GpuMesh& mesh, const Mat4& model, const GpuMaterial& mat) = 0;
    virtual void end_frame() = 0;

    /* Darken the right-hand part of the scene (0..1). Used so the menu column
     * sits on the live 3D backdrop with the other side left untouched. */
    virtual void set_side_dim(float amount) = 0;

    /* Timing of the last frame (ms), for the in-app readout. */
    virtual double last_cpu_ms() const = 0;

    /* Last error, empty when fine. */
    virtual const std::string& error() const = 0;
};

/* Create the best backend for this platform. Returns nullptr and fills `err`
 * if no GPU backend could be initialised (e.g. headless CI without GL). */
GpuRenderer* create_gpu_renderer(GpuApi pref, void* sdl_window, std::string* err);

/* Which backends were compiled in. */
bool gpu_has_opengl();
bool gpu_has_gles();
bool gpu_has_vulkan();

}  // namespace pm

#endif /* PM_GPU_H */
