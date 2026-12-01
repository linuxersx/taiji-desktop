/*
 * presenter_factory.cpp -- backend selection from the app's config.
 *
 * The requested api comes from config.ini (`renderer=opengl|opengles2|
 * vulkan`) via present_set_preference(). An explicit request only tries that
 * backend, so a broken driver is reported instead of silently falling back.
 * Auto (no/invalid preference) tries GLES, then GL, then Vulkan.
 */
#include "present.h"

#include <cstdio>
#include <cstring>

#ifdef PRESENT_HAVE_GL
namespace gpu {
Presenter* gpu_create_presenter_gl(void* sdl_window, std::string* err);
}
#endif
#ifdef PRESENT_HAVE_GLES
namespace gpu {
Presenter* gpu_create_presenter_gles(void* sdl_window, std::string* err);
}
#endif
#if defined(PRESENT_HAVE_VULKAN) && (PRESENT_HAVE_VULKAN == 1)
namespace gpu {
Presenter* gpu_create_presenter_vk(void* sdl_window, std::string* err);
}
#endif

namespace gpu {

Presenter* gpu_create_presenter_soft(void* sdl_window, std::string* err);

Presenter* gpu_create_presenter(BackendApi pref, void* sdl_window, std::string* err)
{
    std::string e_gl, e_gles, e_vk;

    auto try_gl = [&]() -> Presenter* {
#ifdef PRESENT_HAVE_GL
        if (Presenter* p = gpu_create_presenter_gl(sdl_window, &e_gl)) return p;
#endif
        (void)e_gl;
        return nullptr;
    };
    auto try_gles = [&]() -> Presenter* {
#ifdef PRESENT_HAVE_GLES
        if (Presenter* p = gpu_create_presenter_gles(sdl_window, &e_gles)) return p;
#endif
        (void)e_gles;
        return nullptr;
    };
    auto try_vk = [&]() -> Presenter* {
#if defined(PRESENT_HAVE_VULKAN) && (PRESENT_HAVE_VULKAN == 1)
        if (Presenter* p = gpu_create_presenter_vk(sdl_window, &e_vk)) return p;
#endif
        (void)e_vk;
        return nullptr;
    };

    if (pref == BackendApi::OpenGL33) {
        Presenter* p = try_gl();
        if (!p && err) *err = e_gl.empty() ? "OpenGL backend unavailable" : e_gl;
        return p;
    }
    if (pref == BackendApi::Vulkan12) {
        Presenter* p = try_vk();
        if (!p && err) *err = e_vk.empty() ? "Vulkan backend unavailable" : e_vk;
        return p;
    }
    if (pref == BackendApi::OpenGLES30) {
        Presenter* p = try_gles();
        if (!p && err) *err = e_gles.empty() ? "GLES backend unavailable" : e_gles;
        return p;
    }
    if (pref == BackendApi::Software) {
        std::string e_soft;
        Presenter* p = gpu_create_presenter_soft(sdl_window, &e_soft);
        if (!p && err) *err = e_soft.empty() ? "software backend unavailable" : e_soft;
        return p;
    }

    if (Presenter* p = try_gles()) return p;
    if (Presenter* p = try_gl()) return p;
    if (Presenter* p = try_vk()) return p;
    if (err) {
        *err = "no GPU presenter could be initialised: GLES=[" + e_gles +
               "] GL=[" + e_gl + "] Vulkan=[" + e_vk + "]";
    }
    return nullptr;
}

}  // namespace gpu
