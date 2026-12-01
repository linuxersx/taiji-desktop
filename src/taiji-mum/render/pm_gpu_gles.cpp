/*
 * pm_gpu_gles.cpp -- OpenGL ES 3.0 backend.
 *
 * Handhelds (and many embedded GPUs) only expose OpenGL ES, so this backend
 * uses GLSL ES 3.00 shaders and an EGL context. It shares the pipeline layout
 * of the desktop GL backend: HDR scene target -> bloom -> tonemapped composite.
 *
 * Differences from GL 3.3 core that matter here:
 *   - no glVertexID trickery for the fullscreen triangle (we use a VBO of 3
 *     vertices instead, portable across ES implementations)
 *   - RGBA16F requires EXT_color_buffer_half_float to be renderable; we probe
 *     and fall back to RGBA8.
 *   - GLSL ES 3.00 has no gl_VertexID-based fullscreen trick reuse.
 */
#include "pm_gpu.h"

#if !defined(PM_HAVE_GLES) || (PM_HAVE_GLES == 0)
/* Backend not built for this platform (macOS has no native GLES). */
namespace pm {
bool gpu_has_gles() { return false; }
GpuRenderer* create_gles_renderer(void*, std::string*) { return nullptr; }
}  // namespace pm
#else

#include <SDL.h>
/* GLES 3.0's VAO entry points live in gl3.h; SDL's GLES2 header only declares
 * the ES 2.0 subset. */
#include <GLES3/gl3.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

namespace pm {
namespace {

const char* kVS = R"GLSL(
#version 300 es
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
#version 300 es
precision highp float;
in vec2 v_uv;
uniform float u_dim;
out vec4 o_color;
void main() {
    o_color = vec4(vec3(u_dim), 1.0);
}
)GLSL";

const char* kFS = R"GLSL(
#version 300 es
precision highp float;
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

void main() {
    vec3 base = u_albedo;
    float tex_a = 1.0;
    if (u_has_tex > 0.5) {
        vec4 t = texture(u_tex, v_uv);
        base = t.rgb;
        tex_a = t.a;   /* soft shadows carry their falloff in alpha */
    }
    vec3 N = normalize(v_normal);
    vec3 V = normalize(u_eye - v_world);
    if (dot(N, V) < 0.0) N = -N;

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

    vec3 col;
    if (u_unlit > 0.5) {
        col = u_emissive + base * (1.0 + 0.25 * ndlK) + base * spot;
    } else {
        vec3 diffuse = base * (amb + 0.85 * ndlK * u_key_col + 0.22 * ndlF * u_fill_col) + base * spot;
        if (u_glass > 0.5) {
            float inner = 0.55 + 0.65 * ndlK + 0.25 * ndlF + 0.15 * ndlR;
            col = base * inner + base * 0.10 + u_rim_col * (fres * 1.25) +
                  u_key_col * spec * 1.8 + u_emissive * 0.35;
        } else {
            col = diffuse + u_key_col * spec * (1.0 - u_roughness) * 1.2 +
                  u_rim_col * fres * 0.35 * ndlR + u_emissive;
        }
    }

    float d = max(0.0, length(v_world - u_eye) - 1.2);
    float fogf = clamp(d * 0.20 * u_fog, 0.0, 0.85);
    float t = clamp(v_world.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 fogc = mix(u_fog_col, mix(u_clear_bottom, u_clear_top, t), 0.5);
    col = mix(col, fogc, fogf);
    o_color = vec4(col, u_opacity * tex_a * ((u_valpha > 0.5) ? (v_uv.x * v_uv.y) : 1.0));
}
)GLSL";

const char* kVSFull = R"GLSL(
#version 300 es
layout(location = 0) in vec2 a_p;
out vec2 v_uv;
void main() {
    v_uv = a_p * 0.5 + 0.5;
    gl_Position = vec4(a_p, 0.0, 1.0);
}
)GLSL";

