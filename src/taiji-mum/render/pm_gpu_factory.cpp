/*
 * pm_gpu_factory.cpp -- backend selection.
 *
 * Availability is decided at build time (see CMakeLists.txt):
 *   PM_HAVE_GL    OpenGL 3.3 core  (desktop Linux, macOS via OpenGL.framework)
 *   PM_HAVE_GLES  OpenGL ES 3.0    (handhelds / Linux via EGL)
 */
#include "pm_gpu.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef PM_HAVE_GL
namespace pm {
GpuRenderer* create_opengl_renderer(void* sdl_window, std::string* err);
}
#endif
#ifdef PM_HAVE_GLES
namespace pm {
GpuRenderer* create_gles_renderer(void* sdl_window, std::string* err);
}
#endif
#if defined(PM_HAVE_VULKAN) && (PM_HAVE_VULKAN == 1)
namespace pm {
GpuRenderer* create_vulkan_renderer(void* sdl_window, std::string* err);
}
#endif

namespace pm {

GpuRenderer* create_gpu_renderer(GpuApi pref, void* sdl_window, std::string* err)
{
    std::string e1, e2, e3;

    /* PM_GPU=gl|gles forces one backend; it is how the handheld path is tested
     * on a desktop machine that also has desktop GL. */
    if (const char* want = std::getenv("PM_GPU")) {
        if (std::strcmp(want, "gles") == 0) pref = GpuApi::OpenGLES30;
        else if (std::strcmp(want, "gl") == 0) pref = GpuApi::OpenGL33;
        else if (std::strcmp(want, "vulkan") == 0) pref = GpuApi::Vulkan12;
    }

    auto try_gl = [&]() -> GpuRenderer* {
#ifdef PM_HAVE_GL
        if (GpuRenderer* r = create_opengl_renderer(sdl_window, &e1)) return r;
#endif
        (void)e1;
        return nullptr;
    };
    auto try_gles = [&]() -> GpuRenderer* {
#ifdef PM_HAVE_GLES
        if (GpuRenderer* r = create_gles_renderer(sdl_window, &e2)) return r;
#endif
        (void)e2;
        return nullptr;
    };
    auto try_vk = [&]() -> GpuRenderer* {
#if defined(PM_HAVE_VULKAN) && (PM_HAVE_VULKAN == 1)
        if (GpuRenderer* r = create_vulkan_renderer(sdl_window, &e3)) return r;
#endif
        (void)e3;
        return nullptr;
    };

    if (pref == GpuApi::OpenGL33) {
        GpuRenderer* r = try_gl();
        if (!r && err) *err = e1.empty() ? "OpenGL backend unavailable" : e1;
        return r;
    }
    if (pref == GpuApi::Vulkan12) {
        GpuRenderer* r = try_vk();
        if (!r && err) *err = e3.empty() ? "Vulkan backend unavailable" : e3;
        return r;
    }
    if (pref == GpuApi::OpenGLES30) {
        GpuRenderer* r = try_gles();
        if (!r && err) *err = e2.empty() ? "GLES backend unavailable" : e2;
        return r;
    }

    /* Auto: OpenGL ES is the default on handhelds; desktop GL is only a
     * fallback (PM_GPU=gl still forces it for debugging). */
    if (GpuRenderer* r = try_gles()) return r;
    if (GpuRenderer* r = try_gl()) return r;
    if (err) *err = "no GPU backend could be initialised: GLES=[" + e2 + "] GL=[" + e1 + "]";
    return nullptr;
}

}  // namespace pm
