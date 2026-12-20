/*
 * presenter_soft.cpp -- SDL software presenter (last-resort compatibility).
 *
 * Uploads the LVGL ARGB framebuffer into an SDL streaming texture and blits
 * it with the SDL_RENDERER_SOFTWARE renderer.  No GPU context is required.
 */
#include "present.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace gpu {
namespace {

class SoftwarePresenter final : public Presenter {
public:
    explicit SoftwarePresenter(void *window) : window_((SDL_Window *)window)
    {
        if (!window_) { err_ = "no window"; return; }
        renderer_ = SDL_CreateRenderer(window_, SDL_SOFTWARE_RENDERER);
        if (!renderer_) { err_ = SDL_GetError(); return; }
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    }

    ~SoftwarePresenter() override
    {
        if (texture_) SDL_DestroyTexture(texture_);
        if (renderer_) SDL_DestroyRenderer(renderer_);
    }

    bool ok() const { return renderer_ != nullptr; }

    const char *name() const override
    {
        return renderer_ ? "Software (SDL)" : "Software (unavailable)";
    }
    BackendApi api() const override { return BackendApi::Software; }

    bool resize(int width, int height) override
    {
        if (!renderer_ || width <= 0 || height <= 0) return false;
        if (texture_) { SDL_DestroyTexture(texture_); texture_ = nullptr; }
        texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888,
                                     SDL_TEXTUREACCESS_STREAMING, width, height);
        width_ = width;
        height_ = height;
        region_ = false;
        return texture_ != nullptr;
    }

    void begin_frame() override {}

    void set_overlay(const uint32_t *argb, int w, int h, int stride) override
    {
        overlay_ = argb;
        ow_ = w; oh_ = h; ostride_ = stride;
        region_ = false;
    }

    void set_overlay_region(const uint32_t *argb, int w, int h, int stride,
                            int x, int y, int rw, int rh) override
    {
        overlay_ = argb;
        ow_ = w; oh_ = h; ostride_ = stride;
        rx_ = x; ry_ = y; rw_ = rw; rh_ = rh;
        region_ = true;
    }

    void set_fade(float f) override { fade_ = f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f); }

    void set_reduce_motion(bool on) override { reduce_motion_ = on; }
    void set_focus_rect(int x, int y, int w, int h, int radius, bool on) override
    {
        fx_ = x; fy_ = y; fw_ = w; fh_ = h; fradius_ = radius;
        focus_ = on;
    }

    void end_frame() override
    {
        if (!renderer_ || !texture_ || !overlay_) return;
        if (region_) {
            SDL_Rect r = { rx_, ry_, rw_, rh_ };
            const uint8_t *px = (const uint8_t *)overlay_ +
                (size_t)ry_ * (size_t)ostride_ * 4u + (size_t)rx_ * 4u;
            SDL_UpdateTexture(texture_, &r, px, ostride_ * 4);
        } else {
            SDL_UpdateTexture(texture_, nullptr, overlay_, ostride_ * 4);
        }
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
        SDL_RenderClear(renderer_);
        SDL_SetTextureAlphaMod(texture_, (Uint8)(fade_ * 255.0f + 0.5f));
        SDL_RenderTexture(renderer_, texture_, nullptr, nullptr);
        if (focus_) {
            /* Rainbow-ish cycling border to match the GPU focus frame. */
            float phase = reduce_motion_
                              ? 0.0f
                              : (float)(SDL_GetTicks() % 2400) / 2400.0f;
            for (int i = 0; i < 3; ++i) {
                float h = fmodf(phase + (float)i * 0.05f, 1.0f);
                float r = fabsf(h * 6.0f - 3.0f) - 1.0f;
                float g = 2.0f - fabsf(h * 6.0f - 2.0f);
                float b = 2.0f - fabsf(h * 6.0f - 4.0f);
                r = r < 0 ? 0 : (r > 1 ? 1 : r);
                g = g < 0 ? 0 : (g > 1 ? 1 : g);
                b = b < 0 ? 0 : (b > 1 ? 1 : b);
                SDL_SetRenderDrawColor(renderer_, (Uint8)(r * 255),
                                       (Uint8)(g * 255), (Uint8)(b * 255), 255);
                SDL_Rect rct = { fx_ + i, fy_ + i, fw_ - i * 2, fh_ - i * 2 };
                if (rct.w > 0 && rct.h > 0) { SDL_FRect fr = {(float)rct.x, (float)rct.y, (float)rct.w, (float)rct.h}; SDL_RenderRect(renderer_, &fr); }
            }
        }
        SDL_RenderPresent(renderer_);
    }

    double last_cpu_ms() const override { return 0.0; }
    const std::string &error() const override { return err_; }

private:
    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
    SDL_Texture *texture_ = nullptr;
    const uint32_t *overlay_ = nullptr;
    int width_ = 0, height_ = 0;
    int ow_ = 0, oh_ = 0, ostride_ = 0;
    int rx_ = 0, ry_ = 0, rw_ = 0, rh_ = 0;
    bool region_ = false;
    float fade_ = 1.0f;
    int fx_ = 0, fy_ = 0, fw_ = 0, fh_ = 0, fradius_ = 0;
    bool focus_ = false;
    bool reduce_motion_ = false;
    std::string err_;
};

}  // namespace

Presenter *gpu_create_presenter_soft(void *sdl_window, std::string *err)
{
    SoftwarePresenter *p = new SoftwarePresenter(sdl_window);
    if (!p->ok()) {
        if (err) *err = p->error();
        delete p;
        return nullptr;
    }
    return p;
}

}  // namespace gpu