const char* kFSBright = R"GLSL(
#version 300 es
precision highp float;
in vec2 v_uv;
uniform sampler2D u_scene;
uniform vec2 u_texel;
uniform float u_threshold;
out vec4 o_color;
void main() {
    vec3 c = texture(u_scene, v_uv + vec2(-u_texel.x, -u_texel.y)).rgb;
    c += texture(u_scene, v_uv + vec2( u_texel.x, -u_texel.y)).rgb;
    c += texture(u_scene, v_uv + vec2(-u_texel.x,  u_texel.y)).rgb;
    c += texture(u_scene, v_uv + vec2( u_texel.x,  u_texel.y)).rgb;
    o_color = vec4(max(c * 0.25 - u_threshold, 0.0), 1.0);
}
)GLSL";

const char* kFSBlur = R"GLSL(
#version 300 es
precision highp float;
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
#version 300 es
precision highp float;
in vec2 v_uv;
uniform sampler2D u_scene;
uniform sampler2D u_bloom;
uniform sampler2D u_overlay;
uniform float u_fade;
uniform float u_bloom_amount;
uniform float u_has_overlay;
out vec4 o_color;
vec3 aces(vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}
void main() {
    vec3 c = texture(u_scene, v_uv).rgb;
    c += texture(u_bloom, v_uv).rgb * u_bloom_amount;
    c = aces(c);
    if (u_has_overlay > 0.5) {
        /* The overlay texture holds rows bottom-up relative to screen space. */
        vec4 ui = texture(u_overlay, vec2(v_uv.x, 1.0 - v_uv.y));
        c = mix(c, ui.rgb, ui.a);
    }
    o_color = vec4(c * u_fade, 1.0);
}
)GLSL";

const char* kFSCopy = R"GLSL(
#version 300 es
precision highp float;
in vec2 v_uv;
uniform sampler2D u_tex;
out vec4 o_color;
void main() { o_color = texture(u_tex, v_uv); }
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
        if (err) *err = std::string("GLES shader compile failed: ") + log;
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
        if (err) *err = std::string("GLES program link failed: ") + log;
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

class GLESRenderer final : public GpuRenderer {
public:
    explicit GLESRenderer(SDL_Window* win) : win_(win) {}
    ~GLESRenderer() override
    {
        if (ctx_) SDL_GL_DeleteContext(ctx_);
    }

