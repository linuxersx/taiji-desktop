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

#include <SDL3/SDL.h>
#include <unistd.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <utility>
#include <unordered_map>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>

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
uniform sampler2D u_slide_from;
uniform float u_fade;
uniform float u_flip;
uniform vec2 u_size;
uniform vec2 u_img_size;
uniform vec4 u_focus;
uniform float u_focus_on;
uniform float u_phase;
uniform float u_focus_r;
uniform vec3 u_focus_c1;
uniform vec3 u_focus_c2;
uniform float u_focus_rainbow;
uniform float u_slide_on;
uniform float u_slide_t;
uniform float u_slide_px;
uniform vec2 u_slide_band;
uniform float u_crt_on;
uniform float u_crt_t;
uniform float u_page_on;
uniform vec4 u_page_rect;
uniform float u_page_radius;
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
        vec2 suv = vec2(src.x, u_flip > 0.5 ? 1.0 - src.y : src.y);
        vec4 cu = texture(u_overlay, clamp(suv, 0.0, 1.0));
        float inx = step(0.0, src.x) * step(src.x, 1.0);
        float iny = step(0.0, src.y) * step(src.y, 1.0);
        float inside = inx * iny;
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
    vec2 tuv = vec2(v_uv.x, u_flip > 0.5 ? 1.0 - v_uv.y : v_uv.y);
    vec4 ui;
    if (u_slide_on > 0.5 && u_flip > 0.5) {
        vec2 pxy = vec2(v_uv.x * u_img_size.x, (1.0 - v_uv.y) * u_img_size.y);
        if (pxy.y >= u_slide_band.x && pxy.y <= u_slide_band.y) {
            float s = u_slide_px;
            float t = u_slide_t;
            float dx = (1.0 - t) * s;
            float unew = pxy.x - dx;
            if (unew >= 0.0 && unew <= u_img_size.x) {
                ui = texture(u_overlay, vec2(unew / u_img_size.x,
                                             pxy.y / u_img_size.y));
            } else {
                float pold = clamp(pxy.x + t * s, 0.0, u_img_size.x);
                ui = texture(u_slide_from, vec2(pold / u_img_size.x,
                                                1.0 - pxy.y / u_img_size.y));
            }
        } else {
            ui = texture(u_overlay, tuv);
        }
    } else {
        ui = texture(u_overlay, tuv);
    }
    /* LVGL stores straight (non-premultiplied) ARGB.  Keep the surface alpha:
     * transparent desktop pixels must let the compositor wallpaper show
     * through instead of being flattened to opaque black. */
    vec3 c = ui.rgb * ui.a;
    float out_a = ui.a;

    if (u_page_on > 0.5) {
        vec2 pp = vec2(v_uv.x * u_img_size.x,
                       (1.0 - v_uv.y) * u_img_size.y);
        vec2 hsz = u_page_rect.zw * 0.5;
        vec2 ctr = u_page_rect.xy + hsz;
        float rad = min(u_page_radius, min(hsz.x, hsz.y));
        vec2 dq = abs(pp - ctr) - hsz + vec2(rad);
        float sd = length(max(dq, vec2(0.0))) +
                   min(max(dq.x, dq.y), 0.0) - rad;
        float cov = clamp(0.5 - sd, 0.0, 1.0);
        /* The tiled grid pass already drew the panel background and tiles
         * beneath this overlay pass; punch a rounded hole so the old LVGL
         * grid cannot show through, while leaving focus-ring drawing intact. */
        c *= (1.0 - cov);
        out_a *= (1.0 - cov);
    }

    if (u_focus_on > 0.5) {
        vec2 p = vec2(v_uv.x * u_size.x, (1.0 - v_uv.y) * u_size.y);
        vec2 fq = abs(p - (u_focus.xy + u_focus.zw * 0.5)) -
                  u_focus.zw * 0.5;
        if (fq.x > 8.0 || fq.y > 8.0) {
            o_color = vec4(c * u_fade, out_a * u_fade);
            return;
        }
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


const char* kZoomFS = R"GLSL(
#version 300 es
precision highp float;
in vec2 v_uv;
uniform sampler2D u_img;
uniform vec2 u_sz;
uniform float u_radius;
uniform float u_alpha;
out vec4 o_color;

float sdRound(vec2 p, vec2 b, float r)
{
    vec2 q = abs(p) - b + vec2(r);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

void main()
{
    vec2 q = v_uv * u_sz;
    vec2 p = q - u_sz * 0.5;
    vec2 b = max(u_sz * 0.5 - vec2(1.0), vec2(1.0));
    float r = min(u_radius, min(b.x, b.y));
    float sd = sdRound(p, b, r);
    float aa = max(length(vec2(dFdx(sd), dFdy(sd))), 1e-3);
    float cov = clamp(0.5 - sd / aa, 0.0, 1.0);
    if (cov <= 0.002) discard;
    vec4 c = texture(u_img, vec2(v_uv.x, 1.0 - v_uv.y));
    float a = c.a * cov * u_alpha;
    o_color = vec4(c.rgb * a, a);
}
)GLSL";

const char* kTileFS = R"GLSL(
#version 300 es
precision highp float;
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec2 u_img_size;
uniform vec4 u_rect;
uniform vec4 u_panel;
uniform float u_panel_radius;
uniform float u_tile_radius;
uniform float u_fade;
uniform float u_placeholder;
uniform vec4 u_color;
out vec4 o_color;

void main()
{
    vec2 p = vec2(v_uv.x * u_img_size.x, (1.0 - v_uv.y) * u_img_size.y);
    vec2 hsz = u_panel.zw * 0.5;
    vec2 ctr = u_panel.xy + hsz;
    float rad = min(u_panel_radius, min(hsz.x, hsz.y));
    vec2 dq = abs(p - ctr) - hsz + vec2(rad);
    float psd = length(max(dq, vec2(0.0))) + min(max(dq.x, dq.y), 0.0) - rad;
    if (psd > 0.5) discard;
    float pcov = clamp(0.5 - psd, 0.0, 1.0);
    vec2 q = (p - u_rect.xy) / max(u_rect.zw, vec2(1.0));
    if (q.x < 0.0 || q.x > 1.0 || q.y < 0.0 || q.y > 1.0) discard;
    vec4 c;
    float cov = 1.0;
    if (u_placeholder > 0.5) {
        vec2 lp = q * u_rect.zw - u_rect.zw * 0.5;
        vec2 b = max(u_rect.zw * 0.5 - vec2(1.0), vec2(1.0));
        float tr = min(u_tile_radius, min(b.x, b.y));
        vec2 tq = abs(lp) - b + vec2(tr);
        float tsd = length(max(tq, vec2(0.0))) + min(max(tq.x, tq.y), 0.0) - tr;
        cov = clamp(0.5 - tsd, 0.0, 1.0);
        c = u_color;
    } else {
        c = texture(u_tex, q);
        if (u_tile_radius > 0.5) {
            vec2 lp = q * u_rect.zw - u_rect.zw * 0.5;
            vec2 b = max(u_rect.zw * 0.5 - vec2(1.0), vec2(1.0));
            float tr = min(u_tile_radius, min(b.x, b.y));
            vec2 tq = abs(lp) - b + vec2(tr);
            float tsd = length(max(tq, vec2(0.0))) +
                        min(max(tq.x, tq.y), 0.0) - tr;
            cov = clamp(0.5 - tsd, 0.0, 1.0);
        }
    }
    float a = c.a * cov * pcov * u_fade;
    if (a <= 0.001) discard;
    o_color = vec4(c.rgb * a, a);
}
)GLSL";

