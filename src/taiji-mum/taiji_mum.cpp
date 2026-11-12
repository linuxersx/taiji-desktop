// SPDX-License-Identifier: GPL-3.0-or-later
#include "taiji_mum.h"
#include "pm_gpu.h"
#include "pm_stage.h"

#include <cstdio>
#include <cstring>
#include <string>

struct TaijiMum {
    pm::GpuRenderer *gpu = nullptr;
    pm::Stage stage;
    bool enabled = false;
    char gpu_name[128] = {0};
};

TaijiMum *taiji_mum_create(SDL_Window *window, int width, int height,
                           const char *data_dir, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    if (!window) return nullptr;
    TaijiMum *m = new TaijiMum();
    std::string err;
    m->gpu = pm::create_gpu_renderer(pm::GpuApi::Auto, window, &err);
    if (!m->gpu) {
        if (error) std::snprintf(error, error_size, "%s", err.empty() ? "no GPU backend" : err.c_str());
        delete m;
        return nullptr;
    }
    std::snprintf(m->gpu_name, sizeof(m->gpu_name), "%s", m->gpu->name());
    m->stage.set_gpu(m->gpu);
    m->stage.resize(width, height);
    if (data_dir && *data_dir) m->stage.load_models(data_dir);
    m->stage.set_picker(true, 0);
    m->stage.set_enabled(false);
    return m;
}

void taiji_mum_destroy(TaijiMum *m)
{
    delete m;
}

bool taiji_mum_valid(const TaijiMum *m)
{
    return m && m->gpu;
}

const char *taiji_mum_gpu_name(const TaijiMum *m)
{
    return m ? m->gpu_name : "";
}

void taiji_mum_resize(TaijiMum *m, int width, int height)
{
    if (!m || !m->gpu) return;
    m->gpu->resize(width, height);
    m->stage.resize(width, height);
}

void taiji_mum_set_enabled(TaijiMum *m, bool enabled)
{
    if (!m) return;
    m->enabled = enabled;
    m->stage.set_enabled(enabled);
}

void taiji_mum_set_picker(TaijiMum *m, bool on, int index)
{
    if (!m) return;
    m->stage.set_picker(on, index);
}

void taiji_mum_set_theme_accent(TaijiMum *m, uint32_t accent, uint32_t accent2)
{
    if (!m) return;
    pm::StageTheme t;
    t.accent = accent;
    t.accent2 = accent2;
    m->stage.set_theme(t);
}

void taiji_mum_update(TaijiMum *m, double dt)
{
    if (!m || !m->enabled) return;
    m->stage.update(dt, 0.0f, 0.0f);
}

void taiji_mum_present(TaijiMum *m, const uint32_t *overlay, int width,
                       int height, int stride)
{
    if (!m || !m->gpu) return;
    if (!m->enabled) {
        m->stage.set_enabled(false);
    }
    if (overlay && width > 0 && height > 0)
        m->gpu->set_overlay(overlay, width, height, stride);
    m->stage.render();
}
