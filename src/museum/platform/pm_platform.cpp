/*
 * pm_platform.cpp -- SDL2 window, ARGB framebuffer, LVGL display + inputs.
 *
 * LVGL draws straight into our ARGB8888 surface: the 3D core composites the
 * exhibit hall into the same buffer first, LVGL then paints on top. One
 * texture upload per frame, no compositing work on the GPU side.
 */
#include "pm_platform.h"

#include "pm_gpu.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace pm {

/* Always-on diagnostics: one line per subsystem at startup. */
#define DIAG(...) std::fprintf(stderr, "[diag] " __VA_ARGS__)

namespace {

/* Full-screen buffer: required both for LV_COLOR_SCREEN_TRANSP (LVGL only
 * clears the buffer when it is full-sized) and for sampling the overlay. */
constexpr uint32_t kLvBufLines = 0; /* 0 => use the full screen height */

int action_for_key(SDL_Keycode k)
{
    switch (k) {
        case SDLK_UP:
        case SDLK_w: return (int)Action::Up;
        case SDLK_DOWN:
        case SDLK_s: return (int)Action::Down;
        case SDLK_LEFT:
        case SDLK_a: return (int)Action::Left;
        case SDLK_RIGHT:
        case SDLK_d: return (int)Action::Right;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE: return (int)Action::Confirm;
        case SDLK_ESCAPE:
        case SDLK_BACKSPACE: return (int)Action::Back;
        case SDLK_TAB:
        case SDLK_m: return (int)Action::Menu;
        default: return -1;
    }
}

}  // namespace

bool Platform::init(const WindowConfig& cfg, std::string* err)
{
    cfg_ = cfg;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        if (err) *err = std::string("SDL_Init failed: ") + SDL_GetError();
        return false;
    }

    win_ = SDL_CreateWindow(cfg_.title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                            cfg_.width, cfg_.height,
                            SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL |
                                SDL_WINDOW_ALLOW_HIGHDPI);
    if (!win_) {
        if (err) *err = std::string("CreateWindow failed: ") + SDL_GetError();
        return false;
    }

    /* The 3D hall is drawn by the GPU backend directly to the window. */
    {
        std::string gpu_err;
        gpu_ = create_gpu_renderer(GpuApi::Auto, win_, &gpu_err);
        if (!gpu_) {
            if (err) *err = "GPU backend: " + gpu_err;
            return false;
        }
        DIAG("gpu backend: %s", gpu_->name());
        DIAG("video driver=%s",
             SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");
    }

    /* IMPORTANT: never create an SDL_Renderer on a window that owns a GL
     * context. SDL2 would take the window over and our GL frames would never
     * reach the screen (the window stayed black). The software renderer is only
     * needed for --screenshot capture, which runs without a GPU context. */
    if (!cfg_.screenshot.empty()) {
        ren_ = SDL_CreateRenderer(win_, -1, SDL_RENDERER_SOFTWARE);
        if (!ren_) {
            if (err) *err = std::string("CreateRenderer failed: ") + SDL_GetError();
            return false;
        }
    }

    sync_drawable_size();
    if (!fb_) {
        if (err) *err = std::string("framebuffer allocation failed: ") + SDL_GetError();
        return false;
    }

    /* Open the first available controller, if any. */
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (SDL_IsGameController(i)) {
            pad_ = SDL_GameControllerOpen(i);
            if (pad_) break;
        }
    }

    fps_mark_ = SDL_GetTicks64();
    last_activity_ms_ = (uint32_t)fps_mark_;
    return true;
}

