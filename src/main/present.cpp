/*
 * present.cpp -- C bridge around the GPU presenter.
 *
 * backend.c calls these functions to composite and swap the LVGL framebuffer.
 */
#include "present.h"
#include "../present/present_glass.h"
#include "../present/present_zoom.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>
#include <string>

extern "C" {

void present_set_preference(const char *renderer);

bool present_create(SDL_Window *window, int width, int height,
                    char *error, size_t error_size);
void present_destroy(void);
bool present_valid(void);
const char *present_backend_name(void);
bool present_wants_vulkan(void);
void present_resize(int width, int height);
void present_frame(const uint32_t *fb, int width, int height, int stride,
                   int x, int y, int rw, int rh);
}

static gpu::Presenter *g_presenter = nullptr;
static gpu::BackendApi g_pref = gpu::BackendApi::Auto;

static gpu::BackendApi parse_pref(const char *name)
{
    if (!name || !*name) return gpu::BackendApi::Auto;
    if (strstr(name, "vulkan") || strstr(name, "Vulkan")) return gpu::BackendApi::Vulkan12;
    if (strstr(name, "gles") || strstr(name, "GLES") ||
        strstr(name, "opengles")) return gpu::BackendApi::OpenGLES30;
    if (strstr(name, "software") || strstr(name, "Software") ||
        strcmp(name, "sw") == 0 || strcmp(name, "sdl") == 0)
        return gpu::BackendApi::Software;
    if (strstr(name, "opengl") || strstr(name, "OpenGL") ||
        strcmp(name, "gl") == 0) return gpu::BackendApi::OpenGL33;
    return gpu::BackendApi::Auto;
}

extern "C" void present_set_preference(const char *renderer)
{
    g_pref = parse_pref(renderer);
}

extern "C" bool present_create(SDL_Window *window, int width, int height,
                               char *error, size_t error_size)
{
    present_destroy();
    std::string err;
    g_presenter = gpu::gpu_create_presenter(g_pref, window, &err);
    if (!g_presenter) {
        if (error && error_size) {
            snprintf(error, error_size, "%s", err.empty() ? "presenter init failed"
                                                          : err.c_str());
        }
        fprintf(stderr, "[present] init failed: %s\n",
                err.empty() ? "unknown" : err.c_str());
        return false;
    }
    if (width > 0 && height > 0) g_presenter->resize(width, height);
    g_presenter->set_fade(1.0f);
    fprintf(stderr, "[present] backend: %s\n", g_presenter->name());
    return true;
}

extern "C" void present_destroy(void)
{
    delete g_presenter;
    g_presenter = nullptr;
}

extern "C" bool present_valid(void) { return g_presenter != nullptr; }

extern "C" const char *present_backend_name(void)
{
    return g_presenter ? g_presenter->name() : "";
}

extern "C" bool present_wants_vulkan(void)
{
    return g_pref == gpu::BackendApi::Vulkan12;
}

extern "C" bool present_wants_software(void)
{
    return g_pref == gpu::BackendApi::Software;
}


extern "C" void present_resize(int width, int height)
{
    if (g_presenter && width > 0 && height > 0) g_presenter->resize(width, height);
}

extern "C" void present_set_reduce_motion(bool on)
{
    if (g_presenter) g_presenter->set_reduce_motion(on);
}

extern "C" void present_set_focus_style(uint32_t rgb1, uint32_t rgb2, bool rainbow)
{
    if (g_presenter) g_presenter->set_focus_style(rgb1, rgb2, rainbow);
}

extern "C" void present_set_focus_rect(int x, int y, int w, int h, int radius, int on)
{
    static int n;
    if (getenv("TGD_RING_DEBUG") && (n++ % 30) == 0)
        fprintf(stderr, "[ring] %d,%d %dx%d r=%d on=%d presenter=%p\n", x, y, w, h, radius, on,
                (void *)g_presenter);
    if (g_presenter) g_presenter->set_focus_rect(x, y, w, h, radius, on != 0);
}

extern "C" bool present_focus_animating(void)
{
    return g_presenter && g_presenter->focus_animating();
}

extern "C" bool present_glass_available(void)
{
    return g_presenter && g_presenter->glass_supported();
}

extern "C" void present_set_wallpaper(const uint32_t *px, int w, int h)
{
    if (g_presenter) g_presenter->set_wallpaper(px, w, h);
}

extern "C" void present_invalidate_wallpaper(void)
{
    if (g_presenter) g_presenter->invalidate_wallpaper();
}

extern "C" void present_set_page(const uint32_t *argb, int w, int h)
{
    if (g_presenter) g_presenter->set_page(argb, w, h);
}

extern "C" void present_clear_page(void)
{
    if (g_presenter) g_presenter->clear_page();
}

extern "C" void present_request_page_capture(void)
{
    if (g_presenter) g_presenter->request_page_capture();
}

extern "C" void present_set_page_live(bool live)
{
    if (g_presenter) g_presenter->set_page_live(live);
}

extern "C" void present_set_page_pass(bool pass)
{
    if (g_presenter) g_presenter->set_page_pass(pass);
}

extern "C" void present_set_glass(const PresentGlass *items, int count)
{
    if (g_presenter) g_presenter->set_glass(items, count);
}

extern "C" bool present_zoom_supported(void)
{
    return g_presenter && g_presenter->zoom_supported();
}

extern "C" bool present_zoom_capture_overlay(void)
{
    return g_presenter && g_presenter->capture_zoom_from_overlay();
}

extern "C" void present_zoom_set_image(const uint8_t *rgba, int w, int h)
{
    if (g_presenter) g_presenter->set_zoom_image(rgba, w, h);
}

extern "C" void present_zoom_set_quad(float x, float y, float w, float h,
                                      float radius, float alpha, bool on)
{
    if (g_presenter) g_presenter->set_zoom_quad(x, y, w, h, radius, alpha, on);
}

extern "C" bool present_zoom_active(void)
{
    return g_presenter && g_presenter->zoom_active();
}

extern "C" void present_zoom_clear(void)
{
    if (g_presenter) {
        g_presenter->set_zoom_quad(0, 0, 0, 0, 0, 0, false);
        g_presenter->set_zoom_image(nullptr, 0, 0);
    }
}

extern "C" bool present_slide_supported(void)
{
    return g_presenter && g_presenter->slide_supported();
}

extern "C" bool present_slide_prepare(int slide_px, int top, int bottom)
{
    return g_presenter && g_presenter->slide_prepare(slide_px, top, bottom);
}

extern "C" void present_slide_set_progress(float t)
{
    if (g_presenter) g_presenter->slide_set_progress(t);
}

extern "C" void present_slide_clear(void)
{
    if (g_presenter) g_presenter->slide_clear();
}

extern "C" bool present_slide_active(void)
{
    return g_presenter && g_presenter->slide_active();
}

extern "C" void present_frame(const uint32_t *fb, int width, int height, int stride,
                              int x, int y, int rw, int rh)
{
    if (!g_presenter || !fb) return;
    g_presenter->begin_frame();

    /* rw/rh == 0 means nothing changed; the overlay texture from the previous
     * frame is still valid. */
    if (rw > 0 && rh > 0) {
        if (x == 0 && y == 0 && rw >= width && rh >= height)
            g_presenter->set_overlay(fb, width, height, stride);
        else
            g_presenter->set_overlay_region(fb, width, height, stride, x, y, rw, rh);
    }
    g_presenter->end_frame();
}