const char* kGlassVS = R"GLSL(
#version 300 es
out vec2 v_uv;
void main()
{
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

const char* kGlassFS = R"GLSL(
#version 300 es
precision highp float;
in vec2 v_uv;
uniform sampler2D u_wall;
uniform sampler2D u_page;
uniform float u_modal;
uniform float u_dialog;
uniform vec2 u_screen;
uniform vec4 u_rect;
uniform float u_radius;
uniform vec3 u_tint;
uniform float u_tint_amt;
uniform float u_alpha;
uniform float u_active;
uniform float u_edge;      /* width of the refracting rim, logical px */
uniform float u_refract;   /* max sample displacement, logical px */
uniform float u_disp;      /* relative per-channel spread of the displacement */
uniform float u_blur_lod;  /* mip level used for the frosted body */
uniform float u_highlight; /* 0..1 specular strength */
uniform float u_sharp_rim; /* 0..1 how much clear backdrop shows in the rim */
out vec4 o_color;

float sdRound(vec2 p, vec2 b, float r)
{
    vec2 q = abs(p) - b + vec2(r);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

vec3 wallAt(vec2 px, float lod)
{
    vec2 uv = clamp(px / u_screen, vec2(0.001), vec2(0.999));
    return textureLod(u_wall, uv, lod).bgr;
}

vec4 pageAt(vec2 px, float lod)
{
    vec2 uv = clamp(px / u_screen, vec2(0.001), vec2(0.999));
    vec2 puv = vec2(uv.x, 1.0 - uv.y);
    return textureLod(u_page, puv, lod);
}

/* A few taps at the chosen mip hide the box-filter structure of the mip
 * chain without any per-pixel blur loop. */
vec3 wallBlur(vec2 px, float lod)
{
    float s = exp2(lod) * 0.75;
    vec3 c = wallAt(px, lod) * 0.4;
    c += wallAt(px + vec2(s, 0.0), lod) * 0.15;
    c += wallAt(px - vec2(s, 0.0), lod) * 0.15;
    c += wallAt(px + vec2(0.0, s), lod) * 0.15;
    c += wallAt(px - vec2(0.0, s), lod) * 0.15;
    return c;
}

vec4 pageBlur(vec2 px, float lod)
{
    float s = exp2(lod) * 0.75;
    vec4 c = pageAt(px, lod) * 0.4;
    c += pageAt(px + vec2(s, 0.0), lod) * 0.15;
    c += pageAt(px - vec2(s, 0.0), lod) * 0.15;
    c += pageAt(px + vec2(0.0, s), lod) * 0.15;
    c += pageAt(px - vec2(0.0, s), lod) * 0.15;
    return c;
}

vec3 wallSharp(vec2 px, vec2 off, float disp)
{
    vec3 c;
    c.r = wallAt(px + off * (1.0 + disp), 0.0).r;
    c.g = wallAt(px + off, 0.0).g;
    c.b = wallAt(px + off * (1.0 - disp), 0.0).b;
    return c;
}

vec3 pageSharp(vec2 px, vec2 off, float disp)
{
    vec3 c;
    c.r = pageAt(px + off * (1.0 + disp), 0.0).r;
    c.g = pageAt(px + off, 0.0).g;
    c.b = pageAt(px + off * (1.0 - disp), 0.0).b;
    return c;
}

vec3 pageDim(vec3 c)
{
    float pl = dot(c, vec3(0.2126, 0.7152, 0.0722));
    return mix(vec3(pl), c, 0.80) * 0.80;
}

void main()
{
    vec2 sz = u_rect.zw;
    vec2 q = v_uv * sz;
    vec2 p = q - sz * 0.5;
    vec2 b = max(sz * 0.5 - vec2(1.0), vec2(1.0));
    float r = min(u_radius, min(b.x, b.y));
    float sd = sdRound(p, b, r);
    float d = -sd;
    /* Analytic coverage straight from the signed distance: no supersampling
     * pass and no CPU resolve needed. */
    float aa = max(length(vec2(dFdx(sd), dFdy(sd))), 1e-3);
    float cov = clamp(0.5 - sd / aa, 0.0, 1.0);
    float alpha = cov * u_alpha;
    if (alpha <= 0.002) discard;

    float depth = max(d, 0.0);
    /* Outward normal in top-left screen coordinates (y down). */
    float e = 1.0;
    vec2 g = vec2(sdRound(p + vec2(e, 0.0), b, r) - sdRound(p - vec2(e, 0.0), b, r),
                  sdRound(p + vec2(0.0, e), b, r) - sdRound(p - vec2(0.0, e), b, r));
    float gl = length(g);
    vec2 n = gl > 1e-5 ? vec2(g.x, -g.y) / gl : vec2(0.0);

    /* Fragment position in top-left screen coordinates. */
    vec2 qt = vec2(q.x, sz.y - q.y);
    vec2 px = u_rect.xy + qt;

    /* Circular lens cross-section: max displacement at the rim, zero at the
     * inner edge of the rim. */
    float t = clamp(1.0 - depth / max(u_edge, 1.0), 0.0, 1.0);
    float profile = 1.0 - sqrt(max(1.0 - t * t, 0.0));
    vec2 off = -n * u_refract * profile;

    vec2 pShift = px + off;
    vec3 col;
    if (u_modal > 0.5) {
        vec4 pg = pageBlur(pShift, u_blur_lod);
        vec3 wallB = wallBlur(pShift, u_blur_lod);
        col = mix(wallB, pageDim(pg.rgb), pg.a);
    } else {
        col = wallBlur(pShift, u_blur_lod);
    }

    /* The rim stays clearer and shows the refracted backdrop with a touch of
     * chromatic dispersion; the body is the frosted mip sample. */
    float rimW = clamp(1.0 - depth / max(u_edge * 1.6, 1.0), 0.0, 1.0) * u_sharp_rim;
    if (rimW > 0.02) {
        vec3 sharp;
        if (u_modal > 0.5) {
            vec3 ws = wallSharp(px, off, u_disp);
            vec3 ps = pageDim(pageSharp(px, off, u_disp));
            float pa = pageAt(px, 0.0).a;
            sharp = mix(ws, ps, pa);
        } else {
            sharp = wallSharp(px, off, u_disp);
        }
        col = mix(col, sharp, rimW);
    }

    /* Vibrancy: content under the glass reads a little richer, as on macOS. */
    float luma = dot(col, vec3(0.2126, 0.7152, 0.0722));
    col = mix(vec3(luma), col, 1.0 + 0.22 * u_highlight) * (1.0 + 0.04 * u_highlight);

    /* Neutral frosted lift + theme tint, matching the baked material's body. */
    float small = step(sz.x, 180.0);
    float pill = step(220.0, sz.x) * step(sz.y, 150.0);
    if (u_dialog <= 0.5) {
        col = mix(col, vec3(0.58, 0.64, 0.74), 0.10 + 0.10 * small + 0.02 * pill);
        col = mix(col, u_tint, u_tint_amt * (1.0 - 0.40 * small));
    }
    if (u_active > 0.5) col = mix(col, vec3(0.20, 0.62, 0.98), 0.12);

    /* Directional light: crisp specular line along the rim, softer inner
     * glow facing the light, top sheen, and a subtle dark bevel. */
    vec2 lightDir = normalize(vec2(-0.6, -0.8));
    float lit = clamp(dot(n, lightDir), 0.0, 1.0);
    float back = clamp(dot(n, -lightDir), 0.0, 1.0);
    float hl = u_highlight;
    float rimLine = 1.0 - smoothstep(0.0, 1.6, depth);
    float glow = clamp(1.0 - depth / max(u_edge * 1.6, 1.0), 0.0, 1.0);
    col += hl * rimLine * (0.22 + 0.78 * lit + 0.35 * back);
    col += hl * glow * glow * lit * 0.16;
    float sheen = clamp(1.0 - qt.y / max(sz.y, 1.0), 0.0, 1.0);
    col += hl * 0.045 * sheen * sheen;

    /* Dark outer contour, stronger along the lower lip, keeps the shape
     * readable on bright wallpapers. */
    float bot = clamp(n.y, 0.0, 1.0);
    col *= 1.0 - (0.06 + 0.12 * bot) * (1.0 - smoothstep(0.0, 2.0, depth));

    /* Bevel shade on dark/clear glass, faded out on light/high-tint panels. */
    float band = smoothstep(0.0, u_edge * 0.5, depth) *
                 (1.0 - smoothstep(u_edge * 0.5, u_edge * 1.3, depth));
    float cl = dot(clamp(col, 0.0, 1.0), vec3(0.2126, 0.7152, 0.0722));
    float shadeWeight = 0.025 * (1.0 - smoothstep(0.50, 0.88, cl));
    col *= 1.0 - shadeWeight * band * (1.0 - lit);

    col = clamp(col, 0.0, 1.0);
    o_color = vec4(col * alpha, alpha);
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

/* Same cubic-bezier(0, 0, 0.58, 1) curve as LVGL's lv_anim_path_ease_out,
 * used by the control-centre focus frame move. */
static float focus_ease_out(float t)
{
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    const float x1 = 0.0f, x2 = 0.58f;
    float u = t;
    for (int i = 0; i < 6; i++) {
        float mu = 1.0f - u;
        float x = 3.0f * mu * mu * u * x1 + 3.0f * mu * u * u * x2 + u * u * u;
        float dx = 3.0f * mu * mu * x1 + 6.0f * mu * u * (x2 - x1) +
                   3.0f * u * u * (1.0f - x2);
        if (dx < 0.0f) dx = -dx;
        if (dx < 1e-5f) break;
        float nu = u - (x - t) / dx;
        if (nu < 0.0f) nu = 0.0f;
        if (nu > 1.0f) nu = 1.0f;
        u = nu;
    }
    float mu = 1.0f - u;
    /* y control points are 0 and 1. */
    return 3.0f * mu * u * u + u * u * u;
}

class GLESPresenter final : public Presenter {
public:
    struct GridTileTex {
        GLuint tex = 0;
        int w = 0;
        int h = 0;
    };
    struct GridTileDraw {
        int id = 0;
        float x = 0, y = 0, w = 0, h = 0, radius = 0;
        uint32_t color = 0;
    };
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
        pg_loc_on_ = glGetUniformLocation(prog_, "u_page_on");
        pg_loc_rect_ = glGetUniformLocation(prog_, "u_page_rect");
        pg_loc_radius_ = glGetUniformLocation(prog_, "u_page_radius");
        glGenVertexArrays(1, &vao_);
        GLuint gvs = compile(GL_VERTEX_SHADER, kGlassVS, err);
        GLuint gfs = gvs ? compile(GL_FRAGMENT_SHADER, kGlassFS, err) : 0;
        if (gvs && gfs) {
            glass_prog_ = glCreateProgram();
            glAttachShader(glass_prog_, gvs);
            glAttachShader(glass_prog_, gfs);
            glLinkProgram(glass_prog_);
            GLint glink = 0;
            glGetProgramiv(glass_prog_, GL_LINK_STATUS, &glink);
            glass_ok_ = glink != 0;
            if (!glass_ok_) {
                char glog[2048] = {0};
                glGetProgramInfoLog(glass_prog_, sizeof(glog), nullptr, glog);
                fprintf(stderr, "[presenter] glass link failed: %s\n", glog);
                glDeleteProgram(glass_prog_);
                glass_prog_ = 0;
            }
        }
        if (gvs) glDeleteShader(gvs);
        if (gfs) glDeleteShader(gfs);
        {
            GLuint zvs = compile(GL_VERTEX_SHADER, kVS, err);
            GLuint zfs = zvs ? compile(GL_FRAGMENT_SHADER, kZoomFS, err) : 0;
            if (zvs && zfs) {
                zoom_prog_ = glCreateProgram();
                glAttachShader(zoom_prog_, zvs);
                glAttachShader(zoom_prog_, zfs);
                glLinkProgram(zoom_prog_);
                GLint zlink = 0;
                glGetProgramiv(zoom_prog_, GL_LINK_STATUS, &zlink);
                zoom_ok_ = zlink != 0;
                if (!zoom_ok_) {
                    char zlog[2048] = {0};
                    glGetProgramInfoLog(zoom_prog_, sizeof(zlog), nullptr, zlog);
                    fprintf(stderr, "[presenter] zoom link failed: %s\n", zlog);
                    glDeleteProgram(zoom_prog_);
                    zoom_prog_ = 0;
                } else {
                    zoom_loc_img_ = glGetUniformLocation(zoom_prog_, "u_img");
                    zoom_loc_sz_ = glGetUniformLocation(zoom_prog_, "u_sz");
                    zoom_loc_radius_ = glGetUniformLocation(zoom_prog_, "u_radius");
                    zoom_loc_alpha_ = glGetUniformLocation(zoom_prog_, "u_alpha");
                }
            }
            if (zvs) glDeleteShader(zvs);
            if (zfs) glDeleteShader(zfs);
        }
        {
            GLuint tvs = compile(GL_VERTEX_SHADER, kVS, err);
            GLuint tfs = tvs ? compile(GL_FRAGMENT_SHADER, kTileFS, err) : 0;
            if (tvs && tfs) {
                tile_prog_ = glCreateProgram();
                glAttachShader(tile_prog_, tvs);
                glAttachShader(tile_prog_, tfs);
                glLinkProgram(tile_prog_);
                GLint tlink = 0;
                glGetProgramiv(tile_prog_, GL_LINK_STATUS, &tlink);
                if (tlink) {
                    tile_loc_tex_ = glGetUniformLocation(tile_prog_, "u_tex");
                    tile_loc_img_size_ = glGetUniformLocation(tile_prog_, "u_img_size");
                    tile_loc_rect_ = glGetUniformLocation(tile_prog_, "u_rect");
                    tile_loc_panel_ = glGetUniformLocation(tile_prog_, "u_panel");
                    tile_loc_panel_radius_ = glGetUniformLocation(tile_prog_, "u_panel_radius");
                    tile_loc_tile_radius_ = glGetUniformLocation(tile_prog_, "u_tile_radius");
                    tile_loc_fade_ = glGetUniformLocation(tile_prog_, "u_fade");
                    tile_loc_placeholder_ = glGetUniformLocation(tile_prog_, "u_placeholder");
                    tile_loc_color_ = glGetUniformLocation(tile_prog_, "u_color");
                } else {
                    char tlog[2048] = {0};
                    glGetProgramInfoLog(tile_prog_, sizeof(tlog), nullptr, tlog);
                    fprintf(stderr, "[presenter] tile link failed: %s\n", tlog);
                    glDeleteProgram(tile_prog_);
                    tile_prog_ = 0;
                }
            }
            if (tvs) glDeleteShader(tvs);
            if (tfs) glDeleteShader(tfs);
        }
        if (glass_ok_) {
            gl_.wall = glGetUniformLocation(glass_prog_, "u_wall");
            gl_.page = glGetUniformLocation(glass_prog_, "u_page");
            gl_.modal = glGetUniformLocation(glass_prog_, "u_modal");
            gl_.dialog = glGetUniformLocation(glass_prog_, "u_dialog");
            gl_.screen = glGetUniformLocation(glass_prog_, "u_screen");
            gl_.rect = glGetUniformLocation(glass_prog_, "u_rect");
            gl_.radius = glGetUniformLocation(glass_prog_, "u_radius");
            gl_.tint = glGetUniformLocation(glass_prog_, "u_tint");
            gl_.tint_amt = glGetUniformLocation(glass_prog_, "u_tint_amt");
            gl_.alpha = glGetUniformLocation(glass_prog_, "u_alpha");
            gl_.active = glGetUniformLocation(glass_prog_, "u_active");
            gl_.edge = glGetUniformLocation(glass_prog_, "u_edge");
            gl_.refract = glGetUniformLocation(glass_prog_, "u_refract");
            gl_.disp = glGetUniformLocation(glass_prog_, "u_disp");
            gl_.blur_lod = glGetUniformLocation(glass_prog_, "u_blur_lod");
            gl_.highlight = glGetUniformLocation(glass_prog_, "u_highlight");
            gl_.sharp_rim = glGetUniformLocation(glass_prog_, "u_sharp_rim");
            fprintf(stderr, "[presenter] presenter-side glass enabled (gpu mip/lens v2)\n");
        }
        const char* renderer = (const char*)glGetString(GL_RENDERER);
        const char* version = (const char*)glGetString(GL_VERSION);
        name_ = std::string("GLES ") + (version ? version : "?") + " / " +
                (renderer ? renderer : "?");
        return true;
    }

    const char* name() const override { return name_.c_str(); }
    BackendApi api() const override { return BackendApi::OpenGLES30; }
    bool focus_animating() const override { return focus_anim_ && !reduce_motion_; }
    void set_reduce_motion(bool on) override
    {
        reduce_motion_ = on;
        if (on) focus_anim_ = false;
    }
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
    bool crt_supported() const override { return true; }
    void set_crt(float t, bool on) override
    {
        crt_on_ = on;
        crt_t_ = std::max(0.0f, std::min(1.0f, t));
    }

    bool glass_supported() const override { return glass_ok_; }

    bool zoom_supported() const override { return zoom_ok_; }
    bool capture_zoom_from_overlay() override
    {
        if (!zoom_ok_ || !tex_ || tex_w_ <= 0 || tex_h_ <= 0 || !has_overlay_)
            return false;
        if (!zoom_tex_) {
            glGenTextures(1, &zoom_tex_);
            glBindTexture(GL_TEXTURE_2D, zoom_tex_);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D, zoom_tex_);
        /* The overlay texture stores raw B,G,R,A bytes with a red/blue
         * swizzle; the FBO blit copies raw texels, so give zoom_tex_ the same
         * swizzle or the shrinking screenshot turns red. */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
        if (zoom_img_w_ != tex_w_ || zoom_img_h_ != tex_h_) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex_w_, tex_h_, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            zoom_img_w_ = tex_w_;
            zoom_img_h_ = tex_h_;
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        GLint prev_fbo = 0, prev_read = 0, prev_draw = 0;
        GLint prev_vp[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_draw);
        glGetIntegerv(GL_VIEWPORT, prev_vp);
        GLuint src = 0, dst = 0;
        glGenFramebuffers(1, &src);
        glGenFramebuffers(1, &dst);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex_, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, zoom_tex_, 0);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glBlitFramebuffer(0, 0, tex_w_, tex_h_, 0, 0, tex_w_, tex_h_,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prev_read);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prev_draw);
        glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
        glDeleteFramebuffers(1, &src);
        glDeleteFramebuffers(1, &dst);
        return true;
    }
    bool zoom_active() const override { return zoom_ok_ && zoom_on_ && zoom_tex_; }

    void set_zoom_image(const uint8_t* rgba, int w, int h) override
    {
        if (!rgba || w <= 0 || h <= 0) {
            if (zoom_tex_) { glDeleteTextures(1, &zoom_tex_); zoom_tex_ = 0; }
            zoom_img_w_ = zoom_img_h_ = 0;
            return;
        }
        if (!zoom_tex_) {
            glGenTextures(1, &zoom_tex_);
            glBindTexture(GL_TEXTURE_2D, zoom_tex_);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D, zoom_tex_);
        /* PNG pixels are already straight R,G,B,A. */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_BLUE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, rgba);
        glBindTexture(GL_TEXTURE_2D, 0);
        zoom_img_w_ = w;
        zoom_img_h_ = h;
    }

    void set_zoom_quad(float x, float y, float w, float h, float radius,
                       float alpha, bool on) override
    {
        zoom_x_ = x; zoom_y_ = y; zoom_w_ = w; zoom_h_ = h;
        zoom_r_ = radius < 0.0f ? 0.0f : radius;
        zoom_alpha_ = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
        zoom_on_ = on && w > 0.0f && h > 0.0f;
        if (!zoom_on_ && zoom_tex_) {
            glDeleteTextures(1, &zoom_tex_);
            zoom_tex_ = 0;
            zoom_img_w_ = zoom_img_h_ = 0;
        }
    }

    bool slide_supported() const override { return prog_ != 0; }
    bool slide_active() const override { return slide_on_; }

    bool slide_prepare(int slide_px, int top, int bottom) override
    {
        if (!prog_ || !tex_ || tex_w_ <= 0 || tex_h_ <= 0 || !has_overlay_)
            return false;
        int tw = tex_w_, th = tex_h_;
        if (!slide_tex_ || slide_w_ != tw || slide_h_ != th) {
            if (slide_tex_) glDeleteTextures(1, &slide_tex_);
            glGenTextures(1, &slide_tex_);
            glBindTexture(GL_TEXTURE_2D, slide_tex_);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, nullptr);
            slide_w_ = tw;
            slide_h_ = th;
        }
        GLint prev_fbo = 0;
        GLint prev_vp[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
        glGetIntegerv(GL_VIEWPORT, prev_vp);
        GLuint fbo = 0;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, slide_tex_, 0);
        glViewport(0, 0, tw, th);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glUseProgram(prog_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex_);
        glUniform1i(glGetUniformLocation(prog_, "u_overlay"), 0);
        glUniform1f(glGetUniformLocation(prog_, "u_fade"), 1.0f);
        glUniform1f(glGetUniformLocation(prog_, "u_flip"), 1.0f);
        glUniform2f(glGetUniformLocation(prog_, "u_size"),
                    (float)w_, (float)h_);
        glUniform2f(glGetUniformLocation(prog_, "u_img_size"),
                    (float)tw, (float)th);
        glUniform1f(glGetUniformLocation(prog_, "u_focus_on"), 0.0f);
        glUniform1f(glGetUniformLocation(prog_, "u_slide_on"), 0.0f);
        glUniform1f(glGetUniformLocation(prog_, "u_crt_on"), 0.0f);
        glUniform1f(glGetUniformLocation(prog_, "u_crt_t"), 0.0f);
        glUniform1f(pg_loc_on_, 0.0f);
        glBindVertexArray(vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
        glDeleteFramebuffers(1, &fbo);
        glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
        glEnable(GL_BLEND);
        slide_px_ = (float)slide_px;
        slide_top_ = (float)top;
        slide_bottom_ = (float)bottom;
        slide_t_ = 0.0f;
        slide_on_ = true;
        return true;
    }

    void slide_set_progress(float t) override
    {
        slide_t_ = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    }

    void slide_clear() override
    {
        slide_on_ = false;
        if (slide_tex_) { glDeleteTextures(1, &slide_tex_); slide_tex_ = 0; }
        slide_w_ = slide_h_ = 0;
    }

    bool page_slide_supported() const override
    {
        return prog_ != 0 && tile_prog_ != 0;
    }

    void page_slide_reset() override
    {
        for (auto& kv : gtiles_) {
            if (kv.second.tex) glDeleteTextures(1, &kv.second.tex);
        }
        gtiles_.clear();
        if (grid_bg_tex_) { glDeleteTextures(1, &grid_bg_tex_); grid_bg_tex_ = 0; }
        if (slide_tex_) { glDeleteTextures(1, &slide_tex_); slide_tex_ = 0; }
        slide_w_ = slide_h_ = 0;
        grid_bg_w_ = grid_bg_h_ = 0;
        for (int i = 0; i < 3; i++) gpage_n_[i] = 0;
        grid_on_ = false;
        grid_off_ = 0.0f;
    }

    bool page_slide_upload_bg(const uint32_t* fb, int fb_w, int fb_h,
                              int stride, int x, int y, int w, int h) override
    {
        if (!fb || fb_w <= 0 || fb_h <= 0) return false;
        if (stride <= 0) stride = fb_w;
        if (x < 0 || y < 0 || w <= 0 || h <= 0) return false;
        if (x + w > fb_w || y + h > fb_h) return false;
        if (!grid_bg_tex_ || grid_bg_w_ != w || grid_bg_h_ != h) {
            if (grid_bg_tex_) glDeleteTextures(1, &grid_bg_tex_);
            glGenTextures(1, &grid_bg_tex_);
            glBindTexture(GL_TEXTURE_2D, grid_bg_tex_);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            grid_bg_w_ = w;
            grid_bg_h_ = h;
        }
        glBindTexture(GL_TEXTURE_2D, grid_bg_tex_);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA,
                        GL_UNSIGNED_BYTE,
                        fb + (size_t)y * (size_t)stride + (size_t)x);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        return true;
    }

    void page_slide_geometry(int x, int y, int w, int h, int radius) override
    {
        grid_rx_ = (float)x; grid_ry_ = (float)y;
        grid_rw_ = (float)w; grid_rh_ = (float)h;
        grid_rad_ = (float)radius;
    }

    bool page_tile_upload(int id, const uint32_t* pixels, int w, int h,
                          int stride) override
    {
        if (id <= 0 || !pixels || w <= 0 || h <= 0) return false;
        if (stride <= 0) stride = w;
        GridTileTex& t = gtiles_[id];
        if (!t.tex || t.w != w || t.h != h) {
            if (t.tex) glDeleteTextures(1, &t.tex);
            glGenTextures(1, &t.tex);
            glBindTexture(GL_TEXTURE_2D, t.tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            t.w = w;
            t.h = h;
        }
        glBindTexture(GL_TEXTURE_2D, t.tex);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA,
                        GL_UNSIGNED_BYTE, pixels);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        return true;
    }

    void page_tile_free(int id) override
    {
        auto it = gtiles_.find(id);
        if (it == gtiles_.end()) return;
        if (it->second.tex) glDeleteTextures(1, &it->second.tex);
        gtiles_.erase(it);
    }

    bool page_tiles_set(int offset, const PresentGridTile* tiles, int count) override
    {
        if (offset < -1 || offset > 1 || count < 0 ||
            count > PRESENT_GRID_MAX_TILES)
            return false;
        int pi = offset + 1;
        if (count > 0 && !tiles) return false;
        for (int i = 0; i < count; i++) {
            GridTileDraw& d = gpage_[pi][i];
            d.id = tiles[i].id;
            d.x = tiles[i].x; d.y = tiles[i].y;
            d.w = tiles[i].w; d.h = tiles[i].h;
            d.radius = tiles[i].radius;
            d.color = tiles[i].color;
        }
        gpage_n_[pi] = count;
        return true;
    }

    void page_slide_offset(float dx) override { grid_off_ = dx; }
    void page_slide_show(bool on) override
    {
        grid_on_ = on;
        if (!on) grid_off_ = 0.0f;
    }
    void page_slide_clear() override { grid_on_ = false; grid_off_ = 0.0f; }
    bool page_slide_active() const override
    {
        return grid_on_ && grid_bg_tex_ != 0 &&
               grid_rw_ > 0.0f && grid_rh_ > 0.0f;
    }

    void draw_grid_pass(int dw, int dh)
    {
        if (!tile_prog_ || !grid_bg_tex_ || tex_w_ <= 0 || tex_h_ <= 0 ||
            grid_rw_ <= 0.0f || grid_rh_ <= 0.0f)
            return;
        glUseProgram(tile_prog_);
        glActiveTexture(GL_TEXTURE0);
        glUniform1i(tile_loc_tex_, 0);
        glUniform2f(tile_loc_img_size_, (float)tex_w_, (float)tex_h_);
        glUniform4f(tile_loc_panel_, grid_rx_, grid_ry_,
                    grid_rw_, grid_rh_);
        glUniform1f(tile_loc_panel_radius_, grid_rad_);
        glUniform1f(tile_loc_fade_, fade_);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_DEPTH_TEST);
        float scx = w_ > 0 ? (float)dw / (float)w_ : 1.0f;
        float scy = h_ > 0 ? (float)dh / (float)h_ : 1.0f;
        auto draw_one = [&](GLuint tex, float x, float y, float w, float h,
                            float radius, uint32_t color, bool placeholder) {
            if (w <= 0.0f || h <= 0.0f) return;
            float ix1 = std::max(x, grid_rx_);
            float iy1 = std::max(y, grid_ry_);
            float ix2 = std::min(x + w, grid_rx_ + grid_rw_);
            float iy2 = std::min(y + h, grid_ry_ + grid_rh_);
            if (ix2 <= ix1 || iy2 <= iy1) return;
            int sx = (int)std::floor(ix1 * scx);
            int sy = (int)std::floor(iy1 * scy);
            int sw = (int)std::ceil(ix2 * scx) - sx;
            int sh = (int)std::ceil(iy2 * scy) - sy;
            if (sw <= 0 || sh <= 0) return;
            int gx = sx, gy = dh - (sy + sh);
            if (gx < 0) { sw += gx; gx = 0; }
            if (gy < 0) { sh += gy; gy = 0; }
            if (gx + sw > dw) sw = dw - gx;
            if (gy + sh > dh) sh = dh - gy;
            if (sw <= 0 || sh <= 0) return;
            glEnable(GL_SCISSOR_TEST);
            glScissor(gx, gy, sw, sh);
            glBindTexture(GL_TEXTURE_2D, placeholder ? 0 : tex);
            glUniform1f(tile_loc_placeholder_, placeholder ? 1.0f : 0.0f);
            glUniform4f(tile_loc_rect_, x, y, w, h);
            glUniform1f(tile_loc_tile_radius_, radius);
            if (placeholder) {
                float a = (float)((color >> 24) & 0xFF) / 255.0f;
                glUniform4f(tile_loc_color_,
                            (float)((color >> 16) & 0xFF) / 255.0f,
                            (float)((color >> 8) & 0xFF) / 255.0f,
                            (float)(color & 0xFF) / 255.0f, a);
            }
            glDrawArrays(GL_TRIANGLES, 0, 3);
        };
        glBindVertexArray(vao_);
        draw_one(grid_bg_tex_, grid_rx_, grid_ry_, grid_rw_, grid_rh_,
                 0.0f, 0xFFFFFFFFu, false);
        for (int pi = 0; pi < 3; pi++) {
            int poff = pi - 1;
            float base_x = grid_rx_ + (float)poff * grid_rw_ + grid_off_;
            for (int i = 0; i < gpage_n_[pi]; i++) {
                const GridTileDraw& t = gpage_[pi][i];
                float tx = base_x + t.x;
                float ty = grid_ry_ + t.y;
                if (t.id > 0) {
                    auto it = gtiles_.find(t.id);
                    if (it != gtiles_.end() && it->second.tex) {
                        draw_one(it->second.tex, tx, ty, t.w, t.h,
                                 0.0f, 0, false);
                        continue;
                    }
                }
                draw_one(0, tx, ty, t.w, t.h, t.radius, t.color, true);
            }
        }
        glDisable(GL_SCISSOR_TEST);
        glBindVertexArray(0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glViewport(0, 0, dw, dh);
    }

    void request_page_capture() override { capture_page_next_ = true; }
    void set_page_live(bool live) override { page_live_ = live; }
    void set_page_pass(bool pass) override { page_pass_ = pass; }

    void set_page(const uint32_t* argb, int w, int h) override
    {
        free(page_px_);
        page_px_ = nullptr;
        page_w_ = page_h_ = 0;
        if (!argb || w <= 0 || h <= 0) return;
        size_t bytes = (size_t)w * (size_t)h * 4u;
        page_px_ = (uint32_t*)malloc(bytes);
        if (!page_px_) return;
        memcpy(page_px_, argb, bytes);
        page_w_ = w;
        page_h_ = h;
        page_dirty_ = true;
    }

    void clear_page() override
    {
        free(page_px_);
        page_px_ = nullptr;
        if (page_tex_) { glDeleteTextures(1, &page_tex_); page_tex_ = 0; }
        page_w_ = page_h_ = 0;
        page_dirty_ = false;
    }

    void set_wallpaper(const uint32_t* px, int w, int h) override
    {
        if (px != wall_px_ || w != wall_w_ || h != wall_h_)
            wall_dirty_ = true;
        wall_px_ = px;
        wall_w_ = w;
        wall_h_ = h;
    }

    void invalidate_wallpaper() override { wall_dirty_ = true; }

    void set_glass(const PresentGlass* items, int count) override
    {
        if (!items || count <= 0) { glass_n_ = 0; return; }
        if (count > (int)(sizeof(glass_) / sizeof(glass_[0])))
            count = (int)(sizeof(glass_) / sizeof(glass_[0]));
        for (int i = 0; i < count; i++) glass_[i] = items[i];
        glass_n_ = count;
    }

    void set_focus_rect(int x, int y, int w, int h, int radius, bool on) override
    {
        focus_target_[0] = (float)x; focus_target_[1] = (float)y;
        focus_target_[2] = (float)w; focus_target_[3] = (float)h;
        focus_target_r_ = (float)radius;
        focus_target_on_ = on && w > 4 && h > 4;
        if (!focus_target_on_) {
            focus_anim_ = false;
            focus_on_ = false;
            return;
        }
        if (reduce_motion_) {
            for (int i = 0; i < 4; i++) focus_[i] = focus_target_[i];
            focus_r_ = focus_target_r_;
            focus_on_ = true;
            focus_anim_ = false;
            return;
        }
        if (focus_target_on_ &&
            (focus_target_[0] != focus_from_target_[0] ||
             focus_target_[1] != focus_from_target_[1] ||
             focus_target_[2] != focus_from_target_[2] ||
             focus_target_[3] != focus_from_target_[3] ||
             focus_target_r_ != focus_from_target_r_)) {
            focus_from_target_[0] = focus_target_[0];
            focus_from_target_[1] = focus_target_[1];
            focus_from_target_[2] = focus_target_[2];
            focus_from_target_[3] = focus_target_[3];
            focus_from_target_r_ = focus_target_r_;
            if (focus_on_) {
                for (int i = 0; i < 4; i++) focus_from_[i] = focus_[i];
                focus_from_r_ = focus_r_;
                focus_anim_ms_ = SDL_GetTicks();
                focus_anim_ = true;
            }
        }
        if (focus_target_on_ && !focus_on_) {
            /* Appearing: start at the target instead of sliding in from the
             * previous (possibly off-screen) rect. */
            for (int i = 0; i < 4; i++) focus_[i] = focus_target_[i];
            focus_r_ = focus_target_r_;
            focus_anim_ = false;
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
        glDisable(GL_SCISSOR_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        /* Alpha 0 matters for SDL_WINDOW_TRANSPARENT: the compositor owns
         * the desktop and blends this surface over its wallpaper layer. */
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        if (page_dirty_ && page_px_ && page_w_ > 0 && page_h_ > 0) {
            if (page_tex_ == 0) {
                glGenTextures(1, &page_tex_);
                glBindTexture(GL_TEXTURE_2D, page_tex_);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
            }
            glBindTexture(GL_TEXTURE_2D, page_tex_);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, page_w_, page_h_, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, page_px_);
            glGenerateMipmap(GL_TEXTURE_2D);
            page_dirty_ = false;
            /* The CPU copy is only needed until the upload completes. */
            free(page_px_);
            page_px_ = nullptr;
        }
        if (!page_live_ && !page_pass_ && page_tex_ && page_w_ > 0 && prog_) {
            /* The page behind a dialog, drawn without its live widgets so the
             * dialog glass can sample it without page text bleeding over. */
            glUseProgram(prog_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, page_tex_);
            glUniform1i(glGetUniformLocation(prog_, "u_overlay"), 0);
            glUniform1f(glGetUniformLocation(prog_, "u_fade"), 1.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_flip"), 0.0f);
            glUniform2f(glGetUniformLocation(prog_, "u_size"),
                        (float)dw, (float)dh);
            glUniform1f(glGetUniformLocation(prog_, "u_focus_on"), 0.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_slide_on"), 0.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_crt_on"), 0.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_crt_t"), 0.0f);
            glUniform1f(pg_loc_on_, 0.0f);
            glBindVertexArray(vao_);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindVertexArray(0);
        }
        if (glass_ok_ && glass_n_ > 0 && wall_px_ && wall_w_ > 0 &&
            wall_h_ > 0 && w_ > 0 && h_ > 0) {
            if (wall_tex_ == 0) {
                glGenTextures(1, &wall_tex_);
                glBindTexture(GL_TEXTURE_2D, wall_tex_);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            if (wall_dirty_) {
                int sw = wall_w_, sh = wall_h_;
                int tw = sw, th = sh;
                /* Wallpaper is only sampled as a frosted/blurred backdrop;
                 * half resolution cuts the GPU texture + mip chain to 1/4. */
                if (sw >= 1280 && sh >= 720) {
                    tw = (sw + 1) / 2;
                    th = (sh + 1) / 2;
                }
                glBindTexture(GL_TEXTURE_2D, wall_tex_);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                if (tw != sw || th != sh) {
                    uint32_t *small = (uint32_t*)malloc((size_t)tw * (size_t)th * 4u);
                    if (small) {
                        for (int y = 0; y < th; y++) {
                            int sy = y * 2;
                            int sy1 = sy + 1 < sh ? sy + 1 : sh - 1;
                            const uint32_t *r0 = wall_px_ + (size_t)sy * (size_t)sw;
                            const uint32_t *r1 = wall_px_ + (size_t)sy1 * (size_t)sw;
                            uint32_t *d = small + (size_t)y * (size_t)tw;
                            for (int x = 0; x < tw; x++) {
                                int sx = x * 2;
                                int sx1 = sx + 1 < sw ? sx + 1 : sw - 1;
                                uint32_t a = r0[sx], b = r0[sx1];
                                uint32_t c = r1[sx], e = r1[sx1];
                                uint32_t aa = ((a >> 24) + (b >> 24) +
                                               (c >> 24) + (e >> 24) + 2) >> 2;
                                uint32_t rr = (((a >> 16) & 255u) + ((b >> 16) & 255u) +
                                               ((c >> 16) & 255u) + ((e >> 16) & 255u) + 2) >> 2;
                                uint32_t gg = (((a >> 8) & 255u) + ((b >> 8) & 255u) +
                                               ((c >> 8) & 255u) + ((e >> 8) & 255u) + 2) >> 2;
                                uint32_t bb = ((a & 255u) + (b & 255u) +
                                               (c & 255u) + (e & 255u) + 2) >> 2;
                                d[x] = (aa << 24) | (rr << 16) | (gg << 8) | bb;
                            }
                        }
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0,
                                     GL_RGBA, GL_UNSIGNED_BYTE, small);
                        free(small);
                    } else {
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, sw, sh, 0,
                                     GL_RGBA, GL_UNSIGNED_BYTE, wall_px_);
                    }
                } else {
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, sw, sh, 0,
                                 GL_RGBA, GL_UNSIGNED_BYTE, wall_px_);
                }
                /* Blur is the mip chain: build it once on the GPU. */
                glGenerateMipmap(GL_TEXTURE_2D);
                wall_dirty_ = false;
            }
            glUseProgram(glass_prog_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, wall_tex_);
            glUniform1i(gl_.wall, 0);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, (page_tex_ && page_w_ > 0) ? page_tex_ : wall_tex_);
            glUniform1i(gl_.page, 1);
            glActiveTexture(GL_TEXTURE0);
            glUniform2f(gl_.screen, (float)w_, (float)h_);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glDisable(GL_DEPTH_TEST);
            glBindVertexArray(vao_);
            float scx = (float)dw / (float)w_;
            float scy = (float)dh / (float)h_;
            for (int i = 0; i < glass_n_; i++) {
                const PresentGlass* g = &glass_[i];
                if (g->w <= 0 || g->h <= 0) continue;
                int rx = (int)(g->x * scx + 0.5f);
                int ry = (int)(g->y * scy + 0.5f);
                int rw = (int)(g->w * scx + 0.5f);
                int rh = (int)(g->h * scy + 0.5f);
                if (rw <= 0 || rh <= 0) continue;
                glViewport(rx, dh - (ry + rh), rw, rh);
                if (g->cx2 > g->cx1 && g->cy2 > g->cy1) {
                    int cx = (int)(g->cx1 * scx + 0.5f);
                    int cy = (int)(g->cy1 * scy + 0.5f);
                    int cw = (int)((g->cx2 - g->cx1 + 1) * scx + 0.5f);
                    int chh = (int)((g->cy2 - g->cy1 + 1) * scy + 0.5f);
                    glEnable(GL_SCISSOR_TEST);
                    glScissor(cx, dh - (cy + chh), cw, chh);
                } else {
                    glDisable(GL_SCISSOR_TEST);
                }
                glUniform4f(gl_.rect, (float)g->x, (float)g->y,
                            (float)g->w, (float)g->h);
                glUniform1f(gl_.radius, (float)g->radius);
                uint32_t tc = g->tint & 0xFFFFFFu;
                glUniform3f(gl_.tint,
                            (float)((tc >> 16) & 0xFF) / 255.0f,
                            (float)((tc >> 8) & 0xFF) / 255.0f,
                            (float)(tc & 0xFF) / 255.0f);
                glUniform1f(gl_.tint_amt, g->tint_amt);
                glUniform1f(gl_.alpha, g->alpha);
                glUniform1f(gl_.active, g->active ? 1.0f : 0.0f);
                bool use_page = g->use_page && page_tex_ && page_w_ > 0;
                glUniform1f(gl_.modal, use_page ? 1.0f : 0.0f);
                glUniform1f(gl_.dialog, g->modal ? 1.0f : 0.0f);

                /* Material: Liquid-like frosted body with a clear refracting
                 * rim, scaled per surface kind. */
                float minwh = std::min((float)g->w, (float)g->h);
                float edge, refract, lod, highlight = 0.80f, disp = 0.25f;
                float sharp_rim = 0.50f;
                if (g->modal) {
                    edge = std::min(26.0f, std::max(12.0f, minwh * 0.05f));
                    refract = edge * 0.65f;
                    lod = 3.6f;
                    sharp_rim = 0.35f;
                } else if (g->kind == 1 /* GLASS_BAR */) {
                    edge = std::min(24.0f, std::max(10.0f, g->h * 0.20f));
                    refract = edge * 0.55f;
                    lod = 3.3f;
                } else if (g->liquid || g->kind == 2 /* PILL */ ||
                           g->kind == 3 /* PILL_BAR */) {
                    edge = std::min(22.0f, std::max(8.0f, g->h * 0.18f));
                    refract = edge * 0.70f;
                    lod = 3.0f;
                    sharp_rim = 0.55f;
                } else if (g->card) {
                    edge = std::min(24.0f, std::max(10.0f, minwh * 0.10f));
                    refract = edge * 0.60f;
                    lod = 3.45f;
                } else {
                    edge = std::min(24.0f, std::max(10.0f, minwh * 0.06f));
                    refract = edge * 0.55f;
                    lod = 3.35f;
                }
                glUniform1f(gl_.edge, edge);
                glUniform1f(gl_.refract, refract);
                glUniform1f(gl_.disp, disp);
                glUniform1f(gl_.blur_lod, lod);
                if (g->blur_boost > 0.0f) lod += g->blur_boost;
                glUniform1f(gl_.highlight, highlight);
                glUniform1f(gl_.sharp_rim, sharp_rim);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            glDisable(GL_SCISSOR_TEST);
            glViewport(0, 0, dw, dh);
            glBindVertexArray(0);
            glass_n_ = 0;
        }
        if (!page_pass_ && grid_on_ && tile_prog_ && grid_bg_tex_)
            draw_grid_pass(dw, dh);
        if (has_overlay_) {
            /* Smooth the focus frame between rows instead of snapping.  This
             * is presenter-side, so it keeps animating at the ring's 30 fps
             * cadence even when the UI is idle. */
            uint32_t now_ms = SDL_GetTicks();
            float dt = (float)(now_ms - last_anim_ms_);
            last_anim_ms_ = now_ms;
            if (!focus_target_on_) {
                focus_on_ = false;
                focus_anim_ = false;
            } else if (reduce_motion_) {
                for (int i = 0; i < 4; i++) focus_[i] = focus_target_[i];
                focus_r_ = focus_target_r_;
                focus_anim_ = false;
                focus_on_ = true;
            } else {
                if (focus_anim_) {
                    float t = (float)(now_ms - focus_anim_ms_) / 170.0f;
                    if (t >= 1.0f) {
                        for (int i = 0; i < 4; i++) focus_[i] = focus_target_[i];
                        focus_r_ = focus_target_r_;
                        focus_anim_ = false;
                    } else {
                        float e = focus_ease_out(t);
                        for (int i = 0; i < 4; i++)
                            focus_[i] = focus_from_[i] +
                                        (focus_target_[i] - focus_from_[i]) * e;
                        focus_r_ = focus_from_r_ +
                                   (focus_target_r_ - focus_from_r_) * e;
                    }
                } else {
                    for (int i = 0; i < 4; i++) focus_[i] = focus_target_[i];
                    focus_r_ = focus_target_r_;
                }
                (void)dt;
                focus_on_ = true;
            }
            glUseProgram(prog_);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, tex_);
            glUniform1i(glGetUniformLocation(prog_, "u_overlay"), 0);
            bool slide_draw = slide_on_ && slide_tex_ != 0;
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, slide_draw ? slide_tex_ : tex_);
            glUniform1i(glGetUniformLocation(prog_, "u_slide_from"), 1);
            glActiveTexture(GL_TEXTURE0);
            bool grid_mask = !page_pass_ && grid_on_ && grid_bg_tex_ &&
                             grid_rw_ > 0.0f && grid_rh_ > 0.0f;
            glUniform1f(pg_loc_on_, grid_mask ? 1.0f : 0.0f);
            glUniform4f(pg_loc_rect_, grid_rx_, grid_ry_, grid_rw_, grid_rh_);
            glUniform1f(pg_loc_radius_, grid_rad_);
            glUniform1f(glGetUniformLocation(prog_, "u_fade"), fade_);
            glUniform1f(glGetUniformLocation(prog_, "u_flip"), 1.0f);
            glUniform2f(glGetUniformLocation(prog_, "u_size"),
                        (float)dw, (float)dh);
            glUniform2f(glGetUniformLocation(prog_, "u_img_size"),
                        (float)tex_w_, (float)tex_h_);
            glUniform1f(glGetUniformLocation(prog_, "u_slide_on"),
                        slide_draw ? 1.0f : 0.0f);
            glUniform1f(glGetUniformLocation(prog_, "u_slide_t"), slide_t_);
            glUniform1f(glGetUniformLocation(prog_, "u_slide_px"), slide_px_);
            glUniform2f(glGetUniformLocation(prog_, "u_slide_band"),
                        slide_top_, slide_bottom_);
            /* Focus rects come from the LVGL framebuffer pixel space, while
             * the shader compares them against the drawable pixel space
             * (u_size = dw,dh).  At non-1.0 compositor output scales (e.g.
             * 1.5 while an app is foreground) those differ: without this
             * conversion the ring is drawn at framebuffer pixels on the
             * larger drawable, shrinking and drifting toward the top-left. */
            float fsx = (tex_w_ > 0) ? (float)dw / (float)tex_w_ : 1.0f;
            float fsy = (tex_h_ > 0) ? (float)dh / (float)tex_h_ : 1.0f;
            float frs = fsx < fsy ? fsx : fsy;
            glUniform4f(glGetUniformLocation(prog_, "u_focus"),
                        focus_[0] * fsx, focus_[1] * fsy,
                        focus_[2] * fsx, focus_[3] * fsy);
            bool page_sliding = grid_mask &&
                (grid_off_ > 0.5f || grid_off_ < -0.5f);
            glUniform1f(glGetUniformLocation(prog_, "u_focus_on"),
                        (!page_pass_ && focus_on_ && !slide_draw &&
                         !page_sliding) ? 1.0f : 0.0f);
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
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE0);
        }
        if (page_pass_ && dw > 0 && dh > 0) {
            if (!page_tex_) {
                glGenTextures(1, &page_tex_);
                glBindTexture(GL_TEXTURE_2D, page_tex_);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            glBindTexture(GL_TEXTURE_2D, page_tex_);
            if (page_w_ != dw || page_h_ != dh) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, dw, dh, 0,
                             GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                page_w_ = dw;
                page_h_ = dh;
            }
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, dw, dh);
            glGenerateMipmap(GL_TEXTURE_2D);
        }
        if (zoom_on_ && zoom_tex_ && zoom_ok_) {
            float scx = w_ > 0 ? (float)dw / (float)w_ : 1.0f;
            float scy = h_ > 0 ? (float)dh / (float)h_ : 1.0f;
            int rx = (int)(zoom_x_ * scx + 0.5f);
            int ry = (int)(zoom_y_ * scy + 0.5f);
            int rw = (int)(zoom_w_ * scx + 0.5f);
            int rh = (int)(zoom_h_ * scy + 0.5f);
            if (rw > 0 && rh > 0) {
                glUseProgram(zoom_prog_);
                glDisable(GL_SCISSOR_TEST);
                glEnable(GL_BLEND);
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                glViewport(rx, dh - (ry + rh), rw, rh);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, zoom_tex_);
                glUniform1i(zoom_loc_img_, 0);
                glUniform2f(zoom_loc_sz_, (float)rw, (float)rh);
                glUniform1f(zoom_loc_radius_, zoom_r_ * scx);
                glUniform1f(zoom_loc_alpha_, zoom_alpha_);
                glBindVertexArray(vao_);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                glBindVertexArray(0);
                glBindTexture(GL_TEXTURE_2D, 0);
                glViewport(0, 0, dw, dh);
            }
        }
        glFlush();
        if (!page_pass_) SDL_GL_SwapWindow(win_);
        last_ms_ = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 /
                   (double)SDL_GetPerformanceFrequency();
    }

    double last_cpu_ms() const override { return last_ms_; }
    const std::string& error() const override { return err_; }

