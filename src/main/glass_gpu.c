// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GPU liquid-glass material for the LVGL UI.
 *
 * The baked path in ui_glass_backdrop.c builds the same material on the CPU
 * from a frozen backdrop.  This module uploads the live backdrop once per
 * refresh and runs a GLES2 glass shader (rounded-rect SDF, edge lens,
 * frosted body, rim/specular, tint) for every registered glass rectangle in a
 * single pass.  Only the glass rectangles are read back; text and icons stay
 * in the LVGL layer above the material, so they remain crisp.
 *
 * A private surfaceless EGL context is used so the code does not depend on
 * which renderer the presenter chose (SDL GLES, desktop GL, Vulkan, software).
 * If EGL/GLES2 is unavailable the module reports failure and ui_glass_backdrop
 * keeps using the baked material.
 */
#define _POSIX_C_SOURCE 200809L

#include "glass_gpu.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ui_glass_backdrop.h"

#if defined(__APPLE__) || !defined(__linux__)
/* The desktop build has no EGL/GLES2 stack; the baked material is the whole
 * material there. */
bool glass_gpu_init(void) { return false; }
bool glass_gpu_ready(void) { return false; }
void glass_gpu_shutdown(void) {}
void glass_gpu_invalidate_source(void) {}
bool glass_gpu_render(const uint32_t *src, int sw, int sh, int out_w,
                      int out_h, const GlassGpuJob *jobs, int job_count)
{
    (void)src; (void)sw; (void)sh; (void)out_w; (void)out_h;
    (void)jobs; (void)job_count;
    return false;
}
#else

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

static const char *glass_vs =
    "attribute vec2 a_pos;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  v_uv = a_pos * 0.5 + 0.5;\n"
    "  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "}\n";

