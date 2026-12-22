/*
 * present.cpp -- C bridge around the GPU presenter.
 *
 * backend.c calls these functions to composite and swap the LVGL framebuffer.
 */
#include "present.h"
#include "../present/present_glass.h"
#include "../present/present_page.h"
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

static bool g_page_slide_dirty = false;
static bool g_page_slide_shown = false;
static float g_page_slide_off = 0.0f;
static int g_page_geom[5] = {-99999, -99999, -1, -1, -1};
static bool g_crt_on = false;
static float g_crt_t = 0.0f;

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
    g_crt_on = false;
    g_crt_t = 0.0f;
    g_presenter->set_crt(0.0f, false);
    g_page_slide_shown = false;
    g_page_slide_off = 0.0f;
    g_page_slide_dirty = false;
    for (int i = 0; i < 5; i++) g_page_geom[i] = -99999;
    fprintf(stderr, "[present] backend: %s\n", g_presenter->name());
    return true;
}

extern "C" void present_destroy(void)
{
    delete g_presenter;
    g_presenter = nullptr;
    g_crt_on = false;
    g_crt_t = 0.0f;
    g_page_slide_shown = false;
    g_page_slide_off = 0.0f;
    g_page_slide_dirty = false;
}

extern "C" bool present_crt_supported(void)
{
    return g_presenter && g_presenter->crt_supported();
}

extern "C" void present_set_crt(bool on, float t)
{
    if (on && !present_crt_supported()) on = false;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    g_crt_on = on;
    g_crt_t = t;
    if (g_presenter) g_presenter->set_crt(g_crt_t, g_crt_on);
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

extern "C" bool present_page_slide_supported(void)
{
    return g_presenter && g_presenter->page_slide_supported();
}

extern "C" void present_page_slide_reset(void)
{
    if (g_presenter) g_presenter->page_slide_reset();
    bool was_shown = g_page_slide_shown;
    g_page_slide_shown = false;
    g_page_slide_off = 0.0f;
    for (int i = 0; i < 5; i++) g_page_geom[i] = -99999;
    if (was_shown) g_page_slide_dirty = true;
}

extern "C" bool present_grid_bg_upload(const uint32_t *fb, int fb_w,
                                       int fb_h, int stride, int x, int y,
                                       int w, int h)
{
    bool ok = g_presenter &&
              g_presenter->page_slide_upload_bg(fb, fb_w, fb_h, stride,
                                                x, y, w, h);
    if (ok && g_page_slide_shown) g_page_slide_dirty = true;
    return ok;
}

extern "C" void present_page_slide_geometry(int x, int y, int w, int h,
                                            int radius)
{
    if (g_page_geom[0] == x && g_page_geom[1] == y &&
        g_page_geom[2] == w && g_page_geom[3] == h &&
        g_page_geom[4] == radius)
        return;
    g_page_geom[0] = x; g_page_geom[1] = y; g_page_geom[2] = w;
    g_page_geom[3] = h; g_page_geom[4] = radius;
    if (g_presenter) g_presenter->page_slide_geometry(x, y, w, h, radius);
    if (g_page_slide_shown) g_page_slide_dirty = true;
}

extern "C" bool present_page_tile_upload(int id, const uint32_t *pixels,
                                         int w, int h, int stride)
{
    return g_presenter &&
           g_presenter->page_tile_upload(id, pixels, w, h, stride);
}

extern "C" void present_page_tile_free(int id)
{
    if (g_presenter) g_presenter->page_tile_free(id);
}

extern "C" bool present_grid_page_set(int offset, const PresentGridTile *tiles,
                                      int count)
{
    return g_presenter &&
           g_presenter->page_tiles_set(offset, tiles, count);
}

extern "C" void present_page_slide_offset(float dx)
{
    if (dx == g_page_slide_off) return;
    g_page_slide_off = dx;
    if (g_presenter) g_presenter->page_slide_offset(dx);
    if (g_page_slide_shown) g_page_slide_dirty = true;
}

extern "C" void present_page_slide_show(bool on)
{
    if (g_presenter) g_presenter->page_slide_show(on);
    if (on == g_page_slide_shown) return;
    g_page_slide_shown = on;
    g_page_slide_dirty = true;
}

extern "C" void present_page_slide_clear(void)
{
    if (g_presenter) g_presenter->page_slide_clear();
    bool was = g_page_slide_shown;
    g_page_slide_shown = false;
    g_page_slide_off = 0.0f;
    if (was) g_page_slide_dirty = true;
}

extern "C" bool present_page_slide_active(void)
{
    return g_presenter && g_presenter->page_slide_active();
}

extern "C" bool present_page_slide_take_dirty(void)
{
    bool d = g_page_slide_dirty;
    g_page_slide_dirty = false;
    return d;
}

extern "C" void present_frame_regions(const uint32_t *fb, int width,
                                      int height, int stride,
                                      const int *rects, int count)
{
    if (!g_presenter || !fb) return;
    g_presenter->begin_frame();

    /* A zero area/rect means nothing changed; the previous overlay texture
     * is still valid. */
    for (int i = 0; i < count; i++) {
        int x = rects[i * 4 + 0], y = rects[i * 4 + 1];
        int rw = rects[i * 4 + 2], rh = rects[i * 4 + 3];
        if (rw <= 0 || rh <= 0) continue;
        if (x == 0 && y == 0 && rw >= width && rh >= height)
            g_presenter->set_overlay(fb, width, height, stride);
        else
            g_presenter->set_overlay_region(fb, width, height, stride, x, y, rw, rh);
    }
    g_presenter->end_frame();
}

extern "C" void present_frame(const uint32_t *fb, int width, int height,
                              int stride, int x, int y, int rw, int rh)
{
    int rc[4] = { x, y, rw, rh };
    present_frame_regions(fb, width, height, stride, rc, (rw > 0 && rh > 0) ? 1 : 0);
}