/* Must be called after lv_init(): LVGL allocates group/indev objects. */
void Platform::init_inputs()
{
    /* LVGL 9 input devices: create, set type and read callback. */
    mouse_indev_ = lv_indev_create();
    lv_indev_set_type(mouse_indev_, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(mouse_indev_, &Platform::mouse_read);
    lv_indev_set_user_data(mouse_indev_, this);

    key_indev_ = lv_indev_create();
    lv_indev_set_type(key_indev_, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(key_indev_, &Platform::key_read);
    lv_indev_set_user_data(key_indev_, this);

    pad_indev_ = lv_indev_create();
    lv_indev_set_type(pad_indev_, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(pad_indev_, &Platform::pad_read);
    lv_indev_set_user_data(pad_indev_, this);

    group_ = lv_group_create();
    lv_group_set_default(group_);
    lv_indev_set_group(key_indev_, group_);
    lv_indev_set_group(pad_indev_, group_);

    /* Open the first available controller, if any. */
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (SDL_IsGameController(i)) {
            pad_ = SDL_GameControllerOpen(i);
            if (pad_) break;
        }
    }

    fps_mark_ = SDL_GetTicks64();
    last_activity_ms_ = (uint32_t)fps_mark_;
}

void Platform::shutdown()
{
    if (gpu_) {
        delete gpu_;
        gpu_ = nullptr;
    }
    if (pad_) SDL_GameControllerClose(pad_);
    if (fb_) std::free(fb_);
    if (tex_) SDL_DestroyTexture(tex_);
    if (ren_) SDL_DestroyRenderer(ren_);
    if (win_) SDL_DestroyWindow(win_);
    SDL_Quit();
}

/* Query the drawable size with out-params so a different SDL2 macro expansion
 * (SDL2 vs SDL2-compat) can never smuggle a width into the height slot. */
void Platform::sync_drawable_size()
{
    /* In the GPU path there is no SDL_Renderer; ask the window for its pixel
     * size (quietly: an OpenGL window reports its drawable directly). */
    if (SDL_GetWindowFlags(win_) & SDL_WINDOW_OPENGL) {
        SDL_GL_GetDrawableSize(win_, (int*)&w_, (int*)&h_);
    } else {
        SDL_GetWindowSize(win_, (int*)&w_, (int*)&h_);
    }
    if (w_ < 16 || h_ < 16) {
        w_ = cfg_.width;
        h_ = cfg_.height;
    }
    /* Offscreen capture sizes (--size WxH) win over the window, so layout can be
     * verified for 4:3 / 3:4 / 16:9 / 16:10 on a single display. */
    if (cfg_.force_w > 0 && cfg_.force_h > 0) {
        w_ = cfg_.force_w;
        h_ = cfg_.force_h;
    }
    stride_ = w_;

    uint32_t* nf = (uint32_t*)std::realloc(fb_, (size_t)w_ * h_ * sizeof(uint32_t));
    if (nf) {
        fb_ = nf;
        std::memset(fb_, 0, (size_t)w_ * h_ * sizeof(uint32_t));
    }

    fprintf(stderr, "[platform] drawable %dx%d (window requested %dx%d)\n", w_, h_, cfg_.width,
            cfg_.height);

    /* Keep LVGL in step with the drawable (HiDPI, window resize, fullscreen). */
    if (lv_display_t* disp = lv_display_get_default()) {
        if (lv_display_get_horizontal_resolution(disp) != w_ ||
            lv_display_get_vertical_resolution(disp) != h_) {
            lv_display_set_resolution(disp, w_, h_);
        }
    }
}

void platform_create_display(Platform& platform)
{
    /* LVGL 9 display: ARGB8888 buffer the size of the drawable, rendered in one
     * piece each frame. The alpha plane doubles as the UI coverage mask, so the
     * 3D scene behind stays visible wherever the UI painted nothing. */
    static std::vector<uint8_t> buf; /* persistent */
    const int w = platform.width();
    const int h = platform.height();
    buf.resize((size_t)w * h * 4, 0);

    lv_display_t* disp = lv_display_create(w, h);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_buffers(disp, buf.data(), nullptr, buf.size(),
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_user_data(disp, &platform);
    fprintf(stderr, "[platform] LVGL display %dx%d\n", w, h);

    lv_display_set_flush_cb(disp, [](lv_display_t* d, const lv_area_t* area, uint8_t* px_map) {
        Platform* p = static_cast<Platform*>(lv_display_get_user_data(d));
        uint32_t* dst = p->framebuffer();
        const int w = area->x2 - area->x1 + 1;
        const int h = area->y2 - area->y1 + 1;
        /* lv_color32_t is B,G,R,A in memory; our overlay wants A,R,G,B. */
        for (int y = 0; y < h; ++y) {
            uint32_t* drow = dst + (size_t)(area->y1 + y) * p->stride() + area->x1;
            const uint8_t* srow = px_map + (size_t)y * w * 4;
            for (int x = 0; x < w; ++x) {
                const uint8_t b = srow[x * 4 + 0];
                const uint8_t g = srow[x * 4 + 1];
                const uint8_t r = srow[x * 4 + 2];
                const uint8_t a = srow[x * 4 + 3];
                drow[x] = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
            }
        }
        p->mark_overlay_dirty();
        lv_display_flush_ready(d);
    });
}

void Platform::mouse_read(lv_indev_t* indev, lv_indev_data_t* data)
{
    Platform* p = static_cast<Platform*>(lv_indev_get_user_data(indev));
    data->point.x = p->pointer_x_;
    data->point.y = p->pointer_y_;
    data->state = p->mouse_l_ ? LV_INDEV_STATE_PR : LV_INDEV_STATE_REL;
}

void Platform::key_read(lv_indev_t* indev, lv_indev_data_t* data)
{
    Platform* p = static_cast<Platform*>(lv_indev_get_user_data(indev));
    data->key = (uint32_t)p->lvkey_;
    if (p->lvkey_ == 0) {
        data->state = LV_INDEV_STATE_REL;
        return;
    }
    data->state = LV_INDEV_STATE_PR;
    /* One-shot: release after a single report so key repeats behave. */
    p->lvkey_ = (lv_key_t)0;
}

void Platform::pad_read(lv_indev_t* indev, lv_indev_data_t* data)
{
    Platform* p = static_cast<Platform*>(lv_indev_get_user_data(indev));
    data->key = (uint32_t)p->lvkey_cache_;
    data->state = p->lvkey_cache_ ? LV_INDEV_STATE_PR : LV_INDEV_STATE_REL;
}

void Platform::recompute_actions()
{
    for (int i = 0; i < kActionCount; ++i) action_[i] = key_[i] || padbtn_[i];
}

void Platform::update_gamepad()
{
    for (int i = 0; i < kActionCount; ++i) padbtn_[i] = false;
    if (!pad_) return;

    auto pressed = [&](SDL_GameControllerButton b) {
        return SDL_GameControllerGetButton(pad_, b) != 0;
    };
    padbtn_[(int)Action::Up] = pressed(SDL_CONTROLLER_BUTTON_DPAD_UP);
    padbtn_[(int)Action::Down] = pressed(SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    padbtn_[(int)Action::Left] = pressed(SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    padbtn_[(int)Action::Right] = pressed(SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    padbtn_[(int)Action::Confirm] = pressed(SDL_CONTROLLER_BUTTON_A);
    padbtn_[(int)Action::Back] = pressed(SDL_CONTROLLER_BUTTON_B);
    padbtn_[(int)Action::Menu] = pressed(SDL_CONTROLLER_BUTTON_START);

    /* Right stick spins the exhibit by hand. */
    {
        const Sint16 rx = SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_RIGHTX);
        const float v = (float)rx / 32767.0f;
        spin_stick_ = std::fabs(v) < 0.15f ? 0.0f : v;
    }

    /* Left stick folds into the d-pad. */
    const Sint16 ax = SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_LEFTX);
    const Sint16 ay = SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_LEFTY);
    const Sint16 dead = 12000;
    if (ax < -dead) padbtn_[(int)Action::Left] = true;
    if (ax > dead) padbtn_[(int)Action::Right] = true;
    if (ay < -dead) padbtn_[(int)Action::Up] = true;
    if (ay > dead) padbtn_[(int)Action::Down] = true;

    /* Map pad actions onto LVGL keys with edge detection. */
    lv_key_t k = (lv_key_t)0;
    if (padbtn_[(int)Action::Up]) k = (lv_key_t)LV_KEY_UP;
    else if (padbtn_[(int)Action::Down]) k = (lv_key_t)LV_KEY_DOWN;
    else if (padbtn_[(int)Action::Left]) k = (lv_key_t)LV_KEY_LEFT;
    else if (padbtn_[(int)Action::Right]) k = (lv_key_t)LV_KEY_RIGHT;
    else if (padbtn_[(int)Action::Confirm]) k = LV_KEY_ENTER;
    else if (padbtn_[(int)Action::Back]) k = LV_KEY_ESC;
    lvkey_cache_ = k;
}

void Platform::handle_event(const SDL_Event& e)
{
    switch (e.type) {
        case SDL_QUIT:
            quit_ = true;
            break;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                e.window.event == SDL_WINDOWEVENT_RESIZED) {
                const int old_w = w_, old_h = h_;
                sync_drawable_size();
                if (w_ != old_w || h_ != old_h) resized_ = true;
            }
            break;
        case SDL_MOUSEMOTION: {
            int win_w = 0, win_h = 0;
            SDL_GetWindowSize(win_, &win_w, &win_h);
            const float sx = win_w > 0 ? (float)w_ / (float)win_w : 1.0f;
            const float sy = win_h > 0 ? (float)h_ / (float)win_h : 1.0f;
            pointer_x_ = (int16_t)std::clamp((int)(e.motion.x * sx), 0, w_ - 1);
            pointer_y_ = (int16_t)std::clamp((int)(e.motion.y * sy), 0, h_ - 1);
            if (mouse_l_ && drag_active_ && w_ > 0) {
                /* Half a turn per window width of horizontal drag. */
                const float k = 3.14159265f / (float)w_;
                spin_drag_ += (float)(pointer_x_ - drag_last_x_) * k;
                drag_last_x_ = pointer_x_;
            }
            last_activity_ms_ = (uint32_t)SDL_GetTicks64();
            break;
        }
        case SDL_MOUSEBUTTONDOWN:
            if (e.button.button == SDL_BUTTON_LEFT) mouse_l_ = true;
            {
                int win_w = 0, win_h = 0;
                SDL_GetWindowSize(win_, &win_w, &win_h);
                const float sx = win_w > 0 ? (float)w_ / (float)win_w : 1.0f;
                const float sy = win_h > 0 ? (float)h_ / (float)win_h : 1.0f;
                pointer_x_ = (int16_t)std::clamp((int)(e.button.x * sx), 0, w_ - 1);
                pointer_y_ = (int16_t)std::clamp((int)(e.button.y * sy), 0, h_ - 1);
                /* Drags that start over the right-hand strip belong to the list;
                 * everything else can turn the exhibit. */
                drag_active_ = e.button.button == SDL_BUTTON_LEFT &&
                               pointer_x_ < (int16_t)(w_ * 0.78f);
                drag_last_x_ = pointer_x_;
            }
            last_activity_ms_ = (uint32_t)SDL_GetTicks64();
            break;
        case SDL_MOUSEBUTTONUP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                mouse_l_ = false;
                drag_active_ = false;
            }
            break;
        case SDL_FINGERDOWN:
            drag_active_ = true;
            drag_last_x_ = (int16_t)(e.tfinger.x * (float)w_);
            break;
        case SDL_FINGERMOTION:
            if (drag_active_ && w_ > 0) {
                const int16_t x = (int16_t)(e.tfinger.x * (float)w_);
                spin_drag_ += (float)(x - drag_last_x_) * (3.14159265f / (float)w_);
                drag_last_x_ = x;
            }
            break;
        case SDL_FINGERUP:
            drag_active_ = false;
            break;
        case SDL_MOUSEWHEEL: {
            /* Scroll the widget under the cursor directly: an encoder device
             * would need focus, and the pointer device carries no wheel. */
            scroll_ = 0;
            const int dy = e.wheel.y;
            if (dy == 0) break;
            lv_indev_t* indev = lv_indev_get_act();
            (void)indev;
            lv_obj_t* scr = lv_scr_act();
            if (!scr) break;
            lv_point_t pt{(lv_coord_t)pointer_x_, (lv_coord_t)pointer_y_};
            /* Walk from the screen down to the deepest scrollable ancestor. */
            lv_obj_t* hit = nullptr;
            uint32_t n = lv_obj_get_child_cnt(scr);
            for (uint32_t i = 0; i < n; ++i) {
                lv_obj_t* ch = lv_obj_get_child(scr, i);
                if (lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) continue;
                lv_area_t a;
                lv_obj_get_coords(ch, &a);
                if (pt.x >= a.x1 && pt.x <= a.x2 && pt.y >= a.y1 && pt.y <= a.y2) hit = ch;
            }
            lv_obj_t* target = nullptr;
            for (lv_obj_t* o = hit; o && o != scr; o = lv_obj_get_parent(o)) {
                if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE)) target = o;
            }
            if (target) {
                const lv_coord_t step = dp_scroll_step_;
                lv_obj_scroll_by(target, 0, -dy * step, LV_ANIM_OFF);
            }
            break;
        }
        case SDL_KEYDOWN: {
            if (e.key.repeat) break;
            lv_key_t k = (lv_key_t)0;
            switch (e.key.keysym.sym) {
                case SDLK_UP: k = LV_KEY_UP; break;
                case SDLK_DOWN: k = LV_KEY_DOWN; break;
                case SDLK_LEFT: k = LV_KEY_LEFT; break;
                case SDLK_RIGHT: k = LV_KEY_RIGHT; break;
                case SDLK_RETURN: case SDLK_KP_ENTER: k = LV_KEY_ENTER; break;
                case SDLK_BACKSPACE: {
                    /* While a text field has focus, backspace edits text. */
                    lv_obj_t* f = group_ ? lv_group_get_focused(group_) : nullptr;
                    if (f && lv_obj_check_type(f, &lv_textarea_class)) {
                        lv_textarea_delete_char(f);
                        k = (lv_key_t)0;
                        break;
                    }
                    k = (lv_key_t)LV_KEY_ESC;
                    break;
                }
                case SDLK_ESCAPE: k = LV_KEY_ESC; break;
                case SDLK_TAB: k = LV_KEY_NEXT; break;
                default: break;
            }
            lvkey_ = k;
            const int a = action_for_key(e.key.keysym.sym);
            if (a >= 0) key_[a] = true;
            break;
        }
        case SDL_TEXTINPUT: {
            /* Typed characters go straight into the focused text field. */
            lv_obj_t* f = group_ ? lv_group_get_focused(group_) : nullptr;
            if (f && lv_obj_check_type(f, &lv_textarea_class)) {
                lv_textarea_add_text(f, e.text.text);
            }
            break;
        }
        case SDL_CONTROLLERDEVICEADDED:
            if (!pad_) pad_ = SDL_GameControllerOpen(e.cdevice.which);
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (pad_) {
                SDL_GameControllerClose(pad_);
                pad_ = nullptr;
            }
            break;
        default:
            break;
    }
}