static const char *glass_fs =
    "precision highp float;\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec2 u_src_size;\n"
    "uniform vec2 u_src_origin;\n"
    "uniform vec2 u_src_span;\n"
    "uniform vec2 u_out_size;\n"
    "uniform float u_radius;\n"
    "uniform float u_bezel;\n"
    "uniform float u_lens;\n"
    "uniform float u_frost;\n"
    "uniform vec3 u_tint;\n"
    "uniform float u_tint_amt;\n"
    "uniform vec3 u_slab_color;\n"
    "uniform float u_slab_amt;\n"
    "uniform float u_card;\n"
    "float sdRound(vec2 p, vec2 b, float r) {\n"
    "  vec2 q = abs(p) - b + r;\n"
    "  return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;\n"
    "}\n"
    "vec3 tap(vec2 uv) {\n"
    "  vec2 bmp = vec2(uv.x, 1.0 - uv.y);\n"
    "  vec2 sp = u_src_origin + bmp * u_src_span;\n"
    "  sp = clamp(sp, vec2(0.5), u_src_size - vec2(0.5));\n"
    "  /* Source memory is ARGB8888 (bytes B,G,R,A); GL_RGBA uploads it as\n"
    "   * (B,G,R), so swap back to logical RGB here. */\n"
    "  return texture2D(u_tex, vec2(sp.x / u_src_size.x,\n"
    "                               sp.y / u_src_size.y)).bgr;\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = (v_uv - 0.5) * u_out_size;\n"
    "  vec2 b = u_out_size * 0.5 - 1.0;\n"
    "  float d = -sdRound(p, b, u_radius);\n"
    "  float depth = max(d, 0.0);\n"
    "  /* Fixed logical-pixel coverage; the job is rendered at 2-4x and\n"
    "   * resolved in glass_gpu_render, so no derivatives are required. */\n"
    "  float alpha = smoothstep(-0.65, 0.65, d);\n"
    "  if (alpha <= 0.002) discard;\n"
    "  float e = 1.5;\n"
    "  float dx = -sdRound(p + vec2(e, 0.0), b, u_radius) +\n"
    "              sdRound(p - vec2(e, 0.0), b, u_radius);\n"
    "  float dy = -sdRound(p + vec2(0.0, e), b, u_radius) +\n"
    "              sdRound(p - vec2(0.0, e), b, u_radius);\n"
    "  vec2 n = normalize(vec2(-dx, -dy) + vec2(1e-5));\n"
    "  float lens = depth < u_bezel ? (1.0 - depth / u_bezel) : 0.0;\n"
    "  vec2 uv = v_uv + n * (lens * u_lens) / u_out_size;\n"
    "  float fpx = u_frost;\n"
    "  vec3 col = tap(uv) * 0.36;\n"
    "  float wsum = 0.36;\n"
    "  for (int i = 0; i < 8; i++) {\n"
    "    float a = float(i) * 0.7853982;\n"
    "    vec2 dir = vec2(cos(a), sin(a));\n"
    "    col += tap(uv + dir * (fpx / u_out_size)) * 0.06;\n"
    "    col += tap(uv + dir * (2.0 * fpx / u_out_size)) * 0.03;\n"
    "    wsum += 0.09;\n"
    "  }\n"
    "  col /= wsum;\n"
    "  float l = dot(col, vec3(0.2126, 0.7152, 0.0722));\n"
    "  col = mix(vec3(l), col, 1.12);\n"
    "  col = clamp(col, 0.0, 1.0);\n"
    "  /* Low milk: the Dock body is mostly backdrop, only a hint of lift. */\n"
    "  col = mix(col, vec3(0.90, 0.95, 1.0), 0.002);\n"
    "  /* Neutral frosted lift: body slightly above the wallpaper. */\n"
    "  col = mix(col, u_slab_color, u_slab_amt);\n"
    "  {\n"
    "    float ls = dot(col, vec3(0.2126, 0.7152, 0.0722));\n"
    "    col = mix(vec3(ls), col, 0.85);\n"
    "  }\n"
    "  col = mix(col, u_tint, u_tint_amt);\n"
    "  /* Deepen and saturate the final blue without brightening it. */\n"
    "  float l2 = dot(col, vec3(0.2126, 0.7152, 0.0722));\n"
    "  col = mix(vec3(l2), col, 1.00);\n"
    "  /* Dark translucent slab with a slight top-to-bottom falloff. */\n"
    "  col *= mix(mix(0.96, 0.90, u_card), mix(1.00, 1.05, u_card), v_uv.y);\n"
    "  col = clamp(col, 0.0, 1.0);\n"
    "  /* Drive the rim from explicit screen-space Y (v_uv.y == 1 at the\n"
    "   * top) instead of the normal sign, so the top edge cannot pick up\n"
    "   * the bottom lip on any viewport/readback orientation. */\n"
    "  float topw = clamp(v_uv.y * 2.0 - 1.0, 0.0, 1.0);\n"
    "  float botw = clamp(1.0 - v_uv.y * 2.0, 0.0, 1.0);\n"
    "  float sidew = abs(n.x);\n"
    "  /* ~1px rim band in logical pixels, supersampled by the job pass. */\n"
    "  float rim = 1.0 - smoothstep(0.0, 0.95, abs(depth - 0.8));\n"
    "  /* No base term: bottom gets no bright rim at all. */\n"
    "  float rim_amt = mix(0.62, 0.98, u_card);\n"
    "  float ra = rim_amt * (0.95 * topw + 0.55 * sidew + 0.82 * botw) * rim;\n"
    "  ra = min(ra, 0.94);\n"
    "  col = mix(col, vec3(0.969, 0.976, 0.988), ra);\n"
    "  /* Very small top refraction falloff; no broad glow. */\n"
    "  float gw = max(u_bezel * 0.55, 2.0);\n"
    "  float it = clamp((depth - 0.9) / gw, 0.0, 1.0);\n"
    "  float inner = mix(0.025, 0.085, u_card) * topw * (1.0 - it) * (1.0 - it);\n"
    "  col = mix(col, vec3(0.969, 0.976, 0.988), inner);\n"
    "  /* Darker bottom lip; never a bright line. */\n"
    "  float lip = mix(0.02, 0.075, u_card);\n"
    "  col *= 1.0 - lip * botw * (1.0 - smoothstep(0.0, 4.0, depth));\n"
    "  col *= 1.0 - mix(0.05, 0.16, u_card) * (1.0 - smoothstep(0.0, 1.0, depth));\n"
    "  /* Very slight neutral dispersion at the rim. */\n"
    "  float ab = (1.0 - smoothstep(0.0, u_bezel * 0.65, depth)) *\n"
    "             1.0 / u_out_size.y;\n"
    "  vec3 ca = vec3(tap(uv + n * ab).r, col.g, tap(uv - n * ab).b);\n"
    "  col = mix(col, ca, 0.06);\n"
    "  col = clamp(col, 0.0, 1.0);\n"
    "  /* Output ARGB8888 memory layout: bytes B,G,R,A. */\n"
    "  gl_FragColor = vec4(col.b, col.g, col.r, alpha);\n"
    "}\n";