private:
    void release()
    {
        if (tex_) { glDeleteTextures(1, &tex_); tex_ = 0; }
        if (wall_tex_) { glDeleteTextures(1, &wall_tex_); wall_tex_ = 0; }
        if (page_tex_) { glDeleteTextures(1, &page_tex_); page_tex_ = 0; }
        free(page_px_); page_px_ = nullptr; page_w_ = page_h_ = 0; page_dirty_ = false;
        if (glass_prog_) { glDeleteProgram(glass_prog_); glass_prog_ = 0; }
        if (zoom_prog_) { glDeleteProgram(zoom_prog_); zoom_prog_ = 0; }
        if (zoom_tex_) { glDeleteTextures(1, &zoom_tex_); zoom_tex_ = 0; }
        for (auto& kv : gtiles_) {
            if (kv.second.tex) glDeleteTextures(1, &kv.second.tex);
        }
        gtiles_.clear();
        if (grid_bg_tex_) { glDeleteTextures(1, &grid_bg_tex_); grid_bg_tex_ = 0; }
        if (tile_prog_) { glDeleteProgram(tile_prog_); tile_prog_ = 0; }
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
    GLuint glass_prog_ = 0;
    struct GlassLocs {
        GLint wall = -1, page = -1, modal = -1, dialog = -1, screen = -1,
              rect = -1, radius = -1, tint = -1, tint_amt = -1, alpha = -1,
              active = -1, edge = -1, refract = -1, disp = -1, blur_lod = -1,
              highlight = -1, sharp_rim = -1;
    } gl_;
    GLuint page_tex_ = 0;
    uint32_t* page_px_ = nullptr;
    int page_w_ = 0, page_h_ = 0;
    bool page_dirty_ = false;
    bool capture_page_next_ = false;
    bool page_live_ = true;
    bool page_pass_ = false;
    bool glass_ok_ = false;
    GLuint wall_tex_ = 0;
    const uint32_t* wall_px_ = nullptr;
    int wall_w_ = 0, wall_h_ = 0;
    bool wall_dirty_ = true;
    PresentGlass glass_[512];
    int glass_n_ = 0;
    float focus_[4] = {0, 0, 0, 0};
    float focus_target_[4] = {0, 0, 0, 0};
    float focus_r_ = 8.0f;
    float focus_from_[4] = {0, 0, 0, 0};
    float focus_from_r_ = 8.0f;
    float focus_from_target_[4] = {0, 0, 0, 0};
    float focus_from_target_r_ = 8.0f;
    uint32_t focus_anim_ms_ = 0;
    bool focus_anim_ = false;
    bool reduce_motion_ = false;
    float focus_c1_[3] = {0.388f, 0.847f, 1.0f};
    float focus_c2_[3] = {0.698f, 0.482f, 1.0f};
    bool focus_rainbow_ = true;
    float focus_target_r_ = 8.0f;
    GLuint zoom_prog_ = 0, zoom_tex_ = 0;
    GLint zoom_loc_img_ = -1, zoom_loc_sz_ = -1, zoom_loc_radius_ = -1,
          zoom_loc_alpha_ = -1;
    GLint pg_loc_on_ = -1, pg_loc_rect_ = -1, pg_loc_radius_ = -1;
    GLuint tile_prog_ = 0;
    GLint tile_loc_tex_ = -1, tile_loc_img_size_ = -1, tile_loc_rect_ = -1;
    GLint tile_loc_panel_ = -1, tile_loc_panel_radius_ = -1;
    GLint tile_loc_tile_radius_ = -1, tile_loc_fade_ = -1;
    GLint tile_loc_placeholder_ = -1, tile_loc_color_ = -1;
    std::unordered_map<int, GridTileTex> gtiles_;
    GridTileDraw gpage_[3][PRESENT_GRID_MAX_TILES];
    int gpage_n_[3] = {0, 0, 0};
    GLuint grid_bg_tex_ = 0;
    int grid_bg_w_ = 0, grid_bg_h_ = 0;
    bool grid_on_ = false;
    float grid_rx_ = 0.0f, grid_ry_ = 0.0f;
    float grid_rw_ = 0.0f, grid_rh_ = 0.0f;
    float grid_rad_ = 0.0f, grid_off_ = 0.0f;
    bool zoom_ok_ = false;
    bool zoom_on_ = false;
    int zoom_img_w_ = 0, zoom_img_h_ = 0;
    float zoom_x_ = 0, zoom_y_ = 0, zoom_w_ = 0, zoom_h_ = 0;
    float zoom_r_ = 0, zoom_alpha_ = 1.0f;
    GLuint slide_tex_ = 0;
    int slide_w_ = 0, slide_h_ = 0;
    bool slide_on_ = false;
    float slide_t_ = 0.0f;
    float slide_px_ = 0.0f, slide_top_ = 0.0f, slide_bottom_ = 0.0f;
    bool focus_on_ = false;
    bool focus_target_on_ = false;
    uint32_t last_anim_ms_ = 0;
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