bool Platform::pump()
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_KEYUP) {
            const int a = action_for_key(e.key.keysym.sym);
            if (a >= 0) key_[a] = false;
        } else if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_F11) {
            const Uint32 flags = SDL_GetWindowFlags(win_);
            SDL_SetWindowFullscreen(win_, (flags & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 0
                                                                                 : SDL_WINDOW_FULLSCREEN_DESKTOP);
        } else if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_F12) {
            shot_ready_ = true;
        } else {
            handle_event(e);
        }
    }
    update_gamepad();
    recompute_actions();

    /* Headless/CI capture: take the screenshot once the UI has settled. */
    ++frames_;
    if (!cfg_.screenshot.empty() && frames_ >= cfg_.screenshot_frame && !shot_ready_) {
        shot_ready_ = true;
    }
    return !quit_;
}

/* Copy the ARGB8888 framebuffer into an RGB byte buffer (BGR order, as BMP
 * wants). Done by the app when --screenshot is active. */
bool Platform::copy_framebuffer_rgb(std::vector<uint8_t>* out) const
{
    if (!fb_ || !out) return false;
    out->resize((size_t)w_ * (size_t)h_ * 3u);
    uint8_t* dst = out->data();
    for (int y = 0; y < h_; ++y) {
        const uint32_t* row = fb_ + (size_t)y * stride_;
        for (int x = 0; x < w_; ++x) {
            const uint32_t c = row[x];
            *dst++ = (uint8_t)(c & 0xffu);
            *dst++ = (uint8_t)((c >> 8) & 0xffu);
            *dst++ = (uint8_t)((c >> 16) & 0xffu);
        }
    }
    return true;
}