struct glass_gpu_ctx {
    bool tried;
    bool ready;
    EGLDisplay dpy;
    EGLContext ctx;
    GLuint prog;
    GLuint src_tex;
    GLuint out_tex;
    GLuint fbo;
    int src_w, src_h;
    int out_w, out_h;
    bool borrowed;
    GLint l_src_size, l_src_origin, l_src_span, l_out_size, l_radius;
    GLint l_bezel, l_lens, l_frost, l_tint, l_tint_amt;
    GLint l_slab_color, l_slab_amt, l_card;
};

static struct glass_gpu_ctx g_gpu;
static const uint32_t *g_src_last;
static int g_src_w_last, g_src_h_last;
static bool g_src_dirty = true;

void glass_gpu_invalidate_source(void)
{
    g_src_dirty = true;
}

static GLuint compile_shader(GLenum type, const char *src)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, NULL);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {0};
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        fprintf(stderr, "[glass-gpu] shader compile failed: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static bool side_egl_init(void)
{
    EGLDisplay dpy = EGL_NO_DISPLAY;
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)
            eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (get_platform != NULL) {
        dpy = get_platform(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY,
                           NULL);
    }
    if (dpy == EGL_NO_DISPLAY) dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY) return false;
    EGLint major = 0, minor = 0;
    if (!eglInitialize(dpy, &major, &minor)) return false;
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        eglTerminate(dpy);
        return false;
    }
    EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8, EGL_NONE,
    };
    EGLConfig cfg = NULL;
    EGLint n = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) {
        eglTerminate(dpy);
        return false;
    }
    EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (ctx == EGL_NO_CONTEXT) {
        eglTerminate(dpy);
        return false;
    }
    EGLSurface surf = EGL_NO_SURFACE;
    if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
        EGLint pb[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
        surf = eglCreatePbufferSurface(dpy, cfg, pb);
        if (surf == EGL_NO_SURFACE || !eglMakeCurrent(dpy, surf, surf, ctx)) {
            if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
            eglDestroyContext(dpy, ctx);
            eglTerminate(dpy);
            return false;
        }
    }
    g_gpu.dpy = dpy;
    g_gpu.ctx = ctx;
    return true;
}

