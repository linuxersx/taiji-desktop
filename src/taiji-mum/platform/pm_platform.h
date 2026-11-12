/*
 * pm_platform.h -- SDL2 window + input glue and LVGL bindings.
 */
#ifndef PM_PLATFORM_H
#define PM_PLATFORM_H

#include <SDL.h>

#include <cstdint>
#include <string>
#include <vector>

#include "lvgl.h"

namespace pm { class GpuRenderer; }

namespace pm {

struct WindowConfig {
    std::string title = "Pocket Museum";
    int width = 1600;
    int height = 1000;
    bool headless = false;   /* still creates a window (needed for GL-less
                                buffers on some drivers) but skips vsync waits */
    std::string screenshot;  /* if set, write a BMP there on screenshot_frame */
    int screenshot_frame = 60;
    int force_w = 0;   /* offscreen capture size override */
    int force_h = 0;
};

/* Buttons exposed to the UI layer, mouse and keyboard and gamepad all fold
 * into these. */
enum class Action { Up = 0, Down, Left, Right, Confirm, Back, Menu, Count };
constexpr int kActionCount = static_cast<int>(Action::Count);

class Platform {
public:
    bool init(const WindowConfig& cfg, std::string* err);
    void init_inputs(); /* call after lv_init() */
    void shutdown();

    /* GPU backend that draws the 3D hall into this window. */
    GpuRenderer* gpu() const { return gpu_; }

    /* Pump events into LVGL. Returns false when the app should quit. */
    bool pump();

    /* The ARGB8888 buffer LVGL renders into (and the 3D core composites onto). */
    uint32_t* framebuffer() { return fb_; }
    int width() const { return w_; }
    int height() const { return h_; }
    int stride() const { return stride_; }

    void present();

    /* Test hook: resize the window (PSM_RESIZE=<w>x<h> exercises the path). */
    void debug_resize(int w, int h);

    /* Zero the overlay buffer (transparent). Called immediately before LVGL
     * runs a refresh so the full_refresh pass repaints every pixel. */
    void clear_overlay();

    /* Called by the LVGL flush callback once a repaint has landed in fb_. */
    void mark_overlay_dirty() { overlay_dirty_ = true; }

    /* Called by the frame hook right after the GPU presents a frame. */
    void count_frame()
    {
        const uint64_t now = SDL_GetTicks64();
        ++fps_frames_;
        if (now - fps_mark_ >= 500) {
            fps_ = (double)fps_frames_ * 1000.0 / (double)(now - fps_mark_);
            fps_mark_ = now;
            fps_frames_ = 0;
        }
    }

    /* Called by present() once the LVGL overlay is uploaded: renders + presents
     * the 3D frame with the UI composited on top. */
    void set_frame_hook(void (*fn)(void*), void* user)
    {
        frame_hook_ = fn;
        frame_hook_user_ = user;
    }

    /* Snapshot of the rendered frame (BGR888 rows, top-down). */
    bool copy_framebuffer_rgb(std::vector<uint8_t>* out) const;

    bool quit_requested() const { return quit_; }

    /* True once after the window changed size, so the UI can rebuild at the new
     * scale (the 3D already resizes itself). */
    bool take_resized()
    {
        const bool r = resized_;
        resized_ = false;
        return r;
    }
    bool screenshot_requested() const { return shot_ready_; }
    void clear_screenshot_request() { shot_ready_ = false; }
    const std::string& screenshot_path() const { return cfg_.screenshot; }

    bool action(Action a) const { return action_[static_cast<int>(a)]; }
    lv_group_t* group() { return group_; }
    lv_indev_t* pointer_dev() { return mouse_indev_; }
    lv_indev_t* key_dev() { return key_indev_; }

    /* Pointer position in framebuffer pixels (for hover hit tests). */
    int pointer_x() const { return pointer_x_; }
    int pointer_y() const { return pointer_y_; }

    /* Manual exhibit spin: radians accumulated by drag since the last call. */
    float take_spin_drag()
    {
        const float d = spin_drag_;
        spin_drag_ = 0.0f;
        return d;
    }
    /* Right stick X, -1..1 (0 when no pad). */
    float spin_stick() const { return spin_stick_; }

    double fps() const { return fps_; }

private:
    static void mouse_read(lv_indev_t* indev, lv_indev_data_t* data);
    static void key_read(lv_indev_t* indev, lv_indev_data_t* data);
    static void pad_read(lv_indev_t* indev, lv_indev_data_t* data);

    void handle_event(const SDL_Event& e);
    void sync_drawable_size();
    void update_gamepad();
    void recompute_actions();

    WindowConfig cfg_;
    SDL_Window* win_ = nullptr;
    SDL_Renderer* ren_ = nullptr;   /* software 2D path, used for captures */
    SDL_Texture* tex_ = nullptr;
    GpuRenderer* gpu_ = nullptr;    /* 3D head */
    bool overlay_dirty_ = false;
    void (*frame_hook_)(void*) = nullptr;
    void* frame_hook_user_ = nullptr;

    uint32_t* fb_ = nullptr;
    int w_ = 0, h_ = 0, stride_ = 0;

    bool quit_ = false;
    bool resized_ = false;
    bool shot_ready_ = false;
    int frames_ = 0;

    lv_indev_t* mouse_indev_ = nullptr;
    lv_indev_t* key_indev_ = nullptr;
    lv_indev_t* pad_indev_ = nullptr;
    lv_group_t* group_ = nullptr;

    int16_t pointer_x_ = 0, pointer_y_ = 0;
    bool mouse_l_ = false;
    bool drag_active_ = false;  /* press started in the exhibit area */
    int16_t drag_last_x_ = 0;
    float spin_drag_ = 0.0f;    /* radians from drag/touch, consumed by App */
    float spin_stick_ = 0.0f;
    int16_t scroll_ = 0;
    lv_coord_t dp_scroll_step_ = 40;   /* pixels per wheel notch */
    uint32_t last_activity_ms_ = 0;

    SDL_GameController* pad_ = nullptr;

    bool key_[kActionCount] = {};
    bool padbtn_[kActionCount] = {};
    bool action_[kActionCount] = {};
    lv_key_t lvkey_ = (lv_key_t)0;
    lv_key_t lvkey_cache_ = (lv_key_t)0;

    double fps_ = 0.0;
    uint64_t fps_mark_ = 0;
    int fps_frames_ = 0;
    bool vsync_ = true;
};

/* Build the LVGL display buffer(s); call after Platform::init and after lv_init. */
void platform_create_display(Platform& platform);

}  // namespace pm

#endif /* PM_PLATFORM_H */