void Platform::clear_overlay()
{
    if (fb_) std::memset(fb_, 0, (size_t)w_ * h_ * sizeof(uint32_t));
    overlay_dirty_ = false;
}

void Platform::debug_resize(int w, int h)
{
    if (win_) SDL_SetWindowSize(win_, w, h);
}

void Platform::present()
{
    /* The 3D pass is presented by the GPU backend inside Stage::draw_backdrop().
     * The LVGL overlay is uploaded here, after LVGL finished drawing the frame,
     * and composited by the GPU. */
    if (gpu_ && fb_ && cfg_.screenshot.empty()) {
        /* Upload only after LVGL actually repainted; otherwise the previous
         * texture is still the correct image. */
        if (overlay_dirty_) {
            {
                static int k = 0;
                if (k < 6) {
                    long opaque = 0;
                    for (size_t i = 0; i < (size_t)w_ * h_; ++i) {
                        if ((fb_[i] >> 24) != 0) ++opaque;
                    }
                    DIAG("overlay upload %d: %ld opaque px", k, opaque);
                    ++k;
                }
            }
            {
                static int once = 0;
                if (once++ == 0) {
                    long lit = 0;
                    for (int y = 18; y < 56; ++y)
                        for (int x = 18; x < 168; ++x)
                            if ((fb_[(size_t)y * stride_ + x] >> 24) != 0) ++lit;
                    DIAG("overlay brand-region lit px = %ld", lit);
                }
            }
            gpu_->set_overlay(fb_, w_, h_, stride_);
            overlay_dirty_ = false;
        }
        if (frame_hook_) frame_hook_(frame_hook_user_);
    }
    /* Only in screenshot mode do we need this software blit path, so a capture
     * is deterministic regardless of the GPU driver. */
    if (cfg_.screenshot.empty()) return;
    if (!tex_) {
        tex_ = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                 w_, h_);
    }
    if (!tex_) return;
    SDL_UpdateTexture(tex_, nullptr, fb_, stride_ * (int)sizeof(uint32_t));
    SDL_RenderClear(ren_);
    SDL_RenderCopy(ren_, tex_, nullptr, nullptr);
    SDL_RenderPresent(ren_);
}

}  // namespace pm