bool glass_gpu_init(void)
{
    if (g_gpu.tried) return g_gpu.ready;
    g_gpu.tried = true;

    /* Compiling/linking must happen in our own context, and the presenter's
     * context must be current again when we return. */
    EGLDisplay prev_dpy = eglGetCurrentDisplay();
    EGLContext prev_ctx = eglGetCurrentContext();
    EGLSurface prev_draw = eglGetCurrentSurface(EGL_DRAW);
    EGLSurface prev_read = eglGetCurrentSurface(EGL_READ);

    bool borrowed = false;
    if (!side_egl_init()) {
        /* Some drivers refuse a second surfaceless display while the
         * presenter already holds an EGL context (EGL_BAD_ACCESS).  Reuse the
         * presenter's current context instead; glass_gpu_render saves and
         * restores the GL state around its pass in that case. */
        if (prev_ctx != EGL_NO_CONTEXT && prev_dpy != EGL_NO_DISPLAY) {
            g_gpu.dpy = prev_dpy;
            g_gpu.ctx = prev_ctx;
            borrowed = true;
            fprintf(stderr,
                    "[glass-gpu] using presenter EGL context for live glass\n");
        } else {
            fprintf(stderr,
                    "[glass-gpu] no EGL/GLES2 context; baked material\n");
            return false;
        }
    }
    GLuint vs = compile_shader(GL_VERTEX_SHADER, glass_vs);
    GLuint fs = vs ? compile_shader(GL_FRAGMENT_SHADER, glass_fs) : 0;
    bool linked_ok = false;
    if (vs && fs) {
        g_gpu.prog = glCreateProgram();
        glAttachShader(g_gpu.prog, vs);
        glAttachShader(g_gpu.prog, fs);
        glBindAttribLocation(g_gpu.prog, 0, "a_pos");
        glLinkProgram(g_gpu.prog);
        GLint linked = 0;
        glGetProgramiv(g_gpu.prog, GL_LINK_STATUS, &linked);
        if (linked) {
            linked_ok = true;
        } else {
            char log[2048] = {0};
            glGetProgramInfoLog(g_gpu.prog, sizeof(log), NULL, log);
            fprintf(stderr, "[glass-gpu] link failed: %s\n", log);
            glDeleteProgram(g_gpu.prog);
            g_gpu.prog = 0;
        }
    } else {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
    }
    if (vs && fs) {
        glDeleteShader(vs);
        glDeleteShader(fs);
    }
    if (!linked_ok) {
        if (prev_ctx != EGL_NO_CONTEXT && prev_dpy != EGL_NO_DISPLAY)
            eglMakeCurrent(prev_dpy, prev_draw, prev_read, prev_ctx);
        else
            eglMakeCurrent(g_gpu.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE,
                           EGL_NO_CONTEXT);
        return false;
    }
    g_gpu.l_src_size = glGetUniformLocation(g_gpu.prog, "u_src_size");
    g_gpu.l_src_origin = glGetUniformLocation(g_gpu.prog, "u_src_origin");
    g_gpu.l_src_span = glGetUniformLocation(g_gpu.prog, "u_src_span");
    g_gpu.l_out_size = glGetUniformLocation(g_gpu.prog, "u_out_size");
    g_gpu.l_radius = glGetUniformLocation(g_gpu.prog, "u_radius");
    g_gpu.l_bezel = glGetUniformLocation(g_gpu.prog, "u_bezel");
    g_gpu.l_lens = glGetUniformLocation(g_gpu.prog, "u_lens");
    g_gpu.l_frost = glGetUniformLocation(g_gpu.prog, "u_frost");
    g_gpu.l_tint = glGetUniformLocation(g_gpu.prog, "u_tint");
    g_gpu.l_tint_amt = glGetUniformLocation(g_gpu.prog, "u_tint_amt");
    g_gpu.l_slab_color = glGetUniformLocation(g_gpu.prog, "u_slab_color");
    g_gpu.l_slab_amt = glGetUniformLocation(g_gpu.prog, "u_slab_amt");
    g_gpu.l_card = glGetUniformLocation(g_gpu.prog, "u_card");
    glGenTextures(1, &g_gpu.src_tex);
    glGenTextures(1, &g_gpu.out_tex);
    glGenFramebuffers(1, &g_gpu.fbo);
    if (prev_ctx != EGL_NO_CONTEXT && prev_dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(prev_dpy, prev_draw, prev_read, prev_ctx);
    } else {
        eglMakeCurrent(g_gpu.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE,
                       EGL_NO_CONTEXT);
    }
    g_gpu.borrowed = borrowed;
    g_gpu.ready = true;
    fprintf(stderr, "[glass-gpu] live GLES2 liquid-glass material ready%s\n",
            borrowed ? " (borrowed context)" : "");
    return true;
}

bool glass_gpu_ready(void)
{
    return g_gpu.ready;
}

