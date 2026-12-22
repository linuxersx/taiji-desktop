/*
 * present.h -- GPU presenter interface for the LVGL layer.
 *
 * The application draws its whole UI into an ARGB8888 framebuffer; this
 * interface uploads that framebuffer as a texture and composites it
 * full-screen on the window through one of three GPU backends:
 *
 *   presenter_gl.cpp    OpenGL 3.3 core  (desktop Linux, macOS)
 *   presenter_gles.cpp  OpenGL ES 3.0    (ARM handhelds)
 *   presenter_vk.cpp    Vulkan 1.1       (Mali-G52/G76, Adreno 6xx)
 *
 * The backend is chosen from the app's config (`renderer=opengl|opengles2|
 * vulkan`) at startup. There is no 3D scene: presenters only upload the UI
 * overlay and draw the focus frame.
 */
#ifndef PRESENT_H
#define PRESENT_H

#include <cstdint>
#include <string>

#include "present_glass.h"
#include "present_page.h"

namespace gpu {

enum class BackendApi { Auto, OpenGL33, OpenGLES30, Vulkan12, Software };

class Presenter {
public:
    virtual ~Presenter() = default;

    /* Backend identity, e.g. "GL 3.3 / Mesa" or "GLES 3.0". */
    virtual const char* name() const = 0;
    virtual BackendApi api() const = 0;

    virtual bool resize(int width, int height) = 0;

    /* Start a frame (nothing to clear yet; end_frame does the work). */
    virtual void begin_frame() = 0;

    /* Upload the LVGL framebuffer (ARGB8888, top-down, `stride` px per row)
     * and composite it full-screen in end_frame(). */
    virtual void set_overlay(const uint32_t* argb, int w, int h, int stride) = 0;

    /* Same, but only the (x, y, rw, rh) sub-rect changed. */
    virtual void set_overlay_region(const uint32_t* argb, int w, int h, int stride,
                                    int x, int y, int rw, int rh)
    {
        (void)x;
        (void)y;
        (void)rw;
        (void)rh;
        set_overlay(argb, w, h, stride);
    }

    /* Multiplies the final frame (0 = black); used for fade-ins. */
    virtual void set_fade(float f) = 0;

    /* CRT-style screen-off collapse (t 0..1, on=false resets). */
    virtual bool crt_supported() const { return false; }
    virtual void set_crt(float t, bool on) { (void)t; (void)on; }

    /* Flowing focus ring: conic rainbow border around (x, y, w, h) in the
     * LVGL coordinate space (top-left origin). */
    virtual void set_focus_rect(int x, int y, int w, int h, int radius, bool on) = 0;
    /* Freeze the flowing rainbow hue and focus-frame sliding (Reduce motion). */
    virtual void set_reduce_motion(bool on) { (void)on; }
    /* Two-colour focus gradient (iiSU style) or classic flowing rainbow. */
    virtual void set_focus_style(uint32_t rgb1, uint32_t rgb2, bool rainbow)
    {
        (void)rgb1; (void)rgb2; (void)rainbow;
    }
    /* True while a focus-frame move animation is still running. */
    virtual bool focus_animating() const { return false; }

    /* Optional presenter-side glass layer.  Backends that cannot draw it
     * leave the defaults and the app keeps its own material. */
    virtual bool glass_supported() const { return false; }
    virtual void set_wallpaper(const uint32_t* px, int w, int h)
    {
        (void)px; (void)w; (void)h;
    }
    virtual void invalidate_wallpaper() {}
    virtual void set_page(const uint32_t* argb, int w, int h) { (void)argb; (void)w; (void)h; }
    virtual void clear_page() {}
    virtual void request_page_capture() {}
    virtual void set_page_live(bool live) { (void)live; }
    virtual void set_page_pass(bool pass) { (void)pass; }
    virtual void set_glass(const PresentGlass* items, int count)
    {
        (void)items; (void)count;
    }

    /* Optional presenter-side zoom quad used by the multitask transition.
     * Backends without it leave zoom_supported() false and the UI falls back
     * to its in-LVGL overlay animation. */
    virtual bool zoom_supported() const { return false; }
    /* Snapshot the current overlay texture into the zoom texture (GPU copy,
     * no PNG decode/upload) for the overview shrink. */
    virtual bool capture_zoom_from_overlay() { return false; }
    virtual void set_zoom_image(const uint8_t* rgba, int w, int h)
    {
        (void)rgba; (void)w; (void)h;
    }
    virtual void set_zoom_quad(float x, float y, float w, float h,
                               float radius, float alpha, bool on)
    {
        (void)x; (void)y; (void)w; (void)h;
        (void)radius; (void)alpha; (void)on;
    }
    virtual bool zoom_active() const { return false; }

    /* Presenter-side horizontal slide between two full UI frames (multitask
     * focus switch).  The new frame is uploaded as usual; the previous frame
     * is copied once and the card band is shifted on the GPU. */
    virtual bool slide_supported() const { return false; }
    virtual bool slide_prepare(int slide_px, int top, int bottom)
    {
        (void)slide_px; (void)top; (void)bottom;
        return false;
    }
    virtual void slide_set_progress(float t) { (void)t; }
    virtual void slide_clear() {}
    virtual bool slide_active() const { return false; }

    /* GPU-composited tiled home grid.  The presenter keeps a static panel
     * background and per-tile textures; pages are lightweight placement
     * lists translated horizontally while dragging. */
    virtual bool page_slide_supported() const { return false; }
    virtual void page_slide_reset() {}
    virtual bool page_slide_upload_bg(const uint32_t* fb, int fb_w, int fb_h,
                                      int stride, int x, int y, int w, int h)
    {
        (void)fb; (void)fb_w; (void)fb_h; (void)stride;
        (void)x; (void)y; (void)w; (void)h;
        return false;
    }
    virtual void page_slide_geometry(int x, int y, int w, int h, int radius)
    {
        (void)x; (void)y; (void)w; (void)h; (void)radius;
    }
    virtual bool page_tile_upload(int id, const uint32_t* pixels, int w, int h,
                                  int stride)
    {
        (void)id; (void)pixels; (void)w; (void)h; (void)stride;
        return false;
    }
    virtual void page_tile_free(int id) { (void)id; }
    virtual bool page_tiles_set(int offset, const PresentGridTile* tiles,
                                int count)
    {
        (void)offset; (void)tiles; (void)count;
        return false;
    }
    virtual void page_slide_offset(float dx) { (void)dx; }
    virtual void page_slide_show(bool on) { (void)on; }
    virtual void page_slide_clear() {}
    virtual bool page_slide_active() const { return false; }

    /* Submit the frame: composite the overlay, then swap/present. */
    virtual void end_frame() = 0;

    virtual double last_cpu_ms() const = 0;
    virtual const std::string& error() const = 0;
};

/* Create a presenter for the requested backend. Returns nullptr and fills
 * `err` when that backend cannot be initialised; it does not silently fall
 * back, so the caller can report which backend failed. */
Presenter* gpu_create_presenter(BackendApi pref, void* sdl_window, std::string* err);
Presenter* gpu_create_presenter_soft(void* sdl_window, std::string* err);

/* Which backends were compiled in. */
bool gpu_has_opengl();
bool gpu_has_gles();
bool gpu_has_vulkan();

}  // namespace gpu

#endif /* PRESENT_H */
