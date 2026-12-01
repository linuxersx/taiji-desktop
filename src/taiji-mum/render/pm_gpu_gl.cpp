/*
 * pm_gpu_gl.cpp -- OpenGL 3.3 core backend.
 *
 * All shading happens on the GPU. The CPU work per frame is: update a handful
 * of uniforms and issue one draw call per object (single digits), so frame cost
 * is independent of resolution.
 *
 * Pipeline:
 *   opaque pass  -> HDR-ish RGBA16F target (depth tested)
 *   glass pass   -> same target, blended, depth-tested but not written
 *   post pass    -> bloom (bright-pass + separable blur) + tone map + dither
 *                   to the SDL window backbuffer
 */
#include "pm_gpu.h"

#include <SDL.h>

#ifdef __APPLE__
/* The modern (3.2+) entry points live in gl3.h; SDL_opengl.h exposes only the
 * legacy 1.x API on macOS. */
#ifndef GL_SILENCE_DEPRECATION
#define GL_SILENCE_DEPRECATION
#endif
#include <OpenGL/gl3.h>
#else
/* Linux: GL 3.3 core entry points come from glcorearb (SDL_opengl.h declares
 * only the 1.x API, which leaves every shader/FBO call undefined). */
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <GL/glcorearb.h>
#endif

#include <algorithm>
#include <cstdio>
#include <vector>
#include <cstring>
#include <utility>
#include <vector>

namespace pm {
namespace {

/* ------------------------------------------------------------------ shaders */

const char* kVS = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_nrm;
layout(location = 2) in vec2 a_uv;
uniform mat4 u_viewproj;
uniform mat4 u_model;
uniform mat3 u_normal;
out vec3 v_world;
out vec3 v_normal;
out vec2 v_uv;
void main() {
    vec4 wp = u_model * vec4(a_pos, 1.0);
    v_world = wp.xyz;
    v_normal = normalize(u_normal * a_nrm);
    v_uv = a_uv;
    gl_Position = u_viewproj * wp;
}
)GLSL";

const char* kFSDim = R"GLSL(
#version 330 core

in vec2 v_uv;
uniform float u_dim;
out vec4 o_color;
void main() {
    o_color = vec4(vec3(u_dim), 1.0);
}
)GLSL";

const char* kFS = R"GLSL(
#version 330 core
in vec3 v_world;
in vec3 v_normal;
in vec2 v_uv;
uniform sampler2D u_tex;
uniform float u_has_tex;
uniform vec3 u_eye;
uniform vec3 u_albedo;
uniform vec3 u_emissive;
uniform float u_roughness;
uniform float u_opacity;
uniform float u_glass;
uniform float u_unlit;
uniform float u_valpha;
uniform vec3 u_key_dir;   uniform vec3 u_key_col;
uniform vec3 u_fill_dir;  uniform vec3 u_fill_col;
uniform vec3 u_rim_dir;   uniform vec3 u_rim_col;
uniform vec3 u_spot_pos;  uniform vec3 u_spot_dir;  uniform vec3 u_spot_col;
uniform vec2 u_spot_cone; uniform float u_spot_int; uniform float u_spot_range;
uniform float u_fog;
uniform vec3 u_fog_col;
uniform vec3 u_clear_top;
uniform vec3 u_clear_bottom;
out vec4 o_color;

float fogFactor(vec3 world) {
    float d = max(0.0, length(world - u_eye) - 1.2);
    return clamp(d * 0.20 * u_fog, 0.0, 0.85);
}