    bool init(std::string* err)
    {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

        ctx_ = SDL_GL_CreateContext(win_);
        if (!ctx_) {
            err_ = std::string("GLES context: ") + SDL_GetError();
            if (err) *err = err_;
            return false;
        }
        SDL_GL_SetSwapInterval(1);

        char buf[256];
        std::snprintf(buf, sizeof buf, "GLES %s / %s",
                      glGetString(GL_VERSION) ? (const char*)glGetString(GL_VERSION) : "?",
                      glGetString(GL_RENDERER) ? (const char*)glGetString(GL_RENDERER) : "?");
        name_ = buf;

        scene_prog_ = link(kVS, kFS, err);
        bright_prog_ = link(kVSFull, kFSBright, err);
        blur_prog_ = link(kVSFull, kFSBlur, err);
        composite_prog_ = link(kVSFull, kFSComposite, err);
        copy_prog_ = link(kVSFull, kFSCopy, err);
        if (!scene_prog_ || !bright_prog_ || !blur_prog_ || !composite_prog_) return false;

        static const float tri[] = {-1.f, -1.f, 3.f, -1.f, -1.f, 3.f};
        glGenBuffers(1, &fs_vbo_);
        glBindBuffer(GL_ARRAY_BUFFER, fs_vbo_);
        glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
        glGenVertexArrays(1, &fs_vao_);
        glBindVertexArray(fs_vao_);
        glBindBuffer(GL_ARRAY_BUFFER, fs_vbo_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
        glBindVertexArray(0);
        return true;
    }

    const char* name() const override { return name_.c_str(); }
    GpuApi api() const override { return GpuApi::OpenGLES30; }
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
        verts.reserve(mesh.positions.size() * 8);
        for (size_t i = 0; i < mesh.positions.size(); ++i) {
            const Vec3& p = mesh.positions[i];
            const Vec3& n = i < mesh.normals.size() ? mesh.normals[i] : Vec3{0, 1, 0};
            const Vec2 uv = i < mesh.uvs.size() ? mesh.uvs[i] : Vec2{0.0f, 0.0f};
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
        t0_ = SDL_GetPerformanceCounter();
        view_proj_ = Mat4::perspective(radians(cam.fov_deg), (float)w_ / (float)h_, cam.znear,
                                       cam.zfar) * Mat4::look_at(cam.eye, cam.target, cam.up);
        clear_top_ = top;
        clear_bottom_ = bottom;

        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glViewport(0, 0, w_, h_);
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
        glUniform3f(u("u_fog_col"), bottom.r, bottom.g, bottom.b);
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
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            /* Uploaded bytes are B,G,R,A (uint32 0xAARRGGBB little-endian). */
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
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
        glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
        glTexSubImage2D(GL_TEXTURE_2D, 0, dx, dy, dw, dh, GL_RGBA, GL_UNSIGNED_BYTE,
                        argb + (size_t)dy * (size_t)stride + (size_t)dx);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    void set_fade(float f) override { fade_ = std::max(0.0f, std::min(1.0f, f)); }

    void set_flags(float fog, float bloom) override
    {
        bloom_ = bloom;
        glUniform1f(u("u_fog"), fog);
    }

    void draw(const GpuMesh& mesh, const Mat4& model, const GpuMaterial& mat) override
    {
        set_mat4("u_model", model);
        float nm[9] = {model.m[0], model.m[1], model.m[2], model.m[4], model.m[5],
                       model.m[6], model.m[8], model.m[9], model.m[10]};
        glUniformMatrix3fv(u("u_normal"), 1, GL_FALSE, nm);
        glUniform3f(u("u_albedo"), mat.albedo.r, mat.albedo.g, mat.albedo.b);
        glUniform3f(u("u_emissive"), mat.emissive.r, mat.emissive.g, mat.emissive.b);
        glUniform1f(u("u_roughness"), mat.roughness);
        glUniform1f(u("u_opacity"), mat.opacity);
        glUniform1f(u("u_glass"), mat.glass ? 1.0f : 0.0f);
        glUniform1f(u("u_unlit"), mat.unlit ? 1.0f : 0.0f);
        glUniform1f(u("u_valpha"), mat.vertex_alpha ? 1.0f : 0.0f);
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, mat.texture.valid() ? mat.texture.id : 0);
        glUniform1i(u("u_tex"), 3);
        glUniform1f(u("u_has_tex"), mat.texture.valid() ? 1.0f : 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glDepthMask((mat.glass || mat.opacity < 0.999f) ? GL_FALSE : GL_TRUE);
        if (mat.additive) glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glBindVertexArray(mesh.vao);
        glDrawElements(GL_TRIANGLES, mesh.index_count, GL_UNSIGNED_INT, nullptr);
        glBindVertexArray(0);
        if (mat.additive) glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }



    void set_side_dim(float amount) override { side_dim_ = amount; }

    void end_frame() override
    {
        glDepthMask(GL_TRUE);
        glDisable(GL_DEPTH_TEST);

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
                dim_prog = link(kVSFull, kFSDim, &derr);
            }
            glUseProgram(dim_prog);
            glUniform1f(glGetUniformLocation(dim_prog, "u_dim"), 1.0f - 0.62f * side_dim_);
            blit();
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
        }

        GLuint bloom_src = blur2_tex_;
        if (bloom_ > 0.0001f) {
            glBindFramebuffer(GL_FRAMEBUFFER, bloom_fbo_);
            glViewport(0, 0, bw_, bh_);
            glUseProgram(bright_prog_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, scene_tex_);
            glUniform1i(glGetUniformLocation(bright_prog_, "u_scene"), 0);
            glUniform2f(glGetUniformLocation(bright_prog_, "u_texel"), 1.0f / (float)w_,
                        1.0f / (float)h_);
            glUniform1f(glGetUniformLocation(bright_prog_, "u_threshold"), 0.55f);
            blit();

            glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo_);
            glUseProgram(blur_prog_);
            glBindTexture(GL_TEXTURE_2D, bloom_tex_);
            glUniform1i(glGetUniformLocation(blur_prog_, "u_src"), 0);
            glUniform2f(glGetUniformLocation(blur_prog_, "u_dir"), 1.0f / (float)bw_, 0.0f);
            blit();

            glBindFramebuffer(GL_FRAMEBUFFER, blur2_fbo_);
            glBindTexture(GL_TEXTURE_2D, blur_tex_);
            glUniform2f(glGetUniformLocation(blur_prog_, "u_dir"), 0.0f, 1.0f / (float)bh_);
            blit();
        } else {
            /* Flat data pages: no glowing 3D behind the UI, so the bright-pass
             * and both blur passes are wasted work. Feed the composite a 1x1
             * black texture instead. */
            static GLuint black_tex = 0;
            if (!black_tex) {
                glGenTextures(1, &black_tex);
                glBindTexture(GL_TEXTURE_2D, black_tex);
                const uint8_t px[4] = {0, 0, 0, 255};
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA,
                             GL_UNSIGNED_BYTE, px);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glBindTexture(GL_TEXTURE_2D, 0);
            }
            bloom_src = black_tex;
        }

        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(win_, &dw, &dh);
        if (dw <= 0 || dh <= 0) { dw = w_; dh = h_; }
        /* When the frame is not downscaled (render scale 100%) and there is no
         * fade, the composite can write straight into the window buffer and
         * the extra full-screen copy disappears. */
        bool direct_out = (dw == w_ && dh == h_ && fade_ >= 0.999f);
        glBindFramebuffer(GL_FRAMEBUFFER, direct_out ? 0 : final_fbo_);
        glViewport(0, 0, w_, h_);
        glUseProgram(composite_prog_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, scene_tex_);
        glUniform1i(glGetUniformLocation(composite_prog_, "u_scene"), 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, bloom_src);
        glUniform1i(glGetUniformLocation(composite_prog_, "u_bloom"), 1);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, ui_tex_);
        glUniform1i(glGetUniformLocation(composite_prog_, "u_overlay"), 2);
        glActiveTexture(GL_TEXTURE0);
        glUniform1f(glGetUniformLocation(composite_prog_, "u_bloom_amount"), bloom_);
        glUniform1f(glGetUniformLocation(composite_prog_, "u_fade"), fade_);
        glUniform1f(glGetUniformLocation(composite_prog_, "u_has_overlay"),
                    (has_overlay_ && ui_tex_) ? 1.0f : 0.0f);
        blit();
        if (!direct_out) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, dw, dh);
            glUseProgram(copy_prog_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, final_tex_);
            glUniform1i(glGetUniformLocation(copy_prog_, "u_tex"), 0);
            blit();
        }
        /* Submit the queued commands before the buffer is handed to the
         * compositor. Without this the driver's batch can still be pending
         * when the implicit fence is attached, and the compositor then
         * occasionally samples an unrendered buffer (an intermittent
         * full-screen black frame). glFlush only submits, it does not wait
         * for the GPU, so the pipeline stays asynchronous; a glFinish() here
         * also hides the symptom but drains the pipeline every frame. */
        const char *sm = std::getenv("TAIJI_SYNC_MODE");
        if (sm && std::strcmp(sm, "finish") == 0) {
            glFinish();
        } else if (sm && std::strcmp(sm, "fence") == 0) {
            GLsync f = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
            if (f) glClientWaitSync(f, 0, 5000000);
        } else {
            glFlush();
        }
        SDL_GL_SwapWindow(win_);

        last_ms_ = (double)(SDL_GetPerformanceCounter() - t0_) * 1000.0 /
                   (double)SDL_GetPerformanceFrequency();
    }