void glass_gpu_shutdown(void)
{
    if (!g_gpu.ready) return;
    bool borrowed = g_gpu.borrowed;
    EGLDisplay prev_dpy = eglGetCurrentDisplay();
    EGLContext prev_ctx = eglGetCurrentContext();
    EGLSurface prev_draw = eglGetCurrentSurface(EGL_DRAW);
    EGLSurface prev_read = eglGetCurrentSurface(EGL_READ);
    bool switched = prev_ctx != g_gpu.ctx;
    if (switched && g_gpu.ctx != EGL_NO_CONTEXT) {
        eglMakeCurrent(g_gpu.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, g_gpu.ctx);
    }
    if (g_gpu.src_tex) glDeleteTextures(1, &g_gpu.src_tex);
    if (g_gpu.out_tex) glDeleteTextures(1, &g_gpu.out_tex);
    if (g_gpu.fbo) glDeleteFramebuffers(1, &g_gpu.fbo);
    if (g_gpu.prog) glDeleteProgram(g_gpu.prog);
    if (switched && prev_ctx != EGL_NO_CONTEXT && prev_dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(prev_dpy, prev_draw, prev_read, prev_ctx);
    }
    if (!borrowed) {
        if (g_gpu.ctx != EGL_NO_CONTEXT) {
            if (prev_ctx == EGL_NO_CONTEXT || prev_ctx == g_gpu.ctx)
                eglMakeCurrent(g_gpu.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE,
                               EGL_NO_CONTEXT);
            eglDestroyContext(g_gpu.dpy, g_gpu.ctx);
        }
        if (g_gpu.dpy != EGL_NO_DISPLAY) eglTerminate(g_gpu.dpy);
    }
    memset(&g_gpu, 0, sizeof(g_gpu));
    g_gpu.tried = true;
}

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void material_for(const GlassGpuJob *j, float *bezel, float *lens,
                         float *frost)
{
    float h = (float)j->h;
    float m = (float)(j->w < j->h ? j->w : j->h);
    bool pill = j->liquid || j->kind == GLASS_PILL ||
                j->kind == GLASS_PILL_BAR;
    if (j->liquid) {
        *bezel = clampf(h * 0.16f, 6.0f, 40.0f);
        *lens = clampf(h * 0.16f, 4.0f, 32.0f);
        *frost = clampf(h * 0.0275f, 0.75f, 6.0f);
    } else if (j->is_bar || j->kind == GLASS_BAR) {
        *bezel = clampf(h * 0.20f, 8.0f, 48.0f);
        *lens = clampf(h * 0.10f, 3.0f, 18.0f);
        *frost = clampf(h * 0.035f, 1.0f, 8.0f);
    } else if (j->card) {
        *bezel = clampf(h * 0.22f, 8.0f, 44.0f);
        *lens = clampf(h * 0.14f, 5.0f, 24.0f);
        *frost = clampf(h * 0.030f, 1.0f, 7.0f);
    } else if (pill) {
        *bezel = clampf(h * 0.18f, 6.0f, 40.0f);
        *lens = clampf(h * 0.18f, 4.0f, 30.0f);
        *frost = clampf(h * 0.030f, 1.0f, 7.0f);
    } else {
        *bezel = clampf(m * 0.045f, 8.0f, 28.0f);
        *lens = clampf(m * 0.02f, 1.0f, 10.0f);
        *frost = clampf(m * 0.02f, 2.0f, 14.0f);
    }
}

