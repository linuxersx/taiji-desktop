/*
 * pm_stage.h -- the "exhibit hall": a procedural 3D scene drawn on the GPU.
 *
 * The stage owns the scene description (camera animation, exhibit, lights).
 * Rendering itself is delegated to the GPU backend; nothing here touches
 * individual pixels, so frame cost is independent of resolution.
 */
#ifndef PM_STAGE_H
#define PM_STAGE_H

#include <cstdint>
#include <vector>

#include "pm_catalog.h"
#include "pm_gpu.h"
#include "pm_render3d.h"

namespace pm {

struct StageTheme {
    uint32_t accent = 0x46E7FF;
    uint32_t accent2 = 0x5B6DFF;
    uint32_t shell = 0x8FA8E8; /* cartridge shell tint */
    uint32_t label = 0xD8FBFF; /* cartridge label glow */
};

class Stage {
public:
    Stage();
    ~Stage();

    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    /* GPU backend ownership is external: Stage never deletes it. */
    void set_gpu(GpuRenderer* gpu);

    /* Real console models extracted from the app (data/models/*.pmm). */
    void load_models(const std::string& data_dir);

    /* Cartridge label artwork (decoded RGBA). Passing nullptr clears it. */
    void set_label_texture(const uint8_t* rgba, int w, int h);

    /* Console screen artwork (decoded RGBA). nullptr clears it. */
    void set_screen_texture(const uint8_t* rgba, int w, int h);
    void set_show_console(bool on)
    {
        show_console_ = on;
        dirty_ = true;
    }

    /* Game box artwork: front / back covers and the spine strip. Any of them may
     * be null, in which case that face keeps the plain shell colour. */
    void set_box_art(const uint8_t* front, int fw, int fh, const uint8_t* back, int bw, int bh,
                     const uint8_t* spine, int sw, int sh);
    void resize(int out_w, int out_h);
    void set_theme(const StageTheme& t) { theme_ = t; }

    /* Platform picker: four console models in a row, one highlighted. */
    void set_picker(bool on, int index)
    {
        picker_ = on;
        picker_index_ = index;
        dirty_ = true;
    }

    /* Data pages have no 3D exhibit: the stage then only clears the backdrop. */
    void set_enabled(bool on) { enabled_ = on; }

    /* Exhibit arrangement, shared by the hall and the detail page:
     *   0 = cartridge only, 1 = case + cartridge, 2 = case only. */
    int exhibit_mode() const { return exhibit_mode_; }
    void set_exhibit_mode(int mode)
    {
        exhibit_mode_ = std::max(0, std::min(2, mode));
        dirty_ = true;
    }

    /* Advance animation; focus is the hovered card's normalised x (-1..1). */
    void update(double dt_sec, float focus, float open_amount);

    /* Submit + present the frame. Called after LVGL has finished drawing, so
     * the overlay uploaded by Platform is complete. */
    void render();

    /* Manual spin: drag deltas or a stick rate add to the exhibit's angle. After
     * the input stops the fling coasts (decaying) and then the auto-rotation
     * carries on from wherever it was left. */
    void spin_drag(float radians, double dt);
    void spin_rate(float radians_per_sec, double dt);

    /* How much the hall fades behind panels (0 = hall, 1 = detail page). */
    void set_dim(float d) { dim_target_ = d; }

    /* Set when the 3D hall needs to be redrawn (resize / animation / density).
     * Static frames can skip the GPU pass entirely to save power. */
    bool dirty() const { return dirty_; }
    void clear_dirty() { dirty_ = false; }
    void invalidate() { dirty_ = true; }

    const GpuRenderer* gpu() const { return gpu_; }
    int triangles() const { return triangles_; }
    double frame_ms() const { return gpu_ ? gpu_->last_cpu_ms() : 0.0; }

private:
    void build_scene(float focus, float open_amount);
    void upload_box_textures();
    void rebuild_box_faces();
    void destroy_box_faces();

    GpuRenderer* gpu_ = nullptr;
    int out_w_ = 0, out_h_ = 0;
    double t_ = 0.0;
    float focus_smooth_ = 0.0f;
    float yaw_offset_ = 0.0f;  /* user drag / stick, radians */
    float spin_vel_ = 0.0f;    /* rad/s carried into the coast phase */
    float spin_idle_ = 1.0f;   /* seconds since the last manual input */
    double boot_t_ = 0.0;      /* seconds since startup, drives the fade-in */
    bool boot_ = true;
    float dim_ = 0.0f;
    float dim_target_ = 0.0f;
    bool dirty_ = true;
    int triangles_ = 0;
    StageTheme theme_{};
    GpuTexture label_tex_{};
    std::vector<uint8_t> pending_label_;
    int pending_label_w_ = 0, pending_label_h_ = 0;
    bool label_dirty_ = false;

    /* Uploaded once per GPU backend. */
    GpuMesh shell_{};
    GpuMesh plate_{};
    GpuMesh label_quad_{}; /* sticker: 512x262 GBA label aspect */
    GpuMesh cart_shell_{};  /* real GBA cartridge, baked from the APK model */
    GpuMesh cart_label_{};  /* sticker face of that model (uses its own UVs) */
    GpuMesh cart_screw_{};
    GpuMesh shadow_quad_{}; /* unit quad, laid flat for contact shadows */
    GpuTexture shadow_tex_{};
    GpuTexture glow_tex_{};   /* same blob in white, for additive light pools */
    GpuTexture marble_tex_{}; /* procedural veins for the pedestal */
    GpuTexture dark_tex_{};   /* same veins, dialled down for the room */