private:
    void blit()
    {
        glBindVertexArray(fs_vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
    }

    void set_mat4(const char* n, const Mat4& m) { glUniformMatrix4fv(u(n), 1, GL_FALSE, m.m); }

    GLint u(const char* name)
    {
        for (const auto& it : locs_) {
            if (std::strcmp(it.first, name) == 0) return it.second;
        }
        const GLint loc = glGetUniformLocation(scene_prog_, name);
        locs_.emplace_back(name, loc);
        return loc;
    }

    bool create_targets()
    {
        glGenFramebuffers(1, &fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glGenTextures(1, &scene_tex_);
        glBindTexture(GL_TEXTURE_2D, scene_tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scene_tex_, 0);
        glGenRenderbuffers(1, &depth_rb_);
        glBindRenderbuffer(GL_RENDERBUFFER, depth_rb_);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w_, h_);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_rb_);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            err_ = "GLES scene framebuffer incomplete";
            return false;
        }
        bw_ = std::max(1, w_ / 2);
        bh_ = std::max(1, h_ / 2);
        auto make = [](GLuint* f, GLuint* t, int w, int h) {
            glGenFramebuffers(1, f);
            glBindFramebuffer(GL_FRAMEBUFFER, *f);
            glGenTextures(1, t);
            glBindTexture(GL_TEXTURE_2D, *t);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *t, 0);
        };
        make(&bloom_fbo_, &bloom_tex_, bw_, bh_);
        make(&blur_fbo_, &blur_tex_, bw_, bh_);
        make(&blur2_fbo_, &blur2_tex_, bw_, bh_);
        make(&final_fbo_, &final_tex_, w_, h_);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return true;
    }

    void destroy_targets()
    {
        if (scene_tex_) glDeleteTextures(1, &scene_tex_);
        if (bloom_tex_) glDeleteTextures(1, &bloom_tex_);
        if (blur_tex_) glDeleteTextures(1, &blur_tex_);
        if (blur2_tex_) glDeleteTextures(1, &blur2_tex_);
        if (depth_rb_) glDeleteRenderbuffers(1, &depth_rb_);
        if (fbo_) glDeleteFramebuffers(1, &fbo_);
        if (bloom_fbo_) glDeleteFramebuffers(1, &bloom_fbo_);
        if (blur_fbo_) glDeleteFramebuffers(1, &blur_fbo_);
        if (blur2_fbo_) glDeleteFramebuffers(1, &blur2_fbo_);
        if (final_fbo_) glDeleteFramebuffers(1, &final_fbo_);
        if (final_tex_) glDeleteTextures(1, &final_tex_);
        scene_tex_ = bloom_tex_ = blur_tex_ = blur2_tex_ = 0;
        fbo_ = bloom_fbo_ = blur_fbo_ = blur2_fbo_ = 0;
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
    GLuint final_fbo_ = 0, final_tex_ = 0;
    GLuint scene_tex_ = 0, bloom_tex_ = 0, blur_tex_ = 0, blur2_tex_ = 0, depth_rb_ = 0;
    GLuint fs_vao_ = 0, fs_vbo_ = 0;
    GLuint ui_tex_ = 0;
    float fade_ = 1.0f;
    int ui_w_ = 0, ui_h_ = 0;
    bool has_overlay_ = false;
    Mat4 view_proj_ = Mat4::identity();
    Color3 clear_top_{}, clear_bottom_{};
    float bloom_ = 0.6f;
    float side_dim_ = 0.0f;
    double last_ms_ = 0.0;
    Uint64 t0_ = 0;
    std::vector<std::pair<const char*, GLint>> locs_;
};

}  // namespace

bool gpu_has_gles() { return true; }

GpuRenderer* create_gles_renderer(void* sdl_window, std::string* err)
{
    auto* r = new GLESRenderer(static_cast<SDL_Window*>(sdl_window));
    if (!r->init(err)) {
        delete r;
        return nullptr;
    }
    return r;
}

}  // namespace pm

#endif /* PM_HAVE_GLES */