bool glass_gpu_render(const uint32_t *src, int sw, int sh, int out_w,
                      int out_h, const GlassGpuJob *jobs, int job_count)
{
    if (!g_gpu.ready || src == NULL || sw <= 0 || sh <= 0 || out_w <= 0 ||
        out_h <= 0 || jobs == NULL || job_count <= 0) {
        return false;
    }

    /* Save and restore the thread's EGL state: SDL's presenter may own it. */
    EGLDisplay prev_dpy = eglGetCurrentDisplay();
    EGLContext prev_ctx = eglGetCurrentContext();
    EGLSurface prev_draw = eglGetCurrentSurface(EGL_DRAW);
    EGLSurface prev_read = eglGetCurrentSurface(EGL_READ);
    bool switched = eglGetCurrentContext() != g_gpu.ctx;
    if (switched) {
        if (!eglMakeCurrent(g_gpu.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE,
                            g_gpu.ctx)) {
            fprintf(stderr, "[glass-gpu] eglMakeCurrent failed\n");
            return false;
        }
    }

    bool ok = false;
    uint8_t *readback = NULL;
    size_t rb_cap = 0;

    /* When borrowing the presenter's context we must leave its GL state
     * exactly as we found it. */
    GLint prev_fbo = 0, prev_prog = 0, prev_tex = 0, prev_active = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLboolean prev_blend = GL_FALSE, prev_scissor = GL_FALSE;
    GLboolean prev_depth = GL_FALSE, prev_attrib = GL_FALSE;
    if (g_gpu.borrowed) {
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
        glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
        glActiveTexture((GLenum)prev_active);
        glGetIntegerv(GL_VIEWPORT, prev_viewport);
        prev_blend = glIsEnabled(GL_BLEND);
        prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
        prev_depth = glIsEnabled(GL_DEPTH_TEST);
        GLint attrib_enabled = 0;
        glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED,
                            &attrib_enabled);
        prev_attrib = attrib_enabled ? GL_TRUE : GL_FALSE;
    }

    /* The wallpaper is static while the UI scrolls.  Re-uploading the whole
     * 1920x1080 buffer on every glass pass cost ~200 ms per frame; upload it
     * only when the source pointer or size changes (or after a wallpaper
     * refresh explicitly invalidates it). */
    if (g_src_dirty || g_gpu.src_w != sw || g_gpu.src_h != sh) {
        glBindTexture(GL_TEXTURE_2D, g_gpu.src_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sw, sh, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, sw, sh, GL_RGBA,
                        GL_UNSIGNED_BYTE, src);
        glBindTexture(GL_TEXTURE_2D, 0);
        g_gpu.src_w = sw;
        g_gpu.src_h = sh;
        g_src_last = src;
        g_src_w_last = sw;
        g_src_h_last = sh;
        g_src_dirty = false;
    } else if (src != g_src_last) {
        glBindTexture(GL_TEXTURE_2D, g_gpu.src_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, sw, sh, GL_RGBA,
                        GL_UNSIGNED_BYTE, src);
        glBindTexture(GL_TEXTURE_2D, 0);
        g_src_last = src;
    }

    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glUseProgram(g_gpu.prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_gpu.src_tex);
    glUniform1i(glGetUniformLocation(g_gpu.prog, "u_tex"), 0);
    glUniform2f(g_gpu.l_src_size, (float)sw, (float)sh);
    glEnableVertexAttribArray(0);
    static const GLfloat verts[] = {
        -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f,
    };
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, verts);
    float sx = (float)sw / (float)out_w;
    float sy = (float)sh / (float)out_h;

    for (int i = 0; i < job_count; i++) {
        const GlassGpuJob *j = &jobs[i];
        if (j->dst == NULL || j->w <= 0 || j->h <= 0) continue;

        /* Supersample the entire job.  Rim geometry therefore lands on
         * subpixels and the 1px white line gets true coverage instead of a
         * staircase.  Large jobs step down to 2x to bound memory. */
        int ss = ((long)j->w * j->h <= 300000L) ? 2 : 1;
        int rw = j->w * ss;
        int rh = j->h * ss;

        if (g_gpu.out_w != rw || g_gpu.out_h != rh) {
            glBindTexture(GL_TEXTURE_2D, g_gpu.out_tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rw, rh, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindFramebuffer(GL_FRAMEBUFFER, g_gpu.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, g_gpu.out_tex, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) !=
                GL_FRAMEBUFFER_COMPLETE) {
                fprintf(stderr, "[glass-gpu] FBO incomplete\n");
                goto done;
            }
            g_gpu.out_w = rw;
            g_gpu.out_h = rh;
        }

        size_t need = (size_t)rw * (size_t)rh * 4u;
        if (need > rb_cap) {
            uint8_t *nb = realloc(readback, need);
            if (nb == NULL) goto done;
            readback = nb;
            rb_cap = need;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, g_gpu.fbo);
        glViewport(0, 0, rw, rh);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glUniform2f(g_gpu.l_src_origin, (float)j->x * sx, (float)j->y * sy);
        glUniform2f(g_gpu.l_src_span, (float)j->w * sx, (float)j->h * sy);
        /* Logical size: the shader stays resolution independent while the
         * viewport samples it at ss x ss. */
        glUniform2f(g_gpu.l_out_size, (float)j->w, (float)j->h);

        float radius = (float)j->radius;
        float minr = (float)(j->w < j->h ? j->w : j->h) * 0.5f;
        if (radius < 1.0f) radius = minr * 0.35f;
        if (radius > minr) radius = minr;
        glUniform1f(g_gpu.l_radius, radius);

        float bezel, lens, frost;
        material_for(j, &bezel, &lens, &frost);
        glUniform1f(g_gpu.l_bezel, bezel);
        glUniform1f(g_gpu.l_lens, lens);
        glUniform1f(g_gpu.l_frost, frost);

        uint32_t sc = j->slab_color & 0xFFFFFFu;
        glUniform3f(g_gpu.l_slab_color,
                    (float)((sc >> 16) & 0xFF) / 255.0f,
                    (float)((sc >> 8) & 0xFF) / 255.0f,
                    (float)(sc & 0xFF) / 255.0f);
        glUniform1f(g_gpu.l_slab_amt, j->slab_amt);
        glUniform1f(g_gpu.l_card, j->card ? 1.0f : 0.0f);
        uint32_t c = j->tint_color & 0xFFFFFFu;
        glUniform3f(g_gpu.l_tint, (float)((c >> 16) & 0xFF) / 255.0f,
                    (float)((c >> 8) & 0xFF) / 255.0f,
                    (float)(c & 0xFF) / 255.0f);
        float amt = (float)(j->tint > 0 ? j->tint : 0) / 255.0f;
        if (amt > 0.80f) amt = 0.80f;
        glUniform1f(g_gpu.l_tint_amt, amt);

        /* Resizing the FBO binds out_tex to the active unit.  Rebind the
         * backdrop or the shader samples its own render target (solid body,
         * black corners, lost transparency). */
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g_gpu.src_tex);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, readback);

        /* Resolve ss x ss with premultiplied alpha so edges do not get a
         * dark fringe and the rim coverage stays smooth. */
        int n = ss * ss;
        for (int oy = 0; oy < j->h; oy++) {
            uint32_t *drow = j->dst + (size_t)oy * (size_t)j->w;
            for (int ox = 0; ox < j->w; ox++) {
                float asum = 0.0f, rsum = 0.0f, gsum = 0.0f, bsum = 0.0f;
                for (int yy = 0; yy < ss; yy++) {
                    int ry = rh - 1 - (oy * ss + yy);
                    const uint8_t *r = readback +
                        ((size_t)ry * (size_t)rw + (size_t)(ox * ss)) * 4u;
                    for (int xx = 0; xx < ss; xx++) {
                        float a = (float)r[xx * 4 + 3] / 255.0f;
                        asum += a;
                        rsum += (float)r[xx * 4 + 2] * a;
                        gsum += (float)r[xx * 4 + 1] * a;
                        bsum += (float)r[xx * 4 + 0] * a;
                    }
                }
                int a8 = (int)(asum * 255.0f / (float)n + 0.5f);
                int r8 = asum > 0.0001f ?
                    (int)(rsum / asum + 0.5f) : 0;
                int g8 = asum > 0.0001f ?
                    (int)(gsum / asum + 0.5f) : 0;
                int b8 = asum > 0.0001f ?
                    (int)(bsum / asum + 0.5f) : 0;
                drow[ox] = ((uint32_t)(a8 > 255 ? 255 : a8) << 24) |
                           ((uint32_t)(r8 > 255 ? 255 : r8) << 16) |
                           ((uint32_t)(g8 > 255 ? 255 : g8) << 8) |
                           (uint32_t)(b8 > 255 ? 255 : b8);
            }
        }
    }
    glDisableVertexAttribArray(0);
    ok = true;

done:
    free(readback);
    if (g_gpu.borrowed) {
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
        glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2],
                   prev_viewport[3]);
        glUseProgram((GLuint)prev_prog);
        glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
        glActiveTexture((GLenum)prev_active);
        if (!prev_attrib) glDisableVertexAttribArray(0);
        if (prev_blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if (prev_scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        if (prev_depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glUseProgram(0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    if (switched) {
        if (prev_ctx != EGL_NO_CONTEXT && prev_dpy != EGL_NO_DISPLAY) {
            eglMakeCurrent(prev_dpy, prev_draw, prev_read, prev_ctx);
        } else {
            eglMakeCurrent(g_gpu.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE,
                           EGL_NO_CONTEXT);
        }
    }
    return ok;
}

#endif /* __APPLE__ / __linux__ */
