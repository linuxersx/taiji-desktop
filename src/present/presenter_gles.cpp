/*
 * presenter_gles.cpp -- minimal 2D UI presenter for OpenGL ES 3.0.
 *
 * The desktop no longer renders a 3D scene: this backend only uploads the
 * LVGL framebuffer as a texture, draws it full-screen and overlays the
 * flowing rainbow focus frame. No FBOs, no bloom, no lights.
 */
#include "present.h"

#if !defined(PRESENT_HAVE_GLES) || (PRESENT_HAVE_GLES == 0)
namespace gpu {
bool gpu_has_gles() { return false; }
Presenter* gpu_create_presenter_gles(void*, std::string*) { return nullptr; }
}  // namespace gpu
#else

#include <SDL.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace gpu {
namespace {

const char* kVS = R"GLSL(
#version 300 es
out vec2 v_uv;
void main()
{
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

const char* kFS = R"GLSL(
#version 300 es
precision highp float;
in vec2 v_uv;
uniform sampler2D u_overlay;
uniform float u_fade;
uniform vec2 u_size;
uniform vec4 u_focus;
uniform float u_focus_on;
uniform float u_phase;
uniform float u_focus_r;
out vec4 o_color;

vec3 hsv2rgb(vec3 c)
{
    vec3 p = abs(fract(c.xxx + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}

void main()
{
    vec4 ui = texture(u_overlay, vec2(v_uv.x, 1.0 - v_uv.y));
    vec3 c = ui.rgb * ui.a;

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
            float hue = fract(ang / 6.2831853 + u_phase);
            c = mix(c, hsv2rgb(vec3(hue, 0.9, 1.0)), band * 0.97);
        }
    }
    o_color = vec4(c * u_fade, 1.0);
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
        *err = std::string("GLES shader compile failed: ") + log;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

class GLESPresenter final : public Presenter {
public:
    explicit GLESPresenter(SDL_Window* win) : win_(win) {}
    ~GLESPresenter() override { release(); }

    bool init(std::string* err)
    {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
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
            *err = std::string("GLES link failed: ") + log;
            return false;
        }
        glGenVertexArrays(1, &vao_);
        const char* renderer = (const char*)glGetString(GL_RENDERER);
        const char* version = (const char*)glGetString(GL_VERSION);
        name_ = std::string("GLES ") + (version ? version : "?") + " / " +
                (renderer ? renderer : "?");
        return true;
    }

    const char* name() const override { return name_.c_str(); }
    BackendApi api() const override { return BackendApi::OpenGLES30; }
    bool resize(int w, int h) override { w_ = w; h_ = h; return true; }

    void begin_frame() override {}

    void set_overlay(const uint32_t* argb, int w, int h, int stride) override
    {
        set_overlay_region(argb, w, h, stride, 0, 0, w, h);
    }

    void set_overlay_region(const uint32_t* argb, int w, int h, int stride,
                            int x, int y, int rw, int rh) override
    {
        if (!argb || w <= 0 || h <= 0) return;
        if (stride <= 0) stride = w;
        bool fresh = false;
        if (!tex_ || tex_w_ != w || tex_h_ != h) {
            if (tex_) glDeleteTextures(1, &tex_);
            glGenTextures(1, &tex_);
            glBindTexture(GL_TEXTURE_2D, tex_);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, nullptr);
            /* Uploaded bytes are B,G,R,A. */
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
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
        glTexSubImage2D(GL_TEXTURE_2D, 0, dx, dy, dw, dh, GL_RGBA,
                        GL_UNSIGNED_BYTE,
                        argb + (size_t)dy * (size_t)stride + (size_t)dx);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    void set_fade(float f) override { fade_ = std::max(0.0f, std::min(1.0f, f)); }

    void set_focus_rect(int x, int y, int w, int h, int radius, bool on) override
    {
        focus_[0] = (float)x; focus_[1] = (float)y;
        focus_[2] = (float)w; focus_[3] = (float)h;
        focus_r_ = (float)radius;
        focus_on_ = on && w > 4 && h > 4;
    }

    void end_frame() override
    {
        Uint64 t0 = SDL_GetPerformanceCounter();
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(win_, &dw, &dh);
        if (dw <= 0 || dh <= 0) { dw = w_; dh = h_; }
        glViewport(0, 0, dw, dh);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        if (has_overlay_) {
            glUseProgram(prog_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, tex_);
            glUniform1i(glGetUniformLocation(prog_, "u_overlay"), 0);
            glUniform1f(glGetUniformLocation(prog_, "u_fade"), fade_);
            glUniform2f(glGetUniformLocation(prog_, "u_size"),
                        (float)dw, (float)dh);
            glUniform4f(glGetUniformLocation(prog_, "u_focus"),
                        focus_[0], focus_[1], focus_[2], focus_[3]);
            glUniform1f(glGetUniformLocation(prog_, "u_focus_on"),
                        focus_on_ ? 1.0f : 0.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_focus_r"), focus_r_);
            double now = (double)SDL_GetTicks() / 1000.0;
            glUniform1f(glGetUniformLocation(prog_, "u_phase"),
                        (float)(now * 0.35 - (long)(now * 0.35)));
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
        if (ctx_) { SDL_GL_DeleteContext(ctx_); ctx_ = nullptr; }
    }

    SDL_Window* win_ = nullptr;
    SDL_GLContext ctx_ = nullptr;
    GLuint prog_ = 0, vao_ = 0, tex_ = 0;
    int tex_w_ = 0, tex_h_ = 0;
    int w_ = 0, h_ = 0;
    bool has_overlay_ = false;
    float fade_ = 1.0f;
    float focus_[4] = {0, 0, 0, 0};
    float focus_r_ = 8.0f;
    bool focus_on_ = false;
    double last_ms_ = 0.0;
    std::string name_;
    std::string err_;
};

}  // namespace

bool gpu_has_gles() { return true; }

Presenter* gpu_create_presenter_gles(void* sdl_window, std::string* err)
{
    auto* r = new GLESPresenter(static_cast<SDL_Window*>(sdl_window));
    if (!r->init(err)) {
        delete r;
        return nullptr;
    }
    return r;
}

}  // namespace gpu

#endif /* PRESENT_HAVE_GLES */