    /* Procedural GBA console lying on the pedestal; its screen shows the
     * selected game's screenshot when the media pack has one. */
    GpuMesh console_bezel_{};
    GpuMesh console_screen_{};
    GpuMesh console_body_{};
    GpuMesh console_dpad_{};
    GpuMesh console_btn_{};
    GpuMesh console_pill_{};
    GpuTexture screen_tex_{};
    std::vector<uint8_t> pending_screen_;
    int pending_screen_w_ = 0, pending_screen_h_ = 0;
    bool screen_dirty_ = false;
    bool show_console_ = false; /* composition not settled yet; enable per taste */
    GpuMesh beam_quad_{};  /* volumetric shaft under the overhead spot */
    GpuMesh ring_l_{};
    GpuMesh ring_s_{};
    GpuMesh pedestal_{};
    GpuMesh rim_ring_{}; /* metal trim around the stage edge */
    GpuMesh backplane_{};
    /* Museum room: wall, floor and two columns framing the exhibit. */
    GpuMesh room_wall_{};
    GpuMesh room_floor_{};
    GpuMesh room_column_{};
    GpuMesh room_niche_{};
    GpuMesh room_strip_{};
    bool uploaded_ = false;

    /* Game box: opaque body plus three textured faces, rebuilt whenever the
     * artwork or a face aspect changes. */
    GpuMesh box_body_{};
    GpuMesh box_front_{};
    GpuMesh box_back_{};
    GpuMesh box_spine_{};
    GpuTexture front_tex_{};
    GpuTexture back_tex_{};
    GpuTexture spine_tex_{};
    std::vector<uint8_t> pend_front_, pend_back_, pend_spine_;
    float box_w_ = 1.24f; /* derived from the cover aspect */
    float box_h_ = 0.77f;
    int pend_fw_ = 0, pend_fh_ = 0;
    int pend_bw_ = 0, pend_bh_ = 0;
    int pend_sw_ = 0, pend_sh_ = 0;
    bool box_dirty_ = false;
    int exhibit_mode_ = 1; /* 0 cart, 1 box+cart, 2 box */
    bool enabled_ = true;
    bool picker_ = false;
    int picker_index_ = 0;
    float picker_anim_ = 0.0f; /* eased position, drives the slide */

    /* Procedural console models for the picker (the originals are encrypted). */
    /* Data-driven console models: a shared part palette plus a per-platform
     * list of placements, so each machine keeps its real proportions. */
    struct PartPlace {
        int kind = 0; /* 1 bezel, 2 screen, 3 dpad, 4 button, 5 pill */
        Vec3 pos{0, 0, 0};
        Vec3 rot{0, 0, 0};
        Vec3 scl{1, 1, 1};
        uint32_t color = 0xFFFFFF;
    };
    /* Real console models extracted from the app (data/models/*.pmm). */
    struct ModelEntry {
        std::vector<GpuMesh> parts;
        std::vector<Color3> base;
        std::vector<int> role;
        std::vector<float> opacity;
        float gain = 1.0f; /* evens out the colourways' brightness */
        int largest = 0;   /* index of the neutral master shell part */
        Color3 shell_col{0.5f, 0.5f, 0.5f};
        bool loaded = false;
    };
    ModelEntry models_[3];

    /* Modelled consoles from tools/gen_console.py (shell / screen / controls). */
    GpuMesh picker_shell_[3];
    GpuMesh picker_screen_[3];
    GpuMesh picker_ctrl_[3];
    GpuMesh picker_decal_[3];
    GpuMesh particle_quad_{};
    GpuMesh beam_mesh_{};          /* tapered light cone rising from the pedestal */
    GpuMesh glow_sphere_{};        /* additive light body, bloomed into a halo */
    GpuMesh glow_ring_{};          /* thin bright ring: the bloom source */
    GpuMesh glow_disc_{};          /* additive radial blob (per-vertex alpha) */
    GpuMesh glow_bar_{};           /* vertical bar of light behind the machine */
    GpuMesh glow_rings_[10]{};     /* concentric rings = soft radial halo */
    GpuTexture picker_beam_tex_[4]{}; /* vertical gradient, tinted per platform */
    GpuTexture beam_tex_{};        /* hall: vertical light shaft */
    GpuTexture particle_tex_{};
    GpuTexture accent_glow_[4]{};
    GpuTexture solid_tex_{};  /* radial glow tinted per platform */
    GpuTexture decal_tex_[3];
    float picker_dims_[3][3] = {{1.36f, 0.84f, 0.20f}, {0.62f, 1.0f, 0.22f}, {0.66f, 1.04f, 0.26f}};
    bool consoles_built_ = false;
    void build_consoles();
    void build_cart_meshes();
    bool cart_built_ = false;
};

StageTheme theme_for_game(const GameEntry* g);

}  // namespace pm

#endif /* PM_STAGE_H */
