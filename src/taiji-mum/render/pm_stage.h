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
#include <string>
#include <vector>

#include "pm_catalog.h"
#include "pm_gpu.h"
#include "pm_render3d.h"
#include "museum_series_layout.h"
#include "museum_genre_layout.h"
#include "museum_publisher_layout.h"

namespace pm {

struct StageTheme {
    uint32_t accent = 0x46E7FF;
    uint32_t accent2 = 0x5B6DFF;
    uint32_t shell = 0x8FA8E8; /* cartridge shell tint */
    uint32_t label = 0xD8FBFF; /* cartridge label glow */
    uint32_t bg_top = 0x0B0A16;
    uint32_t bg_bottom = 0x07060E;
    bool light_bg = false; /* light themes need alpha-blended glows */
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
    /* Dim the right-hand part of the scene (menu column backdrop). */
    void set_side_dim(float amount)
    {
        if (side_dim_ != amount) { side_dim_ = amount; dirty_ = true; }
    }

    void set_theme(const StageTheme& t)
    {
        if (t.accent != theme_.accent || t.accent2 != theme_.accent2)
            accent_dirty_ = true;
        theme_ = t;
        dirty_ = true;
    }

    /* Platform picker: four console models in a row, one highlighted. */
    /* Settings page: one console only, shifted left of the data column. */
    /* Settings page: the same shelf slides left instead of redrawing. */
    void set_settings_mode(bool on)
    {
        if (settings_ != on) { settings_ = on; dirty_ = true; }
    }

    /* Cover textures for the shelf's neighbour boxes. Slots 0..2 are the
     * left-hand neighbours, 3..5 the right-hand ones; passing nullptr clears
     * a slot (the box is then drawn as plain card stock). */
    void set_shelf_slot(int slot, const uint8_t *rgba, int w, int h);

    /* Series shelf: one series shown as a row of cases on a low curved stand.
     * `count` is the full series size; the stage shows up to
     * MUSEUM_SERIES_MAX_VISIBLE of them and the UI adds a "+N" marker.
     * Slots 0..6 are the series' own cases, 7..8 the tail of the previous
     * series and 9..10 the head of the next one (frame-edge peeks). */
    void set_series_row(bool on, int count);
    void set_series_slot(int slot, const uint8_t *rgba, int w, int h);

    /* Genre hall: a voxel emblem spinning over the two-tier dais, with the
     * genre's cases parked on low stands either side. `emblem` names the
     * voxel mesh (taiji-mum_assets/emblems/<name>.json); `initial` is the
     * fallback glyph used when that mesh is missing. */
    void load_emblems(const std::string& data_dir);
    void set_genre_row(bool on, const char *emblem, const char *initial, int count);
    void set_genre_slot(int slot, const uint8_t *rgba, int w, int h);

    /* Publisher hall: one publisher as a slanted 5x5 cartridge rack on a
     * plinth, with the previous/next publisher racks peeking in at the frame
     * edges.  Slot 0 is the selected rack, 1 the left peek, 2 the right peek;
     * each texture is one RGBA atlas of the 25 cartridge-label cells. */
    void set_publisher_row(bool on, int count);
    void set_publisher_rack(int slot, const uint8_t *rgba, int w, int h);

    /* Shelf layout: box + cartridge on the open floor, no pedestal. */
    void set_shelf_mode(bool on)
    {
        if (shelf_ != on) { shelf_ = on; dirty_ = true; }
    }

    /* Empty shelf (收藏 / 最近 with no data): keep the room, the accent pool,
     * the dust and the floor ring, but leave the exhibit and its neighbours
     * off the floor so the UI can draw its empty-state frame in the open. */
    void set_shelf_empty(bool on)
    {
        if (shelf_empty_ != on) { shelf_empty_ = on; dirty_ = true; }
    }

    /* Hides the side consoles: used by pages that own the right-hand column. */
    void set_hide_satellites(bool on)
    {
        if (hide_sats_ != on) { hide_sats_ = on; dirty_ = true; }
    }

    void set_picker(bool on, int index)
    {
        picker_ = on;
        picker_index_ = index;
        dirty_ = true;
    }