void main() {
    /* Textured surfaces (cartridge labels) take their colour from the image. */
    vec3 base = u_albedo;
    float tex_a = 1.0;
    if (u_has_tex > 0.5) {
        vec4 t = texture(u_tex, v_uv);
        base = t.rgb;
        tex_a = t.a;   /* soft shadows carry their falloff in alpha */
    }
    vec3 N = normalize(v_normal);
    vec3 V = normalize(u_eye - v_world);
    if (dot(N, V) < 0.0) N = -N;   /* glass shells read from both faces */

    /* Overhead beam: distance falloff + cone edge, added on top of the key. */
    vec3 toSpot = u_spot_pos - v_world;
    float spotDist = length(toSpot);
    vec3 spotL = toSpot / max(spotDist, 0.001);
    float spotCone = smoothstep(u_spot_cone.y, u_spot_cone.x, dot(-spotL, u_spot_dir));
    float spotAtt = 1.0 / (1.0 + 0.22 * spotDist * spotDist);
    float spotNdl = max(dot(N, spotL), 0.0);
    vec3 spot = u_spot_col * (spotCone * spotAtt * spotNdl * u_spot_int);

    float ndlK = max(dot(N, u_key_dir), 0.0);
    float ndlF = max(dot(N, u_fill_dir), 0.0);
    float ndlR = max(dot(N, u_rim_dir), 0.0);
    float amb = 0.25 + 0.12 * (N.y * 0.5 + 0.5);

    vec3 H = normalize(u_key_dir + V);
    float spec = pow(max(dot(N, H), 0.0), 2.0 / max(0.03, u_roughness));
    float fres = pow(1.0 - max(dot(N, V), 0.0), 3.0);

#ifdef PM_DEBUG_FLAT
    o_color = vec4(1.0, 0.0, 1.0, 1.0);   /* magenta = fragment reached */
    return;
#endif
    vec3 col;
    if (u_unlit > 0.5) {
        col = u_emissive + base * (1.0 + 0.25 * ndlK) + base * spot;
    } else {
        vec3 diffuse = base * (amb + 0.85 * ndlK * u_key_col + 0.22 * ndlF * u_fill_col) + base * spot;
        vec3 specular = u_key_col * spec * (1.0 - u_roughness) * 1.2;
        if (u_glass > 0.5) {
            /* Translucent crystal: a lit body (so it never reads as a black
             * silhouette), a bright fresnel rim, and the emissive label leaking
             * through the shell. */
            float inner = 0.55 + 0.65 * ndlK + 0.25 * ndlF + 0.15 * ndlR;
            vec3 body = base * inner + base * 0.10;
            vec3 edge = u_rim_col * (fres * 1.25) + u_key_col * spec * 1.8;
            col = body + edge + u_emissive * 0.35;
        } else {
            col = diffuse + specular + u_rim_col * fres * 0.35 * ndlR + u_emissive;
        }
    }

    /* Backdrop: blend towards the vertical gradient used by the clear colour. */
    float t = clamp(v_world.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 fogc = mix(u_fog_col, mix(u_clear_bottom, u_clear_top, t), 0.5);
    col = mix(col, fogc, fogFactor(v_world));
    o_color = vec4(col, u_opacity * tex_a * ((u_valpha > 0.5) ? (v_uv.x * v_uv.y) : 1.0));
}
)GLSL";

const char* kVSFullscreen = R"GLSL(
#version 330 core
out vec2 v_uv;
void main() {
    /* Explicit fullscreen triangle: position and UV are written together so
     * there is no ambiguity about the mapping.
     *   v0 NDC(-1,-1) uv(0,0)   v1 NDC(3,-1) uv(2,0)   v2 NDC(-1,3) uv(0,2) */
    const vec2 pos[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
    const vec2 uv[3] = vec2[3](vec2(0.0, 0.0), vec2(2.0, 0.0), vec2(0.0, 2.0));
    v_uv = uv[gl_VertexID];
    gl_Position = vec4(pos[gl_VertexID], 0.0, 1.0);
}
)GLSL";

const char* kFSBright = R"GLSL(
#version 330 core
in vec2 v_uv;
uniform sampler2D u_scene;
uniform vec2 u_texel;
uniform float u_threshold;
out vec4 o_color;
void main() {
    vec3 c = vec3(0.0);
    c += texture(u_scene, v_uv + vec2(-u_texel.x, -u_texel.y)).rgb;
    c += texture(u_scene, v_uv + vec2( u_texel.x, -u_texel.y)).rgb;
    c += texture(u_scene, v_uv + vec2(-u_texel.x,  u_texel.y)).rgb;
    c += texture(u_scene, v_uv + vec2( u_texel.x,  u_texel.y)).rgb;
    c *= 0.25;
    vec3 bright = max(c - u_threshold, 0.0);
    o_color = vec4(bright, 1.0);
}
)GLSL";

const char* kFSBlur = R"GLSL(
#version 330 core
in vec2 v_uv;
uniform sampler2D u_src;
uniform vec2 u_dir;
out vec4 o_color;
void main() {
    vec3 c = texture(u_src, v_uv).rgb * 0.227027;
    c += texture(u_src, v_uv + u_dir * 1.3846153846).rgb * 0.3162162162;
    c += texture(u_src, v_uv - u_dir * 1.3846153846).rgb * 0.3162162162;
    c += texture(u_src, v_uv + u_dir * 3.2307692308).rgb * 0.0702702703;
    c += texture(u_src, v_uv - u_dir * 3.2307692308).rgb * 0.0702702703;
    o_color = vec4(c, 1.0);
}
)GLSL";

