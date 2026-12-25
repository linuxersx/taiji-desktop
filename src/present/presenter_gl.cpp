/*
 * presenter_gl.cpp -- minimal 2D UI presenter for OpenGL 3.3 core.
 *
 * Only the LVGL framebuffer is uploaded and composited, plus the flowing
 * rainbow focus frame. No scene targets, no bloom, no lights.
 */
#include "present.h"

#include <SDL3/SDL.h>

#ifdef __APPLE__
#ifndef GL_SILENCE_DEPRECATION
#define GL_SILENCE_DEPRECATION
#endif
#include <OpenGL/gl3.h>
#else
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <GL/glcorearb.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace gpu {
namespace {

const char* kVS = R"GLSL(
#version 330 core
out vec2 v_uv;
void main()
{
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

const char* kFS = R"GLSL(
#version 330 core
in vec2 v_uv;
uniform sampler2D u_overlay;
uniform float u_fade;
uniform vec2 u_size;
uniform vec4 u_focus;
uniform float u_focus_on;
uniform float u_phase;
uniform float u_focus_r;
uniform vec3 u_focus_c1;
uniform vec3 u_focus_c2;
uniform float u_focus_rainbow;
uniform float u_crt_on;
uniform float u_crt_t;
out vec4 o_color;

vec3 hsv2rgb(vec3 c)
{
    vec3 p = abs(fract(c.xxx + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}

void main()
{
    if (u_crt_on > 0.5) {
        float t = clamp(u_crt_t, 0.0, 1.0);
        float sx = 1.0, sy = 1.0, bright = 1.0, fadeout = 1.0;
        if (t < 0.58) {
            float k = t / 0.58;
            sy = mix(1.0, 0.014, pow(k, 1.8));
            sx = 1.0;
            bright = 1.0 + 1.6 * k * k;
        } else if (t < 0.86) {
            float k = (t - 0.58) / 0.28;
            sy = mix(0.014, 0.010, k);
            sx = mix(1.0, 0.012, k * k);
            bright = mix(2.6, 3.8, k);
        } else {
            float k = (t - 0.86) / 0.14;
            sy = 0.010;
            sx = 0.012;
            bright = 3.8;
            fadeout = 1.0 - clamp(k, 0.0, 1.0);
        }
        vec2 src = (v_uv - 0.5) / vec2(max(sx, 0.001), max(sy, 0.001)) + 0.5;
        vec2 suv = vec2(src.x, 1.0 - src.y);
        vec4 cu = texture(u_overlay, clamp(suv, 0.0, 1.0));
        float inside = step(0.0, src.x) * step(src.x, 1.0) *
                       step(0.0, src.y) * step(src.y, 1.0);
        vec3 col = cu.rgb * cu.a * bright;
        col = mix(col, vec3(1.0), clamp((bright - 1.0) * 0.18, 0.0, 0.85));
        col *= inside * fadeout;
        vec2 p = v_uv - 0.5;
        float dx = abs(p.x) / max(sx * 0.5, 0.004);
        float dy = abs(p.y) / max(sy * 0.5, 0.004);
        float core = exp(-(dx * dx * 0.55 + dy * dy * 0.55));
        float line_glow = exp(-(p.y * p.y) / max(sy * sy * 5.0, 1e-7)) *
                          (1.0 - smoothstep(sx * 0.5, sx * 0.5 + 0.035, abs(p.x)));
        float glow_amt = 0.35 + 0.40 * clamp(bright * 0.25, 0.0, 1.0);
        col += vec3(0.72, 0.86, 1.0) *
               (0.34 * line_glow + 0.28 * core) * glow_amt * fadeout;
        o_color = vec4(clamp(col, 0.0, 1.0) * u_fade, 1.0 * u_fade);
        return;
    }
    vec4 ui = texture(u_overlay, vec2(v_uv.x, 1.0 - v_uv.y));
    /* LVGL stores straight (non-premultiplied) ARGB.  Keep the surface alpha:
     * transparent desktop pixels must let the compositor wallpaper show
     * through instead of being flattened to opaque black. */
    vec3 c = ui.rgb * ui.a;
    float out_a = ui.a;

    if (u_focus_on > 0.5) {
        vec2 p = vec2(v_uv.x * u_size.x, (1.0 - v_uv.y) * u_size.y);
        float inset = 3.0;
        vec2 ctr = u_focus.xy + u_focus.zw * 0.5;
        vec2 half_sz = max(u_focus.zw * 0.5 - vec2(inset), vec2(1.0));
        float radius = min(u_focus_r - inset + 1.0, min(half_sz.x, half_sz.y));
        float half_w = 2.4;
        float cov = 0.0;
        for (int sy = 0; sy < 2; sy++) {
            for (int sx = 0; sx < 2; sx++) {
                vec2 q = abs(p + vec2(float(sx), float(sy)) * 0.5 - 0.25 - ctr) -
                         half_sz + vec2(radius);
                float sd = length(max(q, vec2(0.0))) +
                           min(max(q.x, q.y), 0.0) - radius;
                cov += 1.0 - smoothstep(half_w - 0.5, half_w + 0.5, abs(sd));
            }
        }
        float band = cov * 0.25;
        if (band > 0.001) {
            float ang = atan(p.y - ctr.y, p.x - ctr.x);
            vec3 ring_col;
            if (u_focus_rainbow > 0.5) {
                float hue = fract(ang / 6.2831853 + u_phase);
                ring_col = hsv2rgb(vec3(hue, 0.9, 1.0));
            } else {
                float t = 0.5 + 0.5 * sin(ang + u_phase * 6.2831853);
                ring_col = mix(u_focus_c1, u_focus_c2, t);
            }
            c = mix(c, ring_col, band * 0.97);
            /* The ring must stay visible even when it wraps a transparent
             * region of the desktop. */
            out_a = max(out_a, band * 0.97);
        }
    }
    o_color = vec4(c * u_fade, out_a * u_fade);
}
)GLSL";

GLuint compile(GLenum type, const char* src, std::string* err)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        *err = std::string("GL shader compile failed: ") + log;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

class GL33Presenter final : public Presenter {
public:
    explicit GL33Presenter(SDL_Window* win) : win_(win) {}
    ~GL33Presenter() override { release(); }

    bool init(std::string* err)
    {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        ctx_ = SDL_GL_CreateContext(win_);
        if (!ctx_) {
            *err = std::string("SDL_GL_CreateContext: ") + SDL_GetError();
            return false;
        }
        SDL_GL_MakeCurrent(win_, ctx_);
        SDL_GL_SetSwapInterval(1);

        GLuint vs = compile(GL_VERTEX_SHADER, kVS, err);
        GLuint fs = vs ? compile(GL_FRAGMENT_SHADER, kFS, err) : 0;
        if (!vs || !fs) {
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
            return false;
        }
        prog_ = glCreateProgram();
        glAttachShader(prog_, vs);
        glAttachShader(prog_, fs);
        glLinkProgram(prog_);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint linked = 0;
        glGetProgramiv(prog_, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[2048] = {0};
            glGetProgramInfoLog(prog_, sizeof(log), nullptr, log);
            *err = std::string("GL link failed: ") + log;
            return false;
        }
        glGenVertexArrays(1, &vao_);
        const char* renderer = (const char*)glGetString(GL_RENDERER);
        const char* version = (const char*)glGetString(GL_VERSION);
        name_ = std::string("GL ") + (version ? version : "?") + " / " +
                (renderer ? renderer : "?");
        return true;
    }

    const char* name() const override { return name_.c_str(); }
    BackendApi api() const override { return BackendApi::OpenGL33; }
    bool resize(int w, int h) override { w_ = w; h_ = h; return true; }

    void begin_frame() override {}

    void set_overlay(const uint32_t* argb, int w, int h, int stride) override
    {
        set_overlay_region(argb, w, h, stride, 0, 0, w, h);
    }

    void set_overlay_region(const uint32_t* argb, int w, int h, int stride,
                            int x, int y, int rw, int rh) override
    {
        /* Glass UVs are normalized by the UI framebuffer size.  A fullscreen
         * window may never emit a resize event, so keep these in sync here. */
        w_ = w;
        h_ = h;
        if (!argb || w <= 0 || h <= 0) return;
        if (stride <= 0) stride = w;
        bool fresh = false;
        if (!tex_ || tex_w_ != w || tex_h_ != h) {
            if (tex_) glDeleteTextures(1, &tex_);
            glGenTextures(1, &tex_);
            glBindTexture(GL_TEXTURE_2D, tex_);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA,
                         GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
            tex_w_ = w;
            tex_h_ = h;
            fresh = true;
        }
        int dx = x, dy = y, dw = rw, dh = rh;
        if (fresh) { dx = 0; dy = 0; dw = w; dh = h; }
        if (dx < 0) { dw += dx; dx = 0; }
        if (dy < 0) { dh += dy; dy = 0; }
        if (dx + dw > w) dw = w - dx;
        if (dy + dh > h) dh = h - dy;
        has_overlay_ = true;
        if (dw <= 0 || dh <= 0) return;
        glBindTexture(GL_TEXTURE_2D, tex_);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
        glTexSubImage2D(GL_TEXTURE_2D, 0, dx, dy, dw, dh, GL_BGRA,
                        GL_UNSIGNED_BYTE,
                        argb + (size_t)dy * (size_t)stride + (size_t)dx);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    void set_fade(float f) override { fade_ = std::max(0.0f, std::min(1.0f, f)); }
    bool crt_supported() const override { return true; }
    void set_crt(float t, bool on) override
    {
        crt_on_ = on;
        crt_t_ = std::max(0.0f, std::min(1.0f, t));
    }

    void set_reduce_motion(bool on) override { reduce_motion_ = on; }
    void set_focus_style(uint32_t rgb1, uint32_t rgb2, bool rainbow) override
    {
        focus_c1_[0] = (float)((rgb1 >> 16) & 0xFF) / 255.0f;
        focus_c1_[1] = (float)((rgb1 >> 8) & 0xFF) / 255.0f;
        focus_c1_[2] = (float)(rgb1 & 0xFF) / 255.0f;
        focus_c2_[0] = (float)((rgb2 >> 16) & 0xFF) / 255.0f;
        focus_c2_[1] = (float)((rgb2 >> 8) & 0xFF) / 255.0f;
        focus_c2_[2] = (float)(rgb2 & 0xFF) / 255.0f;
        focus_rainbow_ = rainbow;
    }
    void set_focus_rect(int x, int y, int w, int h, int radius, bool on) override
    {
        focus_target_[0] = (float)x; focus_target_[1] = (float)y;
        focus_target_[2] = (float)w; focus_target_[3] = (float)h;
        focus_target_r_ = (float)radius;
        focus_target_on_ = on && w > 4 && h > 4;
        if (!focus_target_on_) {
            focus_on_ = false;
            return;
        }
        if (reduce_motion_ || !focus_on_) {
            for (int i = 0; i < 4; i++) focus_[i] = focus_target_[i];
            focus_r_ = focus_target_r_;
            focus_on_ = true;
        }
    }

    void end_frame() override
    {
        Uint64 t0 = SDL_GetPerformanceCounter();
        int dw = 0, dh = 0;
        SDL_GetWindowSizeInPixels(win_, &dw, &dh);
        if (dw <= 0 || dh <= 0) { dw = w_; dh = h_; }
        glViewport(0, 0, dw, dh);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        /* Alpha 0 matters for SDL_WINDOW_TRANSPARENT: the compositor owns
         * the desktop and blends this surface over its wallpaper layer. */
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        if (has_overlay_) {
            uint32_t now_ms = SDL_GetTicks();
            float dt = (float)(now_ms - last_anim_ms_);
            last_anim_ms_ = now_ms;
            if (!focus_target_on_) {
                focus_on_ = false;
            } else if (reduce_motion_) {
                for (int i = 0; i < 4; i++) focus_[i] = focus_target_[i];
                focus_r_ = focus_target_r_;
                focus_on_ = true;
            } else {
                float dx = focus_target_[0] - focus_[0];
                float dy = focus_target_[1] - focus_[1];
                if (dx * dx + dy * dy > 300.0f * 300.0f) {
                    for (int i = 0; i < 4; i++) focus_[i] = focus_target_[i];
                    focus_r_ = focus_target_r_;
                } else {
                    float k = dt * 0.020f;
                    if (k > 1.0f) k = 1.0f;
                    for (int i = 0; i < 4; i++)
                        focus_[i] += (focus_target_[i] - focus_[i]) * k;
                    focus_r_ += (focus_target_r_ - focus_r_) * k;
                }
                focus_on_ = true;
            }
            glUseProgram(prog_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, tex_);
            glUniform1i(glGetUniformLocation(prog_, "u_overlay"), 0);
            glUniform1f(glGetUniformLocation(prog_, "u_fade"), fade_);
            glUniform2f(glGetUniformLocation(prog_, "u_size"),
                        (float)dw, (float)dh);
            /* Scale framebuffer-space focus coords to the drawable pixels;
             * see presenter_gles.cpp. */
            float fsx = (tex_w_ > 0) ? (float)dw / (float)tex_w_ : 1.0f;
            float fsy = (tex_h_ > 0) ? (float)dh / (float)tex_h_ : 1.0f;
            float frs = fsx < fsy ? fsx : fsy;
            glUniform4f(glGetUniformLocation(prog_, "u_focus"),
                        focus_[0] * fsx, focus_[1] * fsy,
                        focus_[2] * fsx, focus_[3] * fsy);
            glUniform1f(glGetUniformLocation(prog_, "u_focus_on"),
                        focus_on_ ? 1.0f : 0.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_focus_r"),
                        focus_r_ * frs);
            double now = (double)SDL_GetTicks() / 1000.0;
            glUniform1f(glGetUniformLocation(prog_, "u_phase"),
                        reduce_motion_ ? 0.0f
                            : (float)(now * 0.35 - (long)(now * 0.35)));
            glUniform3f(glGetUniformLocation(prog_, "u_focus_c1"),
                        focus_c1_[0], focus_c1_[1], focus_c1_[2]);
            glUniform3f(glGetUniformLocation(prog_, "u_focus_c2"),
                        focus_c2_[0], focus_c2_[1], focus_c2_[2]);
            glUniform1f(glGetUniformLocation(prog_, "u_focus_rainbow"),
                        focus_rainbow_ ? 1.0f : 0.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_crt_on"),
                        crt_on_ ? 1.0f : 0.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_crt_t"), crt_t_);
            glBindVertexArray(vao_);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindVertexArray(0);
        }
        glFlush();
        SDL_GL_SwapWindow(win_);
        last_ms_ = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 /
                   (double)SDL_GetPerformanceFrequency();
    }

    double last_cpu_ms() const override { return last_ms_; }
    const std::string& error() const override { return err_; }

private:
    void release()
    {
        if (tex_) { glDeleteTextures(1, &tex_); tex_ = 0; }
        if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
        if (prog_) { glDeleteProgram(prog_); prog_ = 0; }
        if (ctx_) { SDL_GL_DestroyContext(ctx_); ctx_ = nullptr; }
    }

    SDL_Window* win_ = nullptr;
    SDL_GLContext ctx_ = nullptr;
    GLuint prog_ = 0, vao_ = 0, tex_ = 0;
    int tex_w_ = 0, tex_h_ = 0;
    int w_ = 0, h_ = 0;
    bool has_overlay_ = false;
    float fade_ = 1.0f;
    bool crt_on_ = false;
    float crt_t_ = 0.0f;
    float focus_[4] = {0, 0, 0, 0};
    float focus_target_[4] = {0, 0, 0, 0};
    float focus_r_ = 8.0f;
    float focus_target_r_ = 8.0f;
    bool focus_on_ = false;
    bool focus_target_on_ = false;
    bool reduce_motion_ = false;
    float focus_c1_[3] = {0.388f, 0.847f, 1.0f};
    float focus_c2_[3] = {0.698f, 0.482f, 1.0f};
    bool focus_rainbow_ = true;
    uint32_t last_anim_ms_ = 0;
    double last_ms_ = 0.0;
    std::string name_;
    std::string err_;
};

}  // namespace

bool gpu_has_opengl() { return true; }

Presenter* gpu_create_presenter_gl(void* sdl_window, std::string* err)
{
    auto* r = new GL33Presenter(static_cast<SDL_Window*>(sdl_window));
    if (!r->init(err)) {
        delete r;
        return nullptr;
    }
    return r;
}

}  // namespace gpu