    /* ── Shelf page transitions ─────────────────────────────────────────
     * Timings are the original showcase's constants: a view swap slides the
     * whole hall out for SWAP_OUT (ease-in) and the new one in for SWAP_IN
     * (ease-out); a list move slides the cases a full slot over MOVE_TIME
     * (0.42 s). Every step is cancellable: a new request re-plans from the
     * pose the running transition is at right now. */
    static constexpr double kSwapOut = 0.14;
    static constexpr double kSwapIn = 0.30;
    static constexpr double kMoveTime = 0.42;
    /* World X for a full swap.  The showcase used 19 hall units for a 17.0
     * unit wide view; the Taiji hall is ~7.0 units wide at the hero, so the
     * same "clear the frame and keep real speed" reads as 7.7 units. */
    static constexpr float kSwapTravelHall = 7.7f;
    static constexpr float kSwapTravelRoom = 5.3f;
    /* Coming in, the new hall starts 1.6 units towards the pressed side (a
     * ~7% screen offset, the showcase's in-phase lag) and slides home. */
    static constexpr float kSwapInLift = 1.6f;
    enum {
        kTransNone = 0,
        kTransSwap = 1, /* tab switch: slide out, then slide in */
        kTransMove = 2  /* left/right within a tab: cross-fade slide */
    };
    /* The whole showcase transition starts before the new content exists:
     * the old hall slides out (SWAP_OUT) while the old overlay leaves, then
     * shelf_bring_on() runs when the rebuild has installed the new one. */
    void shelf_swap(int dir);
    void shelf_bring_on();
    void shelf_move(int dir);
    /* Reduce-motion lever: false settles every in-flight transition. */
    void shelf_motion(bool on);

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
    /* Restart the auto-rotation from the front (used when entering the hall). */
    void reset_view();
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
    GpuMesh empty_ring_{}; /* thinner, near-invisible ring for empty shelves */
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
    bool settings_ = false;
    bool hide_sats_ = false;
    bool shelf_ = false;
    bool shelf_empty_ = false;
    /* A neighbour case on the shelf: its own cover texture and a box/face
     * pair sized to that cover's aspect. Empty slots still draw card stock. */
    struct ShelfSlot {
        GpuTexture tex{};
        GpuMesh body{};
        GpuMesh face{};
        GpuMesh fill{}; /* genre only: dimmed full-bleed copy of the same art */
        float w = 0.0f;
        float h = 0.0f;
        bool ready() const { return body.index_count > 0; }
    };
    ShelfSlot shelf_slots_[6];
    /* Series row: own cases 0..6, previous-series peeks 7..8,
     * next-series peeks 9..10. */
    enum {
        kSeriesOwnMax = MUSEUM_SERIES_MAX_VISIBLE,
        kSeriesPeekMax = MUSEUM_SERIES_MAX_PEEK,
        kSeriesSlots = kSeriesOwnMax + 2 * kSeriesPeekMax
    };
    ShelfSlot series_slots_[kSeriesSlots];
    bool series_row_ = false;
    int series_count_ = 0;
    GpuMesh series_stand_{};
    GpuMesh series_rail_{};
    GpuMesh series_trim_{};
    GpuMesh series_ticks_{};
    bool series_stand_built_ = false;

    /* ── genre hall ────────────────────────────────────────────────────
     * 15 voxel emblems parsed from the Pocket Museum JSON meshes at boot;
     * one is drawn at a time, spun slowly above the dais. */
    struct EmblemPart {
        GpuMesh mesh{};
        Color3 color{1.0f, 1.0f, 1.0f};
    };
    struct Emblem {
        std::vector<EmblemPart> parts;
        bool loaded = false;
        float fit = 1.0f; /* bulky shapes shrink, like the original hall */
    };
    std::vector<std::string> emblem_keys_;
    std::vector<Emblem> emblems_;
    bool emblems_loaded_ = false;
    std::string genre_emblem_;
    std::string genre_initial_;
    bool genre_row_ = false;
    int genre_count_ = 0;
    ShelfSlot genre_slots_[MUSEUM_GENRE_CASE_SLOTS];
    GpuMesh genre_pedestal_{}; /* unit cylinder: scaled per tier */
    GpuMesh genre_ring_{};     /* unit torus: gold trim */
    GpuMesh genre_stand_{};    /* unit rounded box: case stand */
    GpuMesh fallback_emblem_{};/* voxel initial for an unknown genre */
    std::string fallback_key_;
    bool genre_built_ = false;
    const Emblem *genre_emblem_ptr() const;

    /* ── publisher hall ─────────────────────────────────────────────────
     * Three rack textures (selected + left/right peek) share one static set
     * of board meshes; only the atlas texture changes per publisher. */
    struct PubRack {
        GpuTexture tex{};
    };
    bool publisher_row_ = false;
    int publisher_count_ = 0;
    PubRack publisher_racks_[3];
    GpuMesh pub_back_{};   /* dark lacquer board */
    GpuMesh pub_frame_{};  /* near-black frame posts/bars */
    GpuMesh pub_gold_{};   /* thin gold trim + the row rails */
    GpuMesh pub_quad_{};   /* textured inner grid */
    GpuMesh pub_plinth_{}; /* unit rounded box */
    GpuMesh pub_ring_{};   /* unit torus: floor ring */
    bool pub_built_ = false;

    float settings_shift_ = 0.0f; /* eased 0..1, drives the whole row slide */
    float side_dim_ = 0.0f;      /* 0..1, darkens the menu column area */
    int picker_index_ = 0;
    float picker_anim_ = 0.0f; /* eased position, drives the slide */

    /* ── shelf transitions ───────────────────────────────────────────────
     * Two independent poses, both eased in update() and read here:
     *   swap_slide_  1 = settled, 0 = the whole hall is one swap travel to
     *                the side (0.14 s out / 0.30 s in, showcase timings).
     *   move_slide_  1 = settled, 0 = the case row is one slot further away
     *                in the pressed direction (0.42 s ease-out); the captions
     *                cross-fade on the same clock (pose_fade_).
     * Every step is cancellable: a new request re-plans from the live pose. */
    enum TransPhase { kPhaseNone, kPhaseOut, kPhaseWait, kPhaseIn };
    int trans_kind_ = kTransNone;
    int trans_phase_ = kPhaseNone;  /* swap only; moves run a single leg */
    double trans_t_ = 0.0, trans_dur_ = 0.0;
    float swap_slide_ = 1.0f;
    float move_slide_ = 0.0f;       /* 0 = settled, 1 = one slot away */
    float pose_fade_ = 1.0f;        /* dimming on travelling cases */
    int swap_dir_ = 1;              /* +1 forward: hall leaves to the left */
    bool shelf_anim_on_ = true;
    float swap_amount() const { return (1.0f - swap_slide_) * (float)swap_dir_; }
    /* What the UI animations should look like for the running transition. */
    float swap_ui_alpha() const { return swap_slide_; }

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
    bool accent_dirty_ = true;
    void build_consoles();
    void build_cart_meshes();
    void upload_accent_textures();
    bool cart_built_ = false;
};

StageTheme theme_for_game(const GameEntry* g);

}  // namespace pm

#endif /* PM_STAGE_H */