const char* kFSComposite = R"GLSL(
#version 330 core
in vec2 v_uv;
uniform sampler2D u_scene;
uniform sampler2D u_bloom;
uniform sampler2D u_overlay;
uniform float u_bloom_amount;
uniform float u_has_overlay;
uniform float u_fade;
uniform float u_exposure;
out vec4 o_color;
vec3 aces(vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}
void main() {
    vec3 c = texture(u_scene, v_uv).rgb;
    c += texture(u_bloom, v_uv).rgb * u_bloom_amount;
    c *= u_exposure;
    c = aces(c);
    /* The scene is lit in linear space; encode to sRGB before it reaches the
     * framebuffer, otherwise mid-tones display far too dark (and boosting the
     * lights to compensate desaturates everything through the tone mapper). */
    c = pow(max(c, vec3(0.0)), vec3(1.0 / 2.2));
    /* sRGB-ish output then ordered dither to kill 8-bit banding. */
    float d = fract(sin(dot(v_uv * 1024.0, vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
    c = c + d / 255.0;

    /* LVGL UI is author-space (top-down) and already sRGB: flip Y, blend. */
    if (u_has_overlay > 0.5) {
        /* Overlay sampling: v is flipped so screen row 0 appears at the top.
         * This is the orientation that was verified working in the window. */
        vec4 ui = texture(u_overlay, vec2(v_uv.x, 1.0 - v_uv.y));
        /* The coverage alpha also encodes "was this pixel drawn by LVGL". */
        c = mix(c, ui.rgb, ui.a);
    }
    o_color = vec4(c * u_fade, 1.0);
}
)GLSL";

const char* kFSCopy = R"GLSL(
#version 330 core
in vec2 v_uv;
uniform sampler2D u_tex;
out vec4 o_color;
void main() { o_color = texture(u_tex, v_uv); }
)GLSL";

/* ------------------------------------------------------------------ helpers */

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
        if (err) *err = std::string("shader compile failed: ") + log;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint link(const char* vs, const char* fs, std::string* err)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs, err);
    if (!v) return 0;
    GLuint f = compile(GL_FRAGMENT_SHADER, fs, err);
    if (!f) {
        glDeleteShader(v);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        if (err) *err = std::string("program link failed: ") + log;
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

class GL33Renderer final : public GpuRenderer {
public:
    explicit GL33Renderer(SDL_Window* win) : win_(win) {}

    ~GL33Renderer() override
    {
        if (ctx_) SDL_GL_DeleteContext(ctx_);
    }

    bool init(std::string* err)
    {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

        ctx_ = SDL_GL_CreateContext(win_);
        if (!ctx_) {
            err_ = std::string("SDL_GL_CreateContext: ") + SDL_GetError();
            if (err) *err = err_;
            return false;
        }
        SDL_GL_SetSwapInterval(1);

        /* 1x1 white: bound for untextured draws so no sampler ever points at a
         * deleted or incomplete texture (the driver warns loudly about that). */
        glGenTextures(1, &white_tex_);
        glBindTexture(GL_TEXTURE_2D, white_tex_);
        const unsigned char kWhite[4] = {255, 255, 255, 255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, kWhite);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, 0);

        const char* vendor = (const char*)glGetString(GL_VENDOR);
        const char* renderer = (const char*)glGetString(GL_RENDERER);
        const char* glver = (const char*)glGetString(GL_VERSION);
        char buf[256];
        std::snprintf(buf, sizeof buf, "GL %s / %s %s", glver ? glver : "?", vendor ? vendor : "?",
                      renderer ? renderer : "?");
        name_ = buf;

        if (!scene_prog_) scene_prog_ = link(kVS, kFS, err);
        if (!bright_prog_) bright_prog_ = link(kVSFullscreen, kFSBright, err);
        if (!blur_prog_) blur_prog_ = link(kVSFullscreen, kFSBlur, err);
        if (!composite_prog_) composite_prog_ = link(kVSFullscreen, kFSComposite, err);
        if (!copy_prog_) copy_prog_ = link(kVSFullscreen, kFSCopy, err);
        if (!scene_prog_ || !bright_prog_ || !blur_prog_ || !composite_prog_) {
            if (err && err->empty()) *err = "GL program creation failed";
            return false;
        }

        glGenVertexArrays(1, &fs_vao_);

        /* Surface any error that happened during setup instead of sailing on
         * into a black frame. */
        GLenum e = glGetError();
        if (e != GL_NO_ERROR) {
            char msg[128];
            std::snprintf(msg, sizeof msg, "GL error 0x%04x during init", e);
            err_ = msg;
            if (err) *err = err_;
            return false;
        }
        return true;
    }

    const char* name() const override { return name_.c_str(); }
    GpuApi api() const override { return GpuApi::OpenGL33; }
    double last_cpu_ms() const override { return last_ms_; }
    const std::string& error() const override { return err_; }

    bool resize(int width, int height) override
    {
        if (width == w_ && height == h_ && fbo_) return true;
        w_ = width;
        h_ = height;
        destroy_targets();
        return create_targets();
    }

    GpuMesh upload(const Mesh& mesh) override
    {
        GpuMesh out;
        std::vector<float> verts;
        verts.reserve(mesh.positions.size() * 6);
        for (size_t i = 0; i < mesh.positions.size(); ++i) {
            const Vec3& p = mesh.positions[i];
            const Vec3& n = i < mesh.normals.size() ? mesh.normals[i] : Vec3{0, 1, 0};
            const Vec2 uv = i < mesh.uvs.size() ? mesh.uvs[i] : Vec2{0.0f, 0.0f};
            /* Builders that carry no UVs simply sample the top-left texel of a
             * 1x1 white texture, which leaves u_albedo unchanged. */
            verts.insert(verts.end(), {p.x, p.y, p.z, n.x, n.y, n.z, uv.x, uv.y});
        }
        glGenVertexArrays(1, &out.vao);
        glBindVertexArray(out.vao);
        glGenBuffers(1, &out.vbo);
        glBindBuffer(GL_ARRAY_BUFFER, out.vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(verts.size() * sizeof(float)), verts.data(),
                     GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 8 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 8 * sizeof(float),
                              (void*)(3 * sizeof(float)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 8 * sizeof(float),
                              (void*)(6 * sizeof(float)));
        /* The builder meshes are indexed; upload the element buffer and draw with
         * glDrawElements (glDrawArrays would read vertices in file order and
         * produce torn soup). */
        glGenBuffers(1, &out.ibo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, out.ibo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(mesh.indices.size() * sizeof(uint32_t)),
                     mesh.indices.data(), GL_STATIC_DRAW);
        glBindVertexArray(0);
        out.vertex_count = (int)mesh.positions.size();
        out.index_count = (int)mesh.indices.size();
        return out;
    }

    GpuTexture upload_texture(const uint8_t* rgba, int tw, int th) override
    {
        GpuTexture tex;
        if (!rgba || tw <= 0 || th <= 0) return tex;
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        tex.id = id;
        tex.width = tw;
        tex.height = th;
        return tex;
    }

    void destroy_texture(GpuTexture& tex) override
    {
        if (tex.id) {
            GLuint id = tex.id;
            glDeleteTextures(1, &id);
        }
        tex = GpuTexture{};
    }

    void destroy(GpuMesh& mesh) override
    {
        if (mesh.vbo) glDeleteBuffers(1, &mesh.vbo);
        if (mesh.ibo) glDeleteBuffers(1, &mesh.ibo);
        if (mesh.vao) glDeleteVertexArrays(1, &mesh.vao);
        mesh = GpuMesh{};
    }

    void begin_frame(const GpuCamera& cam, const Color3& top, const Color3& bottom) override
    {
        const Uint64 t0 = SDL_GetPerformanceCounter();
        cam_ = cam;
        view_proj_ = Mat4::perspective(radians(cam.fov_deg), (float)w_ / (float)h_, cam.znear,
                                       cam.zfar) * Mat4::look_at(cam.eye, cam.target, cam.up);
        clear_top_ = top;
        clear_bottom_ = bottom;

        glBindFramebuffer(GL_FRAMEBUFFER, samples_ ? ms_fbo_ : fbo_);
        glViewport(0, 0, w_, h_);
        glEnable(GL_MULTISAMPLE);
        glClearColor(bottom.r, bottom.g, bottom.b, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(scene_prog_);
        set_mat4("u_viewproj", view_proj_);
        glUniform3f(u("u_eye"), cam.eye.x, cam.eye.y, cam.eye.z);
        glUniform3f(u("u_clear_top"), top.r, top.g, top.b);
        glUniform3f(u("u_clear_bottom"), bottom.r, bottom.g, bottom.b);
        t0_ = t0;
    }

    void set_key_light(const GpuLight& l) override
    {
        glUniform3f(u("u_key_dir"), l.direction.x, l.direction.y, l.direction.z);
        /* intensity is a multiplier on the colour; without it the field was
         * silently ignored and every key light looked the same. */
        glUniform3f(u("u_key_col"), l.color.r * l.intensity, l.color.g * l.intensity,
                    l.color.b * l.intensity);
    }
    void set_spot_light(const GpuSpot& s) override
    {
        glUniform3f(u("u_spot_pos"), s.position.x, s.position.y, s.position.z);
        glUniform3f(u("u_spot_dir"), s.direction.x, s.direction.y, s.direction.z);
        glUniform3f(u("u_spot_col"), s.color.r, s.color.g, s.color.b);
        glUniform2f(u("u_spot_cone"), s.inner_cos, s.outer_cos);
        glUniform1f(u("u_spot_int"), s.intensity);
        glUniform1f(u("u_spot_range"), s.range);
    }
    void set_fill_light(const GpuLight& l) override
    {
        glUniform3f(u("u_fill_dir"), l.direction.x, l.direction.y, l.direction.z);
        glUniform3f(u("u_fill_col"), l.color.r * l.intensity, l.color.g * l.intensity,
                    l.color.b * l.intensity);
    }
    void set_rim_light(const GpuLight& l) override
    {
        glUniform3f(u("u_rim_dir"), l.direction.x, l.direction.y, l.direction.z);
        glUniform3f(u("u_rim_col"), l.color.r * l.intensity, l.color.g * l.intensity,
                    l.color.b * l.intensity);
    }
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
        if (!ui_tex_ || ui_w_ != w || ui_h_ != h) {
            if (ui_tex_) glDeleteTextures(1, &ui_tex_);
            glGenTextures(1, &ui_tex_);
            glBindTexture(GL_TEXTURE_2D, ui_tex_);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
            ui_w_ = w;
            ui_h_ = h;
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
        glBindTexture(GL_TEXTURE_2D, ui_tex_);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
        /* Screen row 0 becomes texture row 0 (v=0), so the composite shader can
         * sample straight through. Doing the flip here keeps exactly one
         * orientation conversion in the pipeline.
         * The overlay is 0xAARRGGBB packed in a uint32: little-endian memory
         * order is B,G,R,A, i.e. GL_BGRA. */
        glTexSubImage2D(GL_TEXTURE_2D, 0, dx, dy, dw, dh, GL_BGRA, GL_UNSIGNED_BYTE,
                        argb + (size_t)dy * (size_t)stride + (size_t)dx);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
#if !defined(PM_HAVE_GLES) || (PM_HAVE_GLES == 0)
        /* Desktop-only diagnostic: glGetTexImage does not exist in GLES. */
        if (std::getenv("PM_PROBE_OVERLAY") && !probed_) {
            probed_ = true;
            /* Read the texture back and see which screen row landed in row 0. */
            std::vector<uint32_t> back((size_t)w * (size_t)h);
            glBindTexture(GL_TEXTURE_2D, ui_tex_);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_BYTE, back.data());
            glBindTexture(GL_TEXTURE_2D, 0);
            auto count_row = [&](const uint32_t* row) {
                int lit = 0;
                for (int x = 0; x < w; ++x) if ((row[x] >> 24) != 0) ++lit;
                return lit;
            };
            std::fprintf(stderr, "[probe] tex row0 lit=%d row%d lit=%d | src row0 lit=%d row%d lit=%d\n",
                         count_row(&back[0]), h - 1, count_row(&back[(size_t)(h - 1) * w]),
                         count_row(argb), h - 1,
                         count_row(argb + (size_t)(h - 1) * stride));
        }
#endif
    }

    void set_exposure(float e) override { exposure_ = std::max(0.05f, e); }

    void set_fade(float f) override { fade_ = std::max(0.0f, std::min(1.0f, f)); }

    void set_flags(float fog, float bloom) override
    {
        fog_ = fog;
        bloom_ = bloom;
        glUniform1f(u("u_fog"), fog);
        glUniform3f(u("u_fog_col"), clear_bottom_.r, clear_bottom_.g, clear_bottom_.b);
    }

    void draw(const GpuMesh& mesh, const Mat4& model, const GpuMaterial& mat) override
    {
        set_mat4("u_model", model);
        Mat3 nrm = normal_matrix(model);
        glUniformMatrix3fv(u("u_normal"), 1, GL_FALSE, nrm.m);
        glUniform3f(u("u_albedo"), mat.albedo.r, mat.albedo.g, mat.albedo.b);
        glUniform1f(u("u_has_tex"), mat.texture.valid() ? 1.0f : 0.0f);
        glActiveTexture(GL_TEXTURE0);
        /* Rebind on every draw: leaving a destroyed name on the unit makes the
         * driver warn about an unloadable texture. */
        glBindTexture(GL_TEXTURE_2D, mat.texture.valid() ? mat.texture.id : white_tex_);
        glUniform1i(u("u_tex"), 0);
        glUniform3f(u("u_emissive"), mat.emissive.r, mat.emissive.g, mat.emissive.b);
        glUniform1f(u("u_roughness"), mat.roughness);
        glUniform1f(u("u_opacity"), mat.opacity);
        glUniform1f(u("u_glass"), mat.glass ? 1.0f : 0.0f);
        glUniform1f(u("u_unlit"), mat.unlit ? 1.0f : 0.0f);
        glUniform1f(u("u_valpha"), mat.vertex_alpha ? 1.0f : 0.0f);
        if (mat.glass || mat.opacity < 0.999f) {
            glDepthMask(GL_FALSE);
        } else {
            glDepthMask(GL_TRUE);
        }
        if (mat.additive) glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glBindVertexArray(mesh.vao);
        glDrawElements(GL_TRIANGLES, mesh.index_count, GL_UNSIGNED_INT, nullptr);
        glBindVertexArray(0);
        if (mat.additive) glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        ++draws_;
    }



    void set_side_dim(float amount) override { side_dim_ = amount; }

    void end_frame() override
    {
        glDepthMask(GL_TRUE);
        glDisable(GL_DEPTH_TEST);

        /* Resolve MSAA -> scene texture. */
        if (samples_) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, ms_fbo_);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_);
            glBlitFramebuffer(0, 0, w_, h_, 0, 0, w_, h_, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        }

        /* Bloom: bright pass into half-res, two blur passes. */
        /* Menu backdrop: darken the right part of the resolved scene before
         * bloom and the UI composite. */
        if (side_dim_ > 0.001f) {
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
            glViewport(0, 0, w_, h_);
            glEnable(GL_SCISSOR_TEST);
            glScissor((GLint)((float)w_ * 0.25f), 0,
                      (GLsizei)((float)w_ * 0.75f), h_);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ZERO, GL_SRC_COLOR);
            glBlendEquation(GL_FUNC_ADD);
            /* Per-channel multiply by a grey value darkens the slice. */
            static GLuint dim_prog = 0;
            if (!dim_prog) {
                std::string derr;
                dim_prog = link(kVSFullscreen, kFSDim, &derr);
            }
            glUseProgram(dim_prog);
            glUniform1f(glGetUniformLocation(dim_prog, "u_dim"), 1.0f - 0.62f * side_dim_);
            blit_fullscreen();
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
        }

        glBindFramebuffer(GL_FRAMEBUFFER, bloom_fbo_);
        glViewport(0, 0, bw_, bh_);
        glUseProgram(bright_prog_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, scene_tex_);
        glUniform1i(glGetUniformLocation(bright_prog_, "u_scene"), 0);
        glUniform2f(glGetUniformLocation(bright_prog_, "u_texel"), 1.0f / (float)w_,
                    1.0f / (float)h_);
        glUniform1f(glGetUniformLocation(bright_prog_, "u_threshold"), 0.55f);
        blit_fullscreen();

        glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo_);
        glViewport(0, 0, bw_, bh_);
        glUseProgram(blur_prog_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, bloom_tex_);
        glUniform1i(glGetUniformLocation(blur_prog_, "u_src"), 0);
        glUniform2f(glGetUniformLocation(blur_prog_, "u_dir"), 1.0f / (float)bw_, 0.0f);
        blit_fullscreen();

        glBindFramebuffer(GL_FRAMEBUFFER, blur2_fbo_);
        glViewport(0, 0, bw_, bh_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, blur_tex_);
        glUniform2f(glGetUniformLocation(blur_prog_, "u_dir"), 0.0f, 1.0f / (float)bh_);
        blit_fullscreen();

        /* Composite to the window backbuffer. */
        /* Composite scene + UI at the reduced render resolution, then
         * upscale that whole frame to the window.  The UI is laid out at the
         * full logical size, so only sharpness changes, not element size. */
        glBindFramebuffer(GL_FRAMEBUFFER, final_fbo_);
        glViewport(0, 0, w_, h_);
        glUseProgram(composite_prog_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, scene_tex_);
        glUniform1i(glGetUniformLocation(composite_prog_, "u_scene"), 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, blur2_tex_);
        glUniform1i(glGetUniformLocation(composite_prog_, "u_bloom"), 1);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, ui_tex_);
        glUniform1i(glGetUniformLocation(composite_prog_, "u_overlay"), 2);
        glActiveTexture(GL_TEXTURE0);
        glUniform1f(glGetUniformLocation(composite_prog_, "u_bloom_amount"), bloom_);
        glUniform1f(glGetUniformLocation(composite_prog_, "u_exposure"), exposure_);
        glUniform1f(glGetUniformLocation(composite_prog_, "u_fade"), fade_);
        glUniform1f(glGetUniformLocation(composite_prog_, "u_has_overlay"),
                    (has_overlay_ && ui_tex_) ? 1.0f : 0.0f);
        blit_fullscreen();
        {
            int dw = 0, dh = 0;
            SDL_GL_GetDrawableSize(win_, &dw, &dh);
            if (dw <= 0 || dh <= 0) { dw = w_; dh = h_; }
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, dw, dh);
            glUseProgram(copy_prog_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, final_tex_);
            glUniform1i(glGetUniformLocation(copy_prog_, "u_tex"), 0);
            blit_fullscreen();
        }
        /* Submit the queued commands before the buffer is handed over, same
         * reason as the GLES path: the implicit fence cannot cover work that
         * the driver has not submitted yet. */
        glFlush();
        SDL_GL_SwapWindow(win_);

        static int frames = 0;
        /* Periodic readback of the composited frame (proves the visible pixels,
         * not just "no GL error").  Render the same composite pass into an RGBA8
         * target instead of reading the window backbuffer: the offscreen/EGL
         * surfaceless drivers used by the headless checks have no such buffer. */
        const char* dump_path = std::getenv("PM_DUMP_FRAME");
        static Uint32 last_dump_ms = 0;
        const Uint32 now_ms = SDL_GetTicks();
        if (dump_path && *dump_path && dump_fbo_ && now_ms - last_dump_ms >= 500) {
            last_dump_ms = now_ms;
            glBindFramebuffer(GL_FRAMEBUFFER, dump_fbo_);
            glViewport(0, 0, w_, h_);
            blit_fullscreen();
            std::vector<unsigned char> px((size_t)w_ * (size_t)h_ * 4);
            glReadPixels(0, 0, w_, h_, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            /* Write then rename: the test harness copies the frame while the
             * app is still running, so it must never observe a half-written
             * file. */
            const std::string tmp_path = std::string(dump_path) + ".tmp";
            if (FILE* f = std::fopen(tmp_path.c_str(), "wb")) {
                std::fwrite(px.data(), 1, px.size(), f);
                std::fclose(f);
                std::rename(tmp_path.c_str(), dump_path);
                std::fprintf(stderr, "[gl] dumped frame %dx%d to %s\n", w_, h_, dump_path);
            }
        }
        if (frames == 2) {
            const int rw = w_, rh = h_;
            std::vector<unsigned char> px((size_t)rw * rh * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glReadPixels(0, 0, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            long lit = 0, ui = 0;
            for (int i = 0; i < rw * rh; ++i) {
                const int r = px[i * 4], g = px[i * 4 + 1], b = px[i * 4 + 2];
                if (r + g + b > 90) ++lit;
                if (r + g + b > 400) ++ui;
            }
            std::fprintf(stderr, "[gl] readback %dx%d nonzero=%ld bright=%ld err=0x%04x\n", rw, rh,
                         lit, ui, glGetError());
        }
        if (++frames <= 3) {
            std::fprintf(stderr, "[gl] frame %d: draws=%d fbo=%u scene=%u err=0x%04x\n", frames,
                         draws_, fbo_, scene_tex_, glGetError());
        }
        const Uint64 t1 = SDL_GetPerformanceCounter();
        last_ms_ = (double)(t1 - t0_) * 1000.0 / (double)SDL_GetPerformanceFrequency();
        draws_ = 0;
    }

private:
    struct Mat3 {
        float m[9];
    };

    static Mat3 normal_matrix(const Mat4& model)
    {
        /* Model matrices are rigid + uniform scale: the upper 3x3 normalised is
         * enough and avoids a full inverse-transpose. */
        Vec3 c0{model.m[0], model.m[1], model.m[2]};
        Vec3 c1{model.m[4], model.m[5], model.m[6]};
        Vec3 c2{model.m[8], model.m[9], model.m[10]};
        c0 = normalize(c0);
        c1 = normalize(c1);
        c2 = normalize(c2);
        return Mat3{{c0.x, c0.y, c0.z, c1.x, c1.y, c1.z, c2.x, c2.y, c2.z}};
    }

    void set_mat4(const char* name, const Mat4& m)
    {
        glUniformMatrix4fv(u(name), 1, GL_FALSE, m.m);
    }

    /* Uniform locations are resolved once per name (a 16-entry cache is ample:
     * the scene program has a fixed, small uniform set). */
    GLint u(const char* name)
    {
        for (const auto& it : locs_) {
            if (std::strcmp(it.first, name) == 0) return it.second;
        }
        const GLint loc = glGetUniformLocation(scene_prog_, name);
        locs_.emplace_back(name, loc);
        return loc;
    }

    void blit_fullscreen()
    {
        glBindVertexArray(fs_vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
    }

    bool create_targets()
    {
        /* Multisampled scene target: the pedestal and cartridge silhouettes are
         * the only hard edges in the frame, so MSAA removes the stair-steps. */
        GLint max_samples = 0;
        glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
        samples_ = std::min(max_samples, 4);
        if (samples_ < 2) samples_ = 0;

        glGenFramebuffers(1, &ms_fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo_);
        glGenRenderbuffers(1, &ms_color_rb_);
        glBindRenderbuffer(GL_RENDERBUFFER, ms_color_rb_);
        if (samples_) {
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples_, GL_RGBA16F, w_, h_);
        } else {
            glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA16F, w_, h_);
        }
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER,
                                  ms_color_rb_);
        glGenRenderbuffers(1, &ms_depth_rb_);
        glBindRenderbuffer(GL_RENDERBUFFER, ms_depth_rb_);
        if (samples_) {
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples_, GL_DEPTH_COMPONENT24, w_,
                                             h_);
        } else {
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w_, h_);
        }
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, ms_depth_rb_);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            err_ = "scene multisample framebuffer incomplete";
            return false;
        }

        /* Resolve target (textured, single-sampled). */
        glGenFramebuffers(1, &fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glGenTextures(1, &scene_tex_);
        glBindTexture(GL_TEXTURE_2D, scene_tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w_, h_, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scene_tex_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            err_ = "scene resolve framebuffer incomplete";
            return false;
        }

        bw_ = std::max(1, w_ / 2);
        bh_ = std::max(1, h_ / 2);
        auto make = [](GLuint* fbo, GLuint* tex, int w, int h) {
            glGenFramebuffers(1, fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
            glGenTextures(1, tex);
            glBindTexture(GL_TEXTURE_2D, *tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
        };
        make(&bloom_fbo_, &bloom_tex_, bw_, bh_);
        make(&blur_fbo_, &blur_tex_, bw_, bh_);
        make(&blur2_fbo_, &blur2_tex_, bw_, bh_);
        /* Final low-resolution composite target (upscaled to the window). */
        make(&final_fbo_, &final_tex_, w_, h_);
        /* Debug only: RGBA8 target for PM_DUMP_FRAME readback. */
        if (std::getenv("PM_DUMP_FRAME")) {
            make(&dump_fbo_, &dump_tex_, w_, h_);
            glBindFramebuffer(GL_FRAMEBUFFER, dump_fbo_);
            glBindTexture(GL_TEXTURE_2D, dump_tex_);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, nullptr);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                   dump_tex_, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                err_ = "dump framebuffer incomplete";
                return false;
            }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        GLenum e = glGetError();
        if (e != GL_NO_ERROR) {
            char msg[128];
            std::snprintf(msg, sizeof msg, "GL error 0x%04x while creating targets", e);
            err_ = msg;
            return false;
        }
        return true;
    }

    void destroy_targets()
    {
        if (scene_tex_) glDeleteTextures(1, &scene_tex_);
        if (bloom_tex_) glDeleteTextures(1, &bloom_tex_);
        if (blur_tex_) glDeleteTextures(1, &blur_tex_);
        if (blur2_tex_) glDeleteTextures(1, &blur2_tex_);
        if (ms_color_rb_) glDeleteRenderbuffers(1, &ms_color_rb_);
        if (ms_depth_rb_) glDeleteRenderbuffers(1, &ms_depth_rb_);
        if (ms_fbo_) glDeleteFramebuffers(1, &ms_fbo_);
        ms_color_rb_ = ms_depth_rb_ = 0;
        ms_fbo_ = 0;
        if (depth_rb_) glDeleteRenderbuffers(1, &depth_rb_);
        if (fbo_) glDeleteFramebuffers(1, &fbo_);
        if (bloom_fbo_) glDeleteFramebuffers(1, &bloom_fbo_);
        if (blur_fbo_) glDeleteFramebuffers(1, &blur_fbo_);
        if (blur2_fbo_) glDeleteFramebuffers(1, &blur2_fbo_);
        if (dump_fbo_) glDeleteFramebuffers(1, &dump_fbo_);
        if (dump_tex_) glDeleteTextures(1, &dump_tex_);
        if (final_fbo_) glDeleteFramebuffers(1, &final_fbo_);
        if (final_tex_) glDeleteTextures(1, &final_tex_);
        scene_tex_ = bloom_tex_ = blur_tex_ = blur2_tex_ = 0;
        fbo_ = bloom_fbo_ = blur_fbo_ = blur2_fbo_ = 0;
        dump_fbo_ = 0;
        dump_tex_ = 0;
        final_fbo_ = 0;
        final_tex_ = 0;
        depth_rb_ = 0;
    }

    SDL_Window* win_ = nullptr;
    SDL_GLContext ctx_ = nullptr;
    std::string name_;
    std::string err_;
    int w_ = 0, h_ = 0, bw_ = 0, bh_ = 0;

    GLuint scene_prog_ = 0, bright_prog_ = 0, blur_prog_ = 0, composite_prog_ = 0, copy_prog_ = 0;
    GLuint fbo_ = 0, bloom_fbo_ = 0, blur_fbo_ = 0, blur2_fbo_ = 0;
    GLuint ms_fbo_ = 0, ms_color_rb_ = 0, ms_depth_rb_ = 0;
    int samples_ = 0;
    GLuint scene_tex_ = 0, bloom_tex_ = 0, blur_tex_ = 0, blur2_tex_ = 0, depth_rb_ = 0;
    GLuint dump_fbo_ = 0, dump_tex_ = 0;
    GLuint final_fbo_ = 0, final_tex_ = 0;
    GLuint fs_vao_ = 0;
    GLuint ui_tex_ = 0;
    GLuint white_tex_ = 0;
    float fade_ = 1.0f;
    float side_dim_ = 0.0f;
    int ui_w_ = 0, ui_h_ = 0;
    std::vector<uint32_t> upload_scratch_;
    bool probed_ = false;
    bool has_overlay_ = false;

    Mat4 view_proj_ = Mat4::identity();
    GpuCamera cam_{};
    Color3 clear_top_{}, clear_bottom_{};
    float fog_ = 0.6f, bloom_ = 0.6f, exposure_ = 1.0f;
    double last_ms_ = 0.0;
    Uint64 t0_ = 0;
    int draws_ = 0;
    std::vector<std::pair<const char*, GLint>> locs_;
};

}  // namespace

bool gpu_has_opengl() { return true; }

GpuRenderer* create_opengl_renderer(void* sdl_window, std::string* err)
{
    auto* r = new GL33Renderer(static_cast<SDL_Window*>(sdl_window));
    if (!r->init(err)) {
        delete r;
        return nullptr;
    }
    return r;
}

}  // namespace pm
