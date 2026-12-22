#define _POSIX_C_SOURCE 200809L

#include <drm_fourcc.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/egl.h>
#include <wlr/render/gles2.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/render/vulkan.h>
#include <wlr/render/pixman.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

#include "taiji-compositor/blur.h"
#include "taiji-compositor/layer_shell.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"

/* Logical radius of the backdrop blur.  The buffer is stored at half the
 * physical resolution, so the CPU cost stays tiny for a 400 px OSD card. */
#define BLUR_LOGICAL_RADIUS 16.0
#define BLUR_DOWNSAMPLE 2
#define BLUR_FEATHER_MIN 3

struct taiji_blur_buffer {
	struct wlr_buffer base;
	uint32_t *data;
	uint32_t format;
};

static void blur_buffer_destroy(struct wlr_buffer *wlr_buffer) {
	struct taiji_blur_buffer *buffer =
		wl_container_of(wlr_buffer, buffer, base);
	wlr_buffer_finish(wlr_buffer);
	free(buffer->data);
	free(buffer);
}

static bool blur_buffer_begin_data_ptr_access(struct wlr_buffer *wlr_buffer,
		uint32_t flags, void **data, uint32_t *format, size_t *stride) {
	struct taiji_blur_buffer *buffer =
		wl_container_of(wlr_buffer, buffer, base);
	(void)flags;
	if (data != NULL) {
		*data = buffer->data;
	}
	if (format != NULL) {
		*format = buffer->format;
	}
	if (stride != NULL) {
		*stride = (size_t)buffer->base.width * 4u;
	}
	return true;
}

static void blur_buffer_end_data_ptr_access(struct wlr_buffer *wlr_buffer) {
	(void)wlr_buffer;
}

static const struct wlr_buffer_impl blur_buffer_impl = {
	.destroy = blur_buffer_destroy,
	.begin_data_ptr_access = blur_buffer_begin_data_ptr_access,
	.end_data_ptr_access = blur_buffer_end_data_ptr_access,
};

static struct taiji_blur_buffer *blur_buffer_create(int width, int height,
		uint32_t format) {
	if (width <= 0 || height <= 0) {
		return NULL;
	}
	struct taiji_blur_buffer *buffer = calloc(1, sizeof(*buffer));
	if (buffer == NULL) {
		return NULL;
	}
	size_t pixels = (size_t)width * (size_t)height;
	buffer->data = calloc(pixels, sizeof(uint32_t));
	if (buffer->data == NULL) {
		free(buffer);
		return NULL;
	}
	buffer->format = format;
	wlr_buffer_init(&buffer->base, &blur_buffer_impl, width, height);
	return buffer;
}

static int clamp_int(int v, int lo, int hi) {
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

/* One horizontal + one vertical box pass, clamped at the edges. */
static void box_blur_pass(uint32_t *src, uint32_t *tmp, int w, int h,
		int radius) {
	if (radius < 1 || w <= 0 || h <= 0) {
		return;
	}
	int window = radius * 2 + 1;

	/* Horizontal. */
	for (int y = 0; y < h; y++) {
		const uint32_t *row = src + (size_t)y * (size_t)w;
		uint32_t *out = tmp + (size_t)y * (size_t)w;
		uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
		for (int i = -radius; i <= radius; i++) {
			int x = clamp_int(i, 0, w - 1);
			uint32_t p = row[x];
			sa += (p >> 24) & 0xff;
			sr += (p >> 16) & 0xff;
			sg += (p >> 8) & 0xff;
			sb += p & 0xff;
		}
		for (int x = 0; x < w; x++) {
			out[x] = ((sa / (uint32_t)window) << 24) |
				((sr / (uint32_t)window) << 16) |
				((sg / (uint32_t)window) << 8) |
				(sb / (uint32_t)window);
			int xout = clamp_int(x - radius, 0, w - 1);
			int xin = clamp_int(x + radius + 1, 0, w - 1);
			uint32_t pout = row[xout];
			uint32_t pin = row[xin];
			sa += ((pin >> 24) & 0xff) - ((pout >> 24) & 0xff);
			sr += ((pin >> 16) & 0xff) - ((pout >> 16) & 0xff);
			sg += ((pin >> 8) & 0xff) - ((pout >> 8) & 0xff);
			sb += (pin & 0xff) - (pout & 0xff);
		}
	}

	/* Vertical. */
	for (int x = 0; x < w; x++) {
		uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
		for (int i = -radius; i <= radius; i++) {
			int y = clamp_int(i, 0, h - 1);
			uint32_t p = tmp[(size_t)y * (size_t)w + (size_t)x];
			sa += (p >> 24) & 0xff;
			sr += (p >> 16) & 0xff;
			sg += (p >> 8) & 0xff;
			sb += p & 0xff;
		}
		for (int y = 0; y < h; y++) {
			src[(size_t)y * (size_t)w + (size_t)x] =
				((sa / (uint32_t)window) << 24) |
				((sr / (uint32_t)window) << 16) |
				((sg / (uint32_t)window) << 8) |
				(sb / (uint32_t)window);
			int yout = clamp_int(y - radius, 0, h - 1);
			int yin = clamp_int(y + radius + 1, 0, h - 1);
			uint32_t pout = tmp[(size_t)yout * (size_t)w + (size_t)x];
			uint32_t pin = tmp[(size_t)yin * (size_t)w + (size_t)x];
			sa += ((pin >> 24) & 0xff) - ((pout >> 24) & 0xff);
			sr += ((pin >> 16) & 0xff) - ((pout >> 16) & 0xff);
			sg += ((pin >> 8) & 0xff) - ((pout >> 8) & 0xff);
			sb += (pin & 0xff) - (pout & 0xff);
		}
	}
}

static bool readback_format_supported(uint32_t format) {
	return format == DRM_FORMAT_ABGR8888 ||
		format == DRM_FORMAT_XBGR8888 ||
		format == DRM_FORMAT_ARGB8888 ||
		format == DRM_FORMAT_XRGB8888;
}

static bool pixel_buffer_size_valid(int w, int h, size_t bpp) {
	if (w <= 0 || h <= 0 || bpp == 0) {
		return false;
	}
	if ((size_t)w > SIZE_MAX / (size_t)h) {
		return false;
	}
	size_t pixels = (size_t)w * (size_t)h;
	return pixels <= SIZE_MAX / bpp;
}

static uint32_t readback_to_argb(uint32_t v, uint32_t format) {
	if (format == DRM_FORMAT_ABGR8888 || format == DRM_FORMAT_XBGR8888) {
		uint32_t a = format == DRM_FORMAT_XBGR8888 ? 0xff : (v >> 24) & 0xff;
		uint32_t r = v & 0xff;
		uint32_t g = (v >> 8) & 0xff;
		uint32_t b = (v >> 16) & 0xff;
		return (a << 24) | (r << 16) | (g << 8) | b;
	}
	/* ARGB8888 / XRGB8888 already have the layout we want. */
	if (format == DRM_FORMAT_XRGB8888) {
		return v | 0xff000000u;
	}
	return v;
}

static struct taiji_layer_surface *find_osd_layer(
		struct taiji_server *server, struct wlr_output *output) {
	struct taiji_layer_surface *osd = NULL;
	struct taiji_layer_surface *control = NULL;
	struct taiji_layer_surface *layer;
	wl_list_for_each(layer, &server->layer_surfaces, link) {
		struct wlr_layer_surface_v1 *surface = layer->layer_surface;
		if (surface == NULL || surface->surface == NULL ||
				!surface->surface->mapped || layer->scene_layer == NULL) {
			continue;
		}
		if (surface->output != output) {
			continue;
		}
		if (surface->namespace == NULL)
			continue;
		if (strcmp(surface->namespace, "taiji-control") == 0 ||
		    strcmp(surface->namespace, "taiji-dialog") == 0) {
			control = layer;
		} else if (strcmp(surface->namespace, "taiji-osd") == 0) {
			osd = layer;
		}
	}
	/* When both glass layers are mapped, the control centre is the one the
	 * user is looking at; never let a stale OSD layer win by list order. */
	return control != NULL ? control : osd;
}

static void blur_hide(struct taiji_server *server,
		struct wlr_scene_output *scene_output) {
	if (server->blur_node != NULL) {
		wlr_scene_node_set_enabled(&server->blur_node->node, false);
		/* Release the scene buffer's reference to the old glass image. */
		wlr_scene_buffer_set_buffer(server->blur_node, NULL);
	}
	if (server->blur_buffer != NULL) {
		wlr_buffer_drop(&server->blur_buffer->base);
		server->blur_buffer = NULL;
	}
	server->blur_rect_w = 0;
	server->blur_rect_h = 0;
	if (scene_output != NULL) {
		wlr_damage_ring_add_whole(&scene_output->damage_ring);
		wlr_output_schedule_frame(scene_output->output);
	}
}

/* ── GPU liquid-glass material ─────────────────────────────────────────────
 *
 * The captured backdrop is read back (the scene buffer belongs to wlroots),
 * uploaded as an upright RGBA texture, and run through an Apple-style glass
 * shader:
 *   - squircle/rounded-rect SDF with an edge-only lens (negative displacement,
 *     the rim pulls the outside world inward),
 *   - per-channel dispersion at the rim,
 *   - variable frost blur (clear in the middle, stronger at the rim),
 *   - Fresnel/specular rim, soft top-left highlight and inner shadow,
 *   - adaptive tint derived from the backdrop luminance.
 * The result is read back into a CPU wlr_buffer and inserted below the OSD
 * layer as a wlr_scene_buffer.  GPU work is one-shot when the OSD appears;
 * steady-state frames do not run the shader.
 */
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
	"uniform sampler2D u_sharp;\n"
	"uniform sampler2D u_blur;\n"
	"uniform vec2 u_size;\n"
	"uniform vec4 u_card;\n"
	"uniform float u_radius;\n"
	"uniform float u_scale;\n"
	"uniform vec3 u_tint;\n"
	"uniform float u_tint_amt;\n"
	"uniform float u_rim;\n"
	"uniform float u_left_only;\n"
	"float sdRound(vec2 p, vec2 b, float r) {\n"
	"  if (u_left_only > 0.5) r = p.x < 0.0 ? r : 0.0;\n"
	"  vec2 q = abs(p) - b + vec2(r);\n"
	"  return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;\n"
	"}\n"
	"vec3 sharpAt(vec2 uv) {\n"
	"  return texture2D(u_sharp, clamp(uv, vec2(0.0005), vec2(0.9995))).rgb;\n"
	"}\n"
	"vec3 blurAt(vec2 uv) {\n"
	"  return texture2D(u_blur, clamp(uv, vec2(0.0005), vec2(0.9995))).rgb;\n"
	"}\n"
	"vec3 sharpDisp(vec2 uv, vec2 off, float disp) {\n"
	"  vec3 c;\n"
	"  c.r = sharpAt(uv + off * (1.0 + disp)).r;\n"
	"  c.g = sharpAt(uv + off).g;\n"
	"  c.b = sharpAt(uv + off * (1.0 - disp)).b;\n"
	"  return c;\n"
	"}\n"
	"void main() {\n"
	"  vec2 pc = v_uv * u_size;\n"
	"  vec2 p = pc - (u_card.xy + u_card.zw * 0.5);\n"
	"  vec2 b = u_card.zw * 0.5 - 1.0;\n"
	"  float r = min(u_radius, min(b.x, b.y));\n"
	"  float sd = sdRound(p, b, r);\n"
	"  float d = -sd;\n"
	"  float aa = max(1.0, u_scale);\n"
	"  float alpha = smoothstep(-aa, aa, d);\n"
	"  if (d < 0.0) {\n"
	"    float ds = sdRound(p + vec2(0.0, 5.0 * u_scale), b, r);\n"
	"    float a = 0.12 * (1.0 - smoothstep(-18.0 * u_scale, 0.0, ds));\n"
	"    if (a <= 0.002) discard;\n"
	"    gl_FragColor = vec4(0.0, 0.0, 0.0, a);\n"
	"    return;\n"
	"  }\n"
	"  float e = 1.5;\n"
	"  vec2 g = vec2(sdRound(p + vec2(e, 0.0), b, r) -\n"
	"                sdRound(p - vec2(e, 0.0), b, r),\n"
	"                sdRound(p + vec2(0.0, e), b, r) -\n"
	"                sdRound(p - vec2(0.0, e), b, r));\n"
	"  float gl = length(g);\n"
	"  vec2 n = gl > 1e-5 ? g / gl : vec2(0.0);\n"
	"  float depth = max(d, 0.0);\n"
	"  float edge = max(12.0, 18.0 * u_scale);\n"
	"  float refract = edge * 0.85;\n"
	"  float t = clamp(1.0 - depth / edge, 0.0, 1.0);\n"
	"  float profile = 1.0 - sqrt(max(1.0 - t * t, 0.0));\n"
	"  vec2 off = -n * refract * profile;\n"
	"  vec2 off_uv = off / u_size;\n"
	"  vec3 col = blurAt(v_uv + off_uv);\n"
	"  float rimW = clamp(1.0 - depth / max(edge * 1.6, 1.0), 0.0, 1.0) *\n"
	"               0.55 * u_rim;\n"
	"  if (rimW > 0.01) {\n"
	"    vec3 sharp = sharpDisp(v_uv, off_uv, 0.25);\n"
	"    col = mix(col, sharp, rimW);\n"
	"  }\n"
	"  float hl = u_rim;\n"
	"  float luma = dot(col, vec3(0.2126, 0.7152, 0.0722));\n"
	"  col = mix(vec3(luma), col, 1.0 + 0.18 * hl) * (1.0 + 0.04 * hl);\n"
	"  col = mix(col, u_tint, u_tint_amt * 0.35);\n"
	"  vec2 lightDir = normalize(vec2(-0.65, -0.75));\n"
	"  float lit = clamp(dot(n, lightDir), 0.0, 1.0);\n"
	"  float back = clamp(dot(n, -lightDir), 0.0, 1.0);\n"
	"  float rimLine = 1.0 - smoothstep(0.0, 1.6 * u_scale, depth);\n"
	"  float glow = clamp(1.0 - depth / max(edge * 1.6, 1.0), 0.0, 1.0);\n"
	"  col += hl * rimLine * (0.22 + 0.78 * lit + 0.35 * back);\n"
	"  col += hl * glow * glow * lit * 0.16;\n"
	"  float sheen = clamp(1.0 - (pc.y - u_card.y) / max(u_card.w, 1.0), 0.0, 1.0);\n"
	"  col += hl * 0.045 * sheen * sheen;\n"
	"  float bot = clamp(n.y, 0.0, 1.0);\n"
	"  col *= 1.0 - (0.06 + 0.12 * bot) *\n"
	"         (1.0 - smoothstep(0.0, 2.0 * u_scale, depth));\n"
	"  float band = smoothstep(0.0, edge * 0.5, depth) *\n"
	"               (1.0 - smoothstep(edge * 0.5, edge * 1.3, depth));\n"
	"  float cl = dot(clamp(col, 0.0, 1.0), vec3(0.2126, 0.7152, 0.0722));\n"
	"  float shadeWeight = 0.025 * (1.0 - smoothstep(0.50, 0.88, cl)) *\n"
	"                      (1.0 - 0.75 * min(u_tint_amt * 4.0, 1.0));\n"
	"  col *= 1.0 - shadeWeight * band * (1.0 - lit);\n"
	"  col = clamp(col, 0.0, 1.0);\n"
	"  gl_FragColor = vec4(col * alpha, alpha);\n"
	"}\n";

/* Separable Gaussian blur on the GPU: the sharp capture is uploaded once and
 * blurred into a half-pair of textures; the material samples the sharp copy
 * for the refracted rim and the blurred copy for the frosted body. */
static const char *blur_fs =
	"precision highp float;\n"
	"varying vec2 v_uv;\n"
	"uniform sampler2D u_tex;\n"
	"uniform vec2 u_step;\n"
	"void main() {\n"
	"  vec3 c = texture2D(u_tex, v_uv).rgb * 0.161;\n"
	"  c += (texture2D(u_tex, v_uv + u_step).rgb +\n"
	"        texture2D(u_tex, v_uv - u_step).rgb) * 0.149;\n"
	"  c += (texture2D(u_tex, v_uv + u_step * 2.0).rgb +\n"
	"        texture2D(u_tex, v_uv - u_step * 2.0).rgb) * 0.117;\n"
	"  c += (texture2D(u_tex, v_uv + u_step * 3.0).rgb +\n"
	"        texture2D(u_tex, v_uv - u_step * 3.0).rgb) * 0.078;\n"
	"  c += (texture2D(u_tex, v_uv + u_step * 4.0).rgb +\n"
	"        texture2D(u_tex, v_uv - u_step * 4.0).rgb) * 0.045;\n"
	"  c += (texture2D(u_tex, v_uv + u_step * 5.0).rgb +\n"
	"        texture2D(u_tex, v_uv - u_step * 5.0).rgb) * 0.022;\n"
	"  c += (texture2D(u_tex, v_uv + u_step * 6.0).rgb +\n"
	"        texture2D(u_tex, v_uv - u_step * 6.0).rgb) * 0.009;\n"
	"  gl_FragColor = vec4(c, 1.0);\n"
	"}\n";

struct glass_gpu {
	bool tried;
	bool ready;
	EGLDisplay dpy;
	EGLContext ctx;
	GLuint prog;
	GLuint blur_prog;
	GLuint src_tex;
	GLuint blur_a_tex;
	GLuint blur_b_tex;
	GLuint out_tex;
	GLuint fbo;
	int src_w, src_h;
	int blur_w, blur_h;
	int out_w, out_h;
	GLint loc_size, loc_card, loc_radius, loc_scale, loc_tint, loc_tint_amt;
	GLint loc_rim, loc_left_only, loc_sharp, loc_blur;
	GLint loc_blur_tex, loc_blur_step;
};

static struct glass_gpu g_gpu;

/* wlroots 0.20's struct wlr_egl is opaque in the public headers, but its
 * first two members are the display and context that every backend uses.
 * We pin wlroots-0.20, so read that stable prefix to make the renderer's
 * surfaceless GLES context current for the one-shot glass pass. */
struct wlr_egl_prefix {
	EGLDisplay display;
	EGLContext context;
};

static GLuint compile_shader(GLenum type, const char *src) {
	GLuint shader = glCreateShader(type);
	glShaderSource(shader, 1, &src, NULL);
	glCompileShader(shader);
	GLint ok = 0;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[2048] = {0};
		glGetShaderInfoLog(shader, sizeof(log), NULL, log);
		wlr_log(WLR_ERROR, "glass shader compile: %s", log);
		glDeleteShader(shader);
		return 0;
	}
	return shader;
}

/* The compositor may run on the wlroots Vulkan renderer.  Vulkan has no
 * GLES shader entry point, but every Linux GPU stack that can run Vulkan also
 * exposes EGL/GLES2.  Create an independent surfaceless GLES2 context on the
 * same device for the one-shot glass pass; only truly GL-less systems fall
 * back to the CPU blur. */
static bool side_egl_init(void) {
	EGLDisplay dpy = EGL_NO_DISPLAY;
	PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform =
		(PFNEGLGETPLATFORMDISPLAYEXTPROC)
			eglGetProcAddress("eglGetPlatformDisplayEXT");
	if (get_platform != NULL) {
		dpy = get_platform(EGL_PLATFORM_SURFACELESS_MESA,
			EGL_DEFAULT_DISPLAY, NULL);
	}
	if (dpy == EGL_NO_DISPLAY) dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (dpy == EGL_NO_DISPLAY) return false;
	EGLint major = 0, minor = 0;
	if (!eglInitialize(dpy, &major, &minor)) return false;
	if (!eglBindAPI(EGL_OPENGL_ES_API)) return false;
	EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8, EGL_NONE,
	};
	EGLConfig cfg = NULL;
	EGLint n = 0;
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) return false;
	EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (ctx == EGL_NO_CONTEXT) return false;
	EGLSurface surf = EGL_NO_SURFACE;
	if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		EGLint pb[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
		surf = eglCreatePbufferSurface(dpy, cfg, pb);
		if (surf == EGL_NO_SURFACE ||
				!eglMakeCurrent(dpy, surf, surf, ctx)) {
			eglDestroyContext(dpy, ctx);
			return false;
		}
	}
	g_gpu.dpy = dpy;
	g_gpu.ctx = ctx;
	return true;
}

void taiji_blur_gpu_init(struct taiji_server *server) {
	if (g_gpu.tried) {
		return;
	}
	g_gpu.tried = true;
	if (!wlr_renderer_is_gles2(server->renderer)) {
		if (wlr_renderer_is_pixman(server->renderer) ||
				!wlr_renderer_is_vk(server->renderer)) {
			wlr_log(WLR_INFO,
				"osd glass: software/unknown renderer, using CPU blur");
			return;
		}
		if (!side_egl_init()) {
			wlr_log(WLR_INFO,
				"osd glass: no EGL/GLES2 beside Vulkan, using CPU blur");
			return;
		}
		wlr_log(WLR_INFO,
			"osd glass: GPU material on side EGL context (Vulkan compositor)");
	} else {
		struct wlr_egl *egl = wlr_gles2_renderer_get_egl(server->renderer);
		if (egl == NULL) {
			return;
		}
		struct wlr_egl_prefix *priv = (struct wlr_egl_prefix *)egl;
		g_gpu.dpy = priv->display != NULL ? priv->display
			: wlr_egl_get_display(egl);
		g_gpu.ctx = priv->context;
		if (g_gpu.ctx == NULL || g_gpu.dpy == NULL) {
			wlr_log(WLR_ERROR, "osd glass: no EGL context on renderer");
			return;
		}
		if (eglGetCurrentContext() != g_gpu.ctx) {
			eglMakeCurrent(g_gpu.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE,
				g_gpu.ctx);
		}
	}
	GLuint vs = compile_shader(GL_VERTEX_SHADER, glass_vs);
	GLuint fs = compile_shader(GL_FRAGMENT_SHADER, glass_fs);
	if (vs == 0 || fs == 0) {
		if (vs) glDeleteShader(vs);
		if (fs) glDeleteShader(fs);
		return;
	}
	g_gpu.prog = glCreateProgram();
	glAttachShader(g_gpu.prog, vs);
	glAttachShader(g_gpu.prog, fs);
	glBindAttribLocation(g_gpu.prog, 0, "a_pos");
	glLinkProgram(g_gpu.prog);
	GLint linked = 0;
	glGetProgramiv(g_gpu.prog, GL_LINK_STATUS, &linked);
	if (!linked) {
		char log[2048] = {0};
		glGetProgramInfoLog(g_gpu.prog, sizeof(log), NULL, log);
		wlr_log(WLR_ERROR, "glass shader link: %s", log);
		glDeleteProgram(g_gpu.prog);
		g_gpu.prog = 0;
		glDeleteShader(vs);
		glDeleteShader(fs);
		return;
	}
	GLuint bfs = compile_shader(GL_FRAGMENT_SHADER, blur_fs);
	if (bfs == 0) {
		glDeleteShader(vs);
		glDeleteShader(fs);
		return;
	}
	g_gpu.blur_prog = glCreateProgram();
	glAttachShader(g_gpu.blur_prog, vs);
	glAttachShader(g_gpu.blur_prog, bfs);
	glBindAttribLocation(g_gpu.blur_prog, 0, "a_pos");
	glLinkProgram(g_gpu.blur_prog);
	GLint blink = 0;
	glGetProgramiv(g_gpu.blur_prog, GL_LINK_STATUS, &blink);
	glDeleteShader(vs);
	glDeleteShader(fs);
	glDeleteShader(bfs);
	if (!blink) {
		char log[2048] = {0};
		glGetProgramInfoLog(g_gpu.blur_prog, sizeof(log), NULL, log);
		wlr_log(WLR_ERROR, "glass blur shader link: %s", log);
		glDeleteProgram(g_gpu.blur_prog);
		g_gpu.blur_prog = 0;
		return;
	}
	g_gpu.loc_size = glGetUniformLocation(g_gpu.prog, "u_size");
	g_gpu.loc_card = glGetUniformLocation(g_gpu.prog, "u_card");
	g_gpu.loc_radius = glGetUniformLocation(g_gpu.prog, "u_radius");
	g_gpu.loc_scale = glGetUniformLocation(g_gpu.prog, "u_scale");
	g_gpu.loc_tint = glGetUniformLocation(g_gpu.prog, "u_tint");
	g_gpu.loc_tint_amt = glGetUniformLocation(g_gpu.prog, "u_tint_amt");
	g_gpu.loc_rim = glGetUniformLocation(g_gpu.prog, "u_rim");
	g_gpu.loc_left_only = glGetUniformLocation(g_gpu.prog, "u_left_only");
	g_gpu.loc_sharp = glGetUniformLocation(g_gpu.prog, "u_sharp");
	g_gpu.loc_blur = glGetUniformLocation(g_gpu.prog, "u_blur");
	g_gpu.loc_blur_tex = glGetUniformLocation(g_gpu.blur_prog, "u_tex");
	g_gpu.loc_blur_step = glGetUniformLocation(g_gpu.blur_prog, "u_step");
	glGenTextures(1, &g_gpu.src_tex);
	glGenTextures(1, &g_gpu.blur_a_tex);
	glGenTextures(1, &g_gpu.blur_b_tex);
	glGenTextures(1, &g_gpu.out_tex);
	glGenFramebuffers(1, &g_gpu.fbo);
	g_gpu.ready = true;
	wlr_log(WLR_INFO, "osd glass: GPU liquid-glass material v2 ready");
}

/* Separable box blur over an upright RGBA8 image.  The material shader samples
 * a sparse set of points for the lens/rim, so the backdrop must be pre-blurred
 * on the CPU: sampling a sharp image at a wide spacing aliases into stripes. */
static void blur_rgba_box(uint8_t *p, int w, int h, int r) {
	if (p == NULL || w <= 0 || h <= 0 || r < 1) {
		return;
	}
	uint8_t *tmp = malloc((size_t)w * (size_t)h * 4u);
	if (tmp == NULL) {
		return;
	}
	int span = r * 2 + 1;
	/* horizontal */
	for (int y = 0; y < h; y++) {
		const uint8_t *row = p + (size_t)y * (size_t)w * 4u;
		uint8_t *out = tmp + (size_t)y * (size_t)w * 4u;
		int sr = 0, sg = 0, sb = 0, sa = 0;
		for (int k = -r; k <= r; k++) {
			int xx = k < 0 ? 0 : (k >= w ? w - 1 : k);
			const uint8_t *q = row + (size_t)xx * 4u;
			sr += q[0]; sg += q[1]; sb += q[2]; sa += q[3];
		}
		for (int x = 0; x < w; x++) {
			uint8_t *d = out + (size_t)x * 4u;
			d[0] = (uint8_t)(sr / span);
			d[1] = (uint8_t)(sg / span);
			d[2] = (uint8_t)(sb / span);
			d[3] = (uint8_t)(sa / span);
			int xa = x + r + 1;
			int xs = x - r;
			xa = xa >= w ? w - 1 : xa;
			xs = xs < 0 ? 0 : xs;
			const uint8_t *qa = row + (size_t)xa * 4u;
			const uint8_t *qs = row + (size_t)xs * 4u;
			sr += qa[0] - qs[0];
			sg += qa[1] - qs[1];
			sb += qa[2] - qs[2];
			sa += qa[3] - qs[3];
		}
	}
	/* vertical */
	for (int x = 0; x < w; x++) {
		int sr = 0, sg = 0, sb = 0, sa = 0;
		for (int k = -r; k <= r; k++) {
			int yy = k < 0 ? 0 : (k >= h ? h - 1 : k);
			const uint8_t *q = tmp + ((size_t)yy * (size_t)w + (size_t)x) * 4u;
			sr += q[0]; sg += q[1]; sb += q[2]; sa += q[3];
		}
		for (int y = 0; y < h; y++) {
			uint8_t *d = p + ((size_t)y * (size_t)w + (size_t)x) * 4u;
			d[0] = (uint8_t)(sr / span);
			d[1] = (uint8_t)(sg / span);
			d[2] = (uint8_t)(sb / span);
			d[3] = (uint8_t)(sa / span);
			int ya = y + r + 1;
			int ys = y - r;
			ya = ya >= h ? h - 1 : ya;
			ys = ys < 0 ? 0 : ys;
			const uint8_t *qa = tmp + ((size_t)ya * (size_t)w + (size_t)x) * 4u;
			const uint8_t *qs = tmp + ((size_t)ys * (size_t)w + (size_t)x) * 4u;
			sr += qa[0] - qs[0];
			sg += qa[1] - qs[1];
			sb += qa[2] - qs[2];
			sa += qa[3] - qs[3];
		}
	}
	free(tmp);
}

/* Rotate/flip the captured physical region into upright logical*scale space. */
static bool upright_capture(const uint32_t *src, int src_w, int src_h,
		const struct wlr_box *phys, struct wlr_output *output,
		int lx_local, int ly_local, double scale, int uw, int uh,
		int read_format, uint8_t **out_rgba, float *out_luma,
		const char **err) {
	if (uw <= 0 || uh <= 0 || scale <= 0.0 || src_w <= 0 || src_h <= 0) {
		if (err) *err = "empty target";
		return false;
	}
	/* Buffer->upright inversion must mirror logical_to_buffer_box(): it maps
	 * upright logical*scale coords into buffer coords with the INVERSE
	 * transform and the transformed (upright) resolution.  Using the forward
	 * transform here samples a mirrored/rotated box outside the captured
	 * region and yields an all-black backdrop. */
	int buffer_w = output->width;
	int buffer_h = output->height;
	int upright_w = 0, upright_h = 0;
	wlr_output_transformed_resolution(output, &upright_w, &upright_h);
	enum wl_output_transform inv = wlr_output_transform_invert(output->transform);
	int up_x = (int)lround((double)lx_local * scale);
	int up_y = (int)lround((double)ly_local * scale);

	uint8_t *rgba = malloc((size_t)uw * (size_t)uh * 4u);
	if (rgba == NULL) {
		if (err) *err = "alloc";
		return false;
	}
	double lum_sum = 0.0;
	long nonzero = 0;
	long outside = 0;
	long samples = 0;
	for (int y = 0; y < uh; y++) {
		for (int x = 0; x < uw; x++) {
			struct wlr_box one = {
				.x = up_x + x, .y = up_y + y, .width = 1, .height = 1,
			};
			struct wlr_box buf;
			wlr_box_transform(&buf, &one, inv, upright_w, upright_h);
			int bx = buf.x - phys->x;
			int by = buf.y - phys->y;
			uint8_t *d = rgba + ((size_t)y * (size_t)uw + (size_t)x) * 4u;
			samples++;
			if (bx < 0 || by < 0 || bx >= phys->width || by >= phys->height ||
					bx >= src_w || by >= src_h) {
				d[0] = d[1] = d[2] = 0;
				d[3] = 255;
				outside++;
				continue;
			}
			uint32_t p = src[(size_t)by * (size_t)src_w + (size_t)bx];
			p = readback_to_argb(p, (uint32_t)read_format);
			uint32_t r = (p >> 16) & 0xff;
			uint32_t g = (p >> 8) & 0xff;
			uint32_t b = p & 0xff;
			d[0] = (uint8_t)r;
			d[1] = (uint8_t)g;
			d[2] = (uint8_t)b;
			d[3] = 255;
			if ((r | g | b) != 0) {
				nonzero++;
			}
			lum_sum += 0.2126 * (double)r + 0.7152 * (double)g +
				0.0722 * (double)b;
		}
	}
	*out_luma = (float)(lum_sum / ((double)uw * (double)uh) / 255.0);
	*out_rgba = rgba;
	if (err) *err = NULL;
	if (getenv("TAIJI_BLUR_DEBUG")) {
		wlr_log(WLR_INFO,
			"osd upright: up=%d,%d %dx%d upright=%dx%d buf=%dx%d "
			"transform=%d phys=%d,%d %dx%d outside=%ld nonzero=%ld samples=%ld",
			up_x, up_y, uw, uh, upright_w, upright_h, buffer_w, buffer_h,
			(int)output->transform, phys->x, phys->y, phys->width, phys->height,
			outside, nonzero, samples);
	}
	if (outside > 0 && nonzero == 0 && getenv("TAIJI_BLUR_DEBUG")) {
		wlr_log(WLR_ERROR, "osd upright: mapping sampled only outside/zero pixels");
	}
	return true;
}

static void gpu_tex_alloc(GLuint tex, int uw, int uh) {
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, uw, uh, 0, GL_RGBA,
		GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

struct glass_card_px {
	float x, y, w, h;   /* capture-local pixel rect */
	float radius;       /* pixel radius; <= 0 selects the default */
	float rim;          /* 0 = flat backdrop plate, 1 = full liquid glass */
	int left_only;      /* round only the left corners (side panel) */
};

struct glass_gpu_saved_state {
	GLint fbo, prog, active, tex0, tex1;
	GLint viewport[4];
	GLboolean blend, scissor;
	GLint attrib0_enabled;
	GLint blend_src_rgb, blend_dst_rgb, blend_src_alpha, blend_dst_alpha;
	GLfloat clear_color[4];
};

static void glass_gpu_save_state(struct glass_gpu_saved_state *s) {
	memset(s, 0, sizeof(*s));
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &s->fbo);
	glGetIntegerv(GL_CURRENT_PROGRAM, &s->prog);
	glGetIntegerv(GL_ACTIVE_TEXTURE, &s->active);
	glActiveTexture(GL_TEXTURE0);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &s->tex0);
	glActiveTexture(GL_TEXTURE1);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &s->tex1);
	glActiveTexture((GLenum)s->active);
	glGetIntegerv(GL_VIEWPORT, s->viewport);
	s->blend = glIsEnabled(GL_BLEND);
	s->scissor = glIsEnabled(GL_SCISSOR_TEST);
	glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &s->attrib0_enabled);
	glGetIntegerv(GL_BLEND_SRC_RGB, &s->blend_src_rgb);
	glGetIntegerv(GL_BLEND_DST_RGB, &s->blend_dst_rgb);
	glGetIntegerv(GL_BLEND_SRC_ALPHA, &s->blend_src_alpha);
	glGetIntegerv(GL_BLEND_DST_ALPHA, &s->blend_dst_alpha);
	glGetFloatv(GL_COLOR_CLEAR_VALUE, s->clear_color);
}

static void glass_gpu_restore_state(const struct glass_gpu_saved_state *s) {
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)s->fbo);
	glUseProgram((GLuint)s->prog);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, (GLuint)s->tex1);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, (GLuint)s->tex0);
	glActiveTexture((GLenum)s->active);
	glViewport(s->viewport[0], s->viewport[1],
		s->viewport[2], s->viewport[3]);
	if (s->blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
	if (s->scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
	if (s->attrib0_enabled) glEnableVertexAttribArray(0);
	else glDisableVertexAttribArray(0);
	glBlendFuncSeparate((GLenum)s->blend_src_rgb,
		(GLenum)s->blend_dst_rgb, (GLenum)s->blend_src_alpha,
		(GLenum)s->blend_dst_alpha);
	glClearColor(s->clear_color[0], s->clear_color[1],
		s->clear_color[2], s->clear_color[3]);
}

static struct taiji_blur_buffer *glass_gpu_render(uint8_t *rgba, int uw, int uh,
		const struct glass_card_px *cards, int card_count,
		float scale, float luma, float tint_amt) {
	if (!g_gpu.ready || rgba == NULL) {
		return NULL;
	}
	EGLContext cur = eglGetCurrentContext();
	if (cur != g_gpu.ctx) {
		if (!eglMakeCurrent(g_gpu.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE,
				g_gpu.ctx)) {
			wlr_log(WLR_ERROR, "osd glass: eglMakeCurrent failed");
			return NULL;
		}
	}

	struct glass_gpu_saved_state saved;
	glass_gpu_save_state(&saved);
	struct taiji_blur_buffer *result = NULL;

	if (g_gpu.src_w != uw || g_gpu.src_h != uh) {
		glActiveTexture(GL_TEXTURE0);
		gpu_tex_alloc(g_gpu.src_tex, uw, uh);
		g_gpu.src_w = uw;
		g_gpu.src_h = uh;
	}
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, g_gpu.src_tex);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, uw, uh, GL_RGBA,
		GL_UNSIGNED_BYTE, rgba);

	if (g_gpu.blur_w != uw || g_gpu.blur_h != uh) {
		glActiveTexture(GL_TEXTURE0);
		gpu_tex_alloc(g_gpu.blur_a_tex, uw, uh);
		glActiveTexture(GL_TEXTURE0);
		gpu_tex_alloc(g_gpu.blur_b_tex, uw, uh);
		g_gpu.blur_w = uw;
		g_gpu.blur_h = uh;
	}
	if (g_gpu.out_w != uw || g_gpu.out_h != uh) {
		glActiveTexture(GL_TEXTURE0);
		gpu_tex_alloc(g_gpu.out_tex, uw, uh);
		g_gpu.out_w = uw;
		g_gpu.out_h = uh;
	}

	static const GLfloat verts[] = {
		-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f,
	};
	glBindFramebuffer(GL_FRAMEBUFFER, g_gpu.fbo);
	glViewport(0, 0, uw, uh);
	glDisable(GL_BLEND);
	glDisable(GL_SCISSOR_TEST);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, verts);
	glEnableVertexAttribArray(0);

	/* GPU-only blur: horizontal pass then vertical pass into a texture. */
	float blur_px = BLUR_LOGICAL_RADIUS * scale;
	if (blur_px < 2.0f) blur_px = 2.0f;
	if (blur_px > 24.0f) blur_px = 24.0f;
	float bstep = blur_px * 0.25f;
	if (bstep < 1.0f) bstep = 1.0f;
	glUseProgram(g_gpu.blur_prog);
	glActiveTexture(GL_TEXTURE0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		GL_TEXTURE_2D, g_gpu.blur_a_tex, 0);
	glBindTexture(GL_TEXTURE_2D, g_gpu.src_tex);
	glUniform1i(g_gpu.loc_blur_tex, 0);
	glUniform2f(g_gpu.loc_blur_step, bstep / (float)uw, 0.0f);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		GL_TEXTURE_2D, g_gpu.blur_b_tex, 0);
	glBindTexture(GL_TEXTURE_2D, g_gpu.blur_a_tex);
	glUniform2f(g_gpu.loc_blur_step, 0.0f, bstep / (float)uh);
	glDrawArrays(GL_TRIANGLES, 0, 3);

	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		GL_TEXTURE_2D, g_gpu.out_tex, 0);
	GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE) {
		wlr_log(WLR_ERROR, "osd glass: FBO incomplete 0x%x", status);
		goto cleanup;
	}
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glUseProgram(g_gpu.prog);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, g_gpu.src_tex);
	glUniform1i(g_gpu.loc_sharp, 0);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, g_gpu.blur_b_tex);
	glUniform1i(g_gpu.loc_blur, 1);
	glActiveTexture(GL_TEXTURE0);
	glUniform2f(g_gpu.loc_size, (float)uw, (float)uh);
	glUniform1f(g_gpu.loc_scale, scale);
	float lum = luma;
	float tr, tg, tb;
	if (lum < 0.42f) {
		tr = 0.92f; tg = 0.96f; tb = 1.0f;
	} else {
		tr = 0.62f; tg = 0.66f; tb = 0.72f;
	}
	glUniform3f(g_gpu.loc_tint, tr, tg, tb);
	glUniform1f(g_gpu.loc_tint_amt, tint_amt);
	/* The first card may be the full-screen frosted backdrop plate; the
	 * following pills are drawn as their own rounded glass lenses over it. */
	glEnable(GL_BLEND);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	for (int ci = 0; ci < card_count; ci++) {
		const struct glass_card_px *c = &cards[ci];
		if (c->w <= 0.0f || c->h <= 0.0f) continue;
		if (g_gpu.loc_card >= 0)
			glUniform4f(g_gpu.loc_card, c->x, c->y, c->w, c->h);
		float cmin = c->w < c->h ? c->w : c->h;
		float radius = c->radius > 0.0f ? c->radius : cmin * 0.26f;
		if (radius < 8.0f * scale) radius = 8.0f * scale;
		if (radius > cmin * 0.5f) radius = cmin * 0.5f;
		glUniform1f(g_gpu.loc_radius, radius);
		if (g_gpu.loc_rim >= 0) glUniform1f(g_gpu.loc_rim, c->rim);
		if (g_gpu.loc_left_only >= 0)
			glUniform1f(g_gpu.loc_left_only, c->left_only ? 1.0f : 0.0f);
		glDrawArrays(GL_TRIANGLES, 0, 3);
	}
	glDisable(GL_BLEND);

	result = blur_buffer_create(uw, uh, DRM_FORMAT_ABGR8888);
	if (result == NULL) {
		goto cleanup;
	}
	glReadPixels(0, 0, uw, uh, GL_RGBA, GL_UNSIGNED_BYTE, result->data);

cleanup:
	glass_gpu_restore_state(&saved);
	return result;
}

static void logical_to_buffer_box(struct wlr_output *output,
		struct wlr_scene_output *scene_output, struct wlr_box *box) {
	int x = box->x - scene_output->x;
	int y = box->y - scene_output->y;
	double scale = output->scale > 0.0 ? output->scale : 1.0;
	int x0 = (int)lround((double)x * scale);
	int y0 = (int)lround((double)y * scale);
	int x1 = (int)lround((double)(x + box->width) * scale);
	int y1 = (int)lround((double)(y + box->height) * scale);
	box->x = x0;
	box->y = y0;
	box->width = x1 - x0;
	box->height = y1 - y0;
	int tw = 0, th = 0;
	wlr_output_transformed_resolution(output, &tw, &th);
	wlr_box_transform(box, box, wlr_output_transform_invert(output->transform),
		tw, th);
}


/* The OSD layer surface is larger than its card (transparent padding/shadow).
 * Find the dense card rect from the surface buffer's alpha so the glass rim
 * aligns with the card instead of drawing a wide dark frame around it. */
static bool osd_card_bbox(struct taiji_server *server,
		struct taiji_layer_surface *layer, int lw, int lh,
		int *out_x, int *out_y, int *out_w, int *out_h) {
	if (server == NULL || layer == NULL || layer->layer_surface == NULL) {
		return false;
	}
	struct wlr_surface *surface = layer->layer_surface->surface;
	if (surface == NULL || surface->buffer == NULL) {
		return false;
	}
	struct wlr_texture *texture = wlr_texture_from_buffer(server->renderer,
		&surface->buffer->base);
	if (texture == NULL) {
		return false;
	}
	int bw = (int)texture->width;
	int bh = (int)texture->height;
	if (bw <= 0 || bh <= 0) {
		wlr_texture_destroy(texture);
		return false;
	}
	uint32_t read_format = wlr_texture_preferred_read_format(texture);
	if (!readback_format_supported(read_format) ||
			!pixel_buffer_size_valid(bw, bh, 4u)) {
		wlr_log(WLR_ERROR, "osd bbox: unsupported readback format 0x%x",
			read_format);
		wlr_texture_destroy(texture);
		return false;
	}
	uint32_t *pixels = malloc((size_t)bw * (size_t)bh * 4u);
	if (pixels == NULL) {
		wlr_texture_destroy(texture);
		return false;
	}
	struct wlr_texture_read_pixels_options opts = {
		.data = pixels,
		.format = read_format,
		.stride = (uint32_t)bw * 4u,
	};
	if (!wlr_texture_read_pixels(texture, &opts)) {
		free(pixels);
		wlr_texture_destroy(texture);
		return false;
	}
	wlr_texture_destroy(texture);
	int minx = bw, miny = bh, maxx = -1, maxy = -1;
	for (int y = 0; y < bh; y++) {
		for (int x = 0; x < bw; x++) {
			uint32_t p = readback_to_argb(
				pixels[(size_t)y * (size_t)bw + (size_t)x], read_format);
			if (((p >> 24) & 0xff) > 8) {
				if (x < minx) minx = x;
				if (y < miny) miny = y;
				if (x > maxx) maxx = x;
				if (y > maxy) maxy = y;
			}
		}
	}
	free(pixels);
	if (maxx < minx || maxy < miny) {
		return false;
	}
	int cx = (int)lround((double)minx * (double)lw / (double)bw);
	int cy = (int)lround((double)miny * (double)lh / (double)bh);
	int cw = (int)lround((double)(maxx - minx + 1) * (double)lw / (double)bw);
	int ch = (int)lround((double)(maxy - miny + 1) * (double)lh / (double)bh);
	if (cw < 16 || ch < 16) {
		return false;
	}
	if (cx < 0) cx = 0;
	if (cy < 0) cy = 0;
	if (cx + cw > lw) cw = lw - cx;
	if (cy + ch > lh) ch = lh - cy;
	if (getenv("TAIJI_BLUR_DEBUG")) {
		wlr_log(WLR_INFO,
			"osd bbox: buf=%dx%d fmt=0x%x px=%d,%d..%d,%d logical=%d,%d %dx%d",
			bw, bh, read_format, minx, miny, maxx, maxy, cx, cy, cw, ch);
	}
	*out_x = cx; *out_y = cy; *out_w = cw; *out_h = ch;
	return true;
}

static bool snapshot(struct taiji_server *server, struct taiji_output *output,
		struct wlr_scene_output *scene_output,
		struct taiji_layer_surface *layer) {
	struct wlr_output *wlr_output = output->wlr_output;
	struct wlr_layer_surface_v1 *surface = layer->layer_surface;

	int lw = (int)surface->current.actual_width;
	int lh = (int)surface->current.actual_height;
	if (lw < 8 || lh < 8) {
		return false;
	}
	int card_x = 0, card_y = 0;
	int full_w = lw, full_h = lh;
	int radius_override = 0;
	bool dialog = surface->namespace != NULL &&
		strcmp(surface->namespace, "taiji-dialog") == 0;
	bool control_only = surface->namespace != NULL &&
		strcmp(surface->namespace, "taiji-control") == 0;
	bool control = control_only || dialog;
	if (control) {
		/* The control-centre and dialog layers are sized to the panel itself:
		 * blur the whole surface and give it the panel's rounded corners.
		 * Both share one recipe so the dialog is literally the same material
		 * as the control centre, not a lookalike. */
		card_x = 0;
		card_y = 0;
		/* Scale the frost corners with the layer: the client scales its
		 * own panel radius with the output, so a fixed 30 would pinch at
		 * 2x.  The power menu keeps the full-screen frosted plate behind
		 * its per-pill glass cards, so the capture stays full-surface. */
		double base_w = dialog ? 998.0 : 960.0;
		radius_override = (int)lround(30.0 * (double)full_w / base_w);
		if (radius_override < 12) radius_override = 12;
		if (radius_override > 90) radius_override = 90;
	} else if (osd_card_bbox(server, layer, full_w, full_h, &card_x, &card_y, &lw, &lh)) {
		/* glass matches the card, not the transparent layer padding */
	} else {
		/* The OSD keeps a proportional transparent pad around the card for
		 * its shadow.  Default to that inset; an OSD that sizes the surface
		 * exactly to the card can set TAIJI_GLASS_INSET=0. */
		const char *inset_env = getenv("TAIJI_GLASS_INSET");
		double ratio = inset_env != NULL ? atof(inset_env) : 0.126;
		int inset = (int)lround((double)(lw < lh ? lw : lh) * ratio);
		if (inset > 0 && lw > inset * 2 + 16 && lh > inset * 2 + 16) {
			card_x = inset;
			card_y = inset;
			lw -= inset * 2;
			lh -= inset * 2;
		}
	}
	(void)full_w; (void)full_h;
	int out_w = 0, out_h = 0;
	wlr_output_transformed_resolution(wlr_output, &out_w, &out_h);
	/* The full-screen cover/zoom cards do not need backdrop blur.  This
	 * test must use logical pixels (lw/lh are logical) and must never skip
	 * the control-centre panel: at 1280x720 its 1000x520 sheet is larger
	 * than a third of the screen but still needs its backdrop. */
	if (!control) {
		double oscale_cmp = wlr_output->scale > 0.0 ? wlr_output->scale : 1.0;
		int out_lw = (int)lround((double)out_w / oscale_cmp);
		int out_lh = (int)lround((double)out_h / oscale_cmp);
		if ((long)lw * lh > (long)out_lw * out_lh / 3) {
			blur_hide(server, scene_output);
			return false;
		}
	}

	/* Capture a margin *outside* the card as well: a real glass rim bends
	 * the content behind it, and without outside pixels the lens can only
	 * clamp to the edge and looks like a flat blur. */
	int card_lw = lw, card_lh = lh;
	int card_lx = layer->scene_layer->tree->node.x + card_x;
	int card_ly = layer->scene_layer->tree->node.y + card_y;
	double oscale = wlr_output->scale > 0.0 ? wlr_output->scale : 1.0;
	int logical_w = (int)lround((double)out_w / oscale);
	int logical_h = (int)lround((double)out_h / oscale);
	int margin = 28;
	int gx = card_lx - margin;
	int gy = card_ly - margin;
	int gx2 = card_lx + card_lw + margin;
	int gy2 = card_ly + card_lh + margin;
	if (gx < scene_output->x) gx = scene_output->x;
	if (gy < scene_output->y) gy = scene_output->y;
	if (gx2 > scene_output->x + logical_w) gx2 = scene_output->x + logical_w;
	if (gy2 > scene_output->y + logical_h) gy2 = scene_output->y + logical_h;
	if (gx2 - gx < card_lw || gy2 - gy < card_lh) {
		gx = card_lx; gy = card_ly;
		gx2 = card_lx + card_lw; gy2 = card_ly + card_lh;
	}
	int lx = gx, ly = gy;
	lw = gx2 - gx;
	lh = gy2 - gy;
	struct wlr_box pixel_box = { .x = lx, .y = ly, .width = lw, .height = lh };
	logical_to_buffer_box(wlr_output, scene_output, &pixel_box);

	struct timespec t0, t1, t2, t3;
	clock_gettime(CLOCK_MONOTONIC, &t0);

	/* Render the scene without the OSD *and without the previous glass node*.
	 * Otherwise every volume step captures the last (bright) rim and feeds it
	 * back through the lens, so a held volume key slowly turns the OSD white. */
	wlr_scene_node_set_enabled(&layer->scene_layer->tree->node, false);
	bool glass_was_enabled = false;
	if (server->blur_node != NULL) {
		glass_was_enabled = server->blur_node->node.enabled;
		wlr_scene_node_set_enabled(&server->blur_node->node, false);
	}
	wlr_damage_ring_add_whole(&scene_output->damage_ring);
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	struct wlr_scene_timer scene_timer = {0};
	struct wlr_scene_output_state_options scene_opts = { .timer = &scene_timer };
	bool ok = wlr_scene_output_build_state(scene_output, &state, &scene_opts);
	wlr_scene_node_set_enabled(&layer->scene_layer->tree->node, true);
	if (server->blur_node != NULL) {
		wlr_scene_node_set_enabled(&server->blur_node->node, glass_was_enabled);
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	if (!ok || state.buffer == NULL) {
		wlr_scene_timer_finish(&scene_timer);
		wlr_output_state_finish(&state);
		/* Make sure the real commit repaints the whole frame. */
		wlr_damage_ring_add_whole(&scene_output->damage_ring);
		return false;
	}

	struct wlr_buffer *captured = wlr_buffer_lock(state.buffer);
	struct wlr_texture *texture =
		wlr_texture_from_buffer(server->renderer, captured);
	if (texture == NULL) {
		wlr_log(WLR_ERROR, "osd blur: cannot sample output buffer");
		wlr_scene_timer_finish(&scene_timer);
		wlr_buffer_unlock(captured);
		wlr_output_state_finish(&state);
		wlr_damage_ring_add_whole(&scene_output->damage_ring);
		return false;
	}

	uint32_t read_format = wlr_texture_preferred_read_format(texture);
	int cap_w = clamp_int(pixel_box.width, 1, captured->width);
	int cap_h = clamp_int(pixel_box.height, 1, captured->height);
	int cap_x = clamp_int(pixel_box.x, 0, captured->width - cap_w);
	int cap_y = clamp_int(pixel_box.y, 0, captured->height - cap_h);
	if (!readback_format_supported(read_format) ||
			!pixel_buffer_size_valid(cap_w, cap_h, 4u)) {
		wlr_log(WLR_ERROR, "osd blur: unsupported readback format 0x%x",
			read_format);
		wlr_scene_timer_finish(&scene_timer);
		wlr_texture_destroy(texture);
		wlr_buffer_unlock(captured);
		wlr_output_state_finish(&state);
		return false;
	}
	uint32_t *capture = malloc((size_t)cap_w * (size_t)cap_h * 4u);
	if (capture == NULL) {
		wlr_scene_timer_finish(&scene_timer);
		wlr_texture_destroy(texture);
		wlr_buffer_unlock(captured);
		wlr_output_state_finish(&state);
		return false;
	}

	struct wlr_box src_box = {
		.x = cap_x, .y = cap_y, .width = cap_w, .height = cap_h,
	};
	struct wlr_texture_read_pixels_options read_opts = {
		.data = capture,
		.format = read_format,
		.stride = (uint32_t)cap_w * 4u,
		.src_box = src_box,
	};
	bool read_ok = wlr_texture_read_pixels(texture, &read_opts);
	clock_gettime(CLOCK_MONOTONIC, &t2);
	wlr_texture_destroy(texture);
	wlr_buffer_unlock(captured);
	wlr_output_state_finish(&state);
	wlr_damage_ring_add_whole(&scene_output->damage_ring);
	if (!read_ok) {
		wlr_log(WLR_ERROR, "osd blur: readback failed (format 0x%x)",
			read_format);
		wlr_scene_timer_finish(&scene_timer);
		free(capture);
		return false;
	}

	int bw = 0, bh = 0, radius = 0;
	struct taiji_blur_buffer *blur = NULL;
	float scale = wlr_output->scale > 0.0 ? wlr_output->scale : 1.0;
	int ds = 1;
	float eff_scale = scale / (float)ds;
	int uw = (int)lround((double)lw * eff_scale);
	int uh = (int)lround((double)lh * eff_scale);
	if (g_gpu.ready && uw > 0 && uh > 0) {
		struct wlr_box cap_box = {
			.x = cap_x, .y = cap_y, .width = cap_w, .height = cap_h,
		};
		uint8_t *rgba = NULL;
		float luma = 0.0f;
		const char *upright_err = NULL;
		if (upright_capture(capture, cap_w, cap_h, &cap_box, wlr_output,
				lx - scene_output->x, ly - scene_output->y, scale, uw, uh,
				(int)read_format, &rgba, &luma, &upright_err)) {
			/* Both the frosted body and the sharp refracted rim are
			 * computed on the GPU inside glass_gpu_render(). */
			struct glass_card_px gcards[TAIJI_DIALOG_CARDS_MAX + 1];
			memset(gcards, 0, sizeof(gcards));
			int gcard_count = 0;
			bool multi_card = dialog && server->dialog_card_count > 0;
			int cpx = (int)lround((double)(card_lx - lx) * eff_scale);
			int cpy = (int)lround((double)(card_ly - ly) * eff_scale);
			int cpw = (int)lround((double)card_lw * eff_scale);
			int cph = (int)lround((double)card_lh * eff_scale);
			if (cpx < 0) cpx = 0;
			if (cpy < 0) cpy = 0;
			if (cpx + cpw > uw) cpw = uw - cpx;
			if (cpy + cph > uh) cph = uh - cpy;
			bool plate = dialog && card_lw >= logical_w &&
				card_lh >= logical_h;
			if (multi_card) {
				/* Full-screen frost first, then each pill as its own
				 * liquid-glass lens composited on top. */
				gcards[0].x = (float)cpx;
				gcards[0].y = (float)cpy;
				gcards[0].w = (float)cpw;
				gcards[0].h = (float)cph;
				gcards[0].radius = (float)radius_override * eff_scale;
				gcards[0].rim = 0.0f;
				gcards[0].left_only = control_only ? 1 : 0;
				gcard_count = 1;
				int layer_x = layer->scene_layer->tree->node.x;
				int layer_y = layer->scene_layer->tree->node.y;
				for (int i = 0; i < server->dialog_card_count &&
						gcard_count < TAIJI_DIALOG_CARDS_MAX + 1; i++) {
					const struct taiji_glass_card *c =
						&server->dialog_cards[i];
					if (c->w <= 0 || c->h <= 0) continue;
					float x0 = (float)(layer_x + c->x - lx) * eff_scale;
					float y0 = (float)(layer_y + c->y - ly) * eff_scale;
					float cw = (float)c->w * eff_scale;
					float ch = (float)c->h * eff_scale;
					float r = c->radius > 0 ? (float)c->radius * eff_scale : 0.0f;
					gcards[gcard_count].x = x0;
					gcards[gcard_count].y = y0;
					gcards[gcard_count].w = cw;
					gcards[gcard_count].h = ch;
					gcards[gcard_count].radius = r;
					gcards[gcard_count].rim = 1.0f;
					gcard_count++;
				}
			} else {
				gcards[0].x = (float)cpx;
				gcards[0].y = (float)cpy;
				gcards[0].w = (float)cpw;
				gcards[0].h = (float)cph;
				gcards[0].radius = radius_override > 0
					? (float)radius_override * eff_scale : 0.0f;
				gcards[0].rim = (control_only || plate) ? 0.0f : 1.0f;
				gcards[0].left_only = control_only ? 1 : 0;
				gcard_count = 1;
			}
			/* Dialog sheets (including the power menu) are pure
			 * blurred glass: never shift their hue toward a tint. */
			if (gcard_count > 0)
				blur = glass_gpu_render(rgba, uw, uh, gcards,
					gcard_count, eff_scale, luma,
					dialog ? 0.0f : 0.05f);
			free(rgba);
		}
	}
	if (blur != NULL) {
		bw = uw;
		bh = uh;
		radius = -1;
		free(capture);
	} else {
	int ds = BLUR_DOWNSAMPLE;
	bw = cap_w / ds;
	bh = cap_h / ds;
	if (bw < 4 || bh < 4) {
		wlr_scene_timer_finish(&scene_timer);
		free(capture);
		return false;
	}
	if (!pixel_buffer_size_valid(bw, bh, 4u)) {
		wlr_scene_timer_finish(&scene_timer);
		free(capture);
		return false;
	}
	uint32_t *down = malloc((size_t)bw * (size_t)bh * 4u);
	if (down == NULL) {
		wlr_scene_timer_finish(&scene_timer);
		free(capture);
		return false;
	}
	for (int y = 0; y < bh; y++) {
		for (int x = 0; x < bw; x++) {
			uint32_t r = 0, g = 0, b = 0;
			for (int dy = 0; dy < ds; dy++) {
				for (int dx = 0; dx < ds; dx++) {
					uint32_t p = capture[(size_t)(y * ds + dy) * (size_t)cap_w +
						(size_t)(x * ds + dx)];
					p = readback_to_argb(p, read_format);
					r += (p >> 16) & 0xff;
					g += (p >> 8) & 0xff;
					b += p & 0xff;
				}
			}
			int n = ds * ds;
			down[(size_t)y * (size_t)bw + (size_t)x] =
				0xff000000u | ((r / (uint32_t)n) << 16) |
				((g / (uint32_t)n) << 8) | (b / (uint32_t)n);
		}
	}
	free(capture);

	radius = (int)lround(BLUR_LOGICAL_RADIUS * scale / (double)ds);
	radius = clamp_int(radius, 2, 24);
	uint32_t *tmp = malloc((size_t)bw * (size_t)bh * 4u);
	if (tmp == NULL) {
		wlr_scene_timer_finish(&scene_timer);
		free(down);
		return false;
	}
	for (int pass = 0; pass < 2; pass++) {
		box_blur_pass(down, tmp, bw, bh, radius);
	}
	free(tmp);

	/* Feather the outer edge so the blur rect does not show a hard border
	 * around the OSD's transparent padding / shadow. */
	int feather = clamp_int((bw < bh ? bw : bh) / 10, BLUR_FEATHER_MIN, 16);
	for (int y = 0; y < bh; y++) {
		for (int x = 0; x < bw; x++) {
			int d = x;
			if (bw - 1 - x < d) d = bw - 1 - x;
			if (y < d) d = y;
			if (bh - 1 - y < d) d = bh - 1 - y;
			if (d >= feather) {
				continue;
			}
			uint32_t p = down[(size_t)y * (size_t)bw + (size_t)x];
			uint32_t a = (uint32_t)d * 255u / (uint32_t)feather;
			uint32_t r = ((p >> 16) & 0xff) * a / 255u;
			uint32_t g = ((p >> 8) & 0xff) * a / 255u;
			uint32_t b = (p & 0xff) * a / 255u;
			down[(size_t)y * (size_t)bw + (size_t)x] =
				(a << 24) | (r << 16) | (g << 8) | b;
		}
	}

	blur = blur_buffer_create(bw, bh, DRM_FORMAT_ARGB8888);
	if (blur == NULL) {
		wlr_scene_timer_finish(&scene_timer);
		free(down);
		return false;
	}
	memcpy(blur->data, down, (size_t)bw * (size_t)bh * 4u);
	free(down);
	}

	if (server->blur_node == NULL) {
		server->blur_node =
			wlr_scene_buffer_create(server->blur_tree, &blur->base);
		if (server->blur_node == NULL) {
			wlr_scene_timer_finish(&scene_timer);
			wlr_buffer_drop(&blur->base);
			return false;
		}
		wlr_scene_buffer_set_filter_mode(server->blur_node,
			WLR_SCALE_FILTER_BILINEAR);
	} else {
		wlr_scene_buffer_set_buffer(server->blur_node, &blur->base);
	}
	/* Keep the glass node in the dedicated blur_tree.  It sits above the
	 * page (toplevel/workspace trees) and below layer_overlay, which is
	 * exactly where the OSD/control layer sheets composite over it.
	 * Reparenting it into layer_overlay_tree and lowering it to the bottom
	 * also worked, but made the ordering depend on layer-surface insertion
	 * order; the dedicated tree is stable across overlay remaps. */
	wlr_scene_node_set_position(&server->blur_node->node, lx, ly);
	wlr_scene_buffer_set_dest_size(server->blur_node, lw, lh);
	wlr_scene_node_set_enabled(&server->blur_node->node, true);

	if (server->blur_buffer != NULL) {
		wlr_buffer_drop(&server->blur_buffer->base);
	}
	server->blur_buffer = blur;
	server->blur_rect_x = lx;
	server->blur_rect_y = ly;
	server->blur_rect_w = lw;
	server->blur_rect_h = lh;

	wlr_damage_ring_add_whole(&scene_output->damage_ring);
	wlr_output_schedule_frame(wlr_output);
	clock_gettime(CLOCK_MONOTONIC, &t3);
	if (getenv("TAIJI_BLUR_DEBUG")) {
		double render_ms = (t1.tv_sec - t0.tv_sec) * 1e3 +
			(t1.tv_nsec - t0.tv_nsec) / 1e6;
		double read_ms = (t2.tv_sec - t1.tv_sec) * 1e3 +
			(t2.tv_nsec - t1.tv_nsec) / 1e6;
		double rest_ms = (t3.tv_sec - t2.tv_sec) * 1e3 +
			(t3.tv_nsec - t2.tv_nsec) / 1e6;
		int64_t gpu_ns = wlr_scene_timer_get_duration_ns(&scene_timer);
		wlr_scene_timer_finish(&scene_timer);
		wlr_log(WLR_INFO,
			"osd blur: rect %d,%d %dx%d src %dx%d -> %dx%d r=%d "
			"build %.2f ms gpu %.2f ms read %.2f ms blur %.2f ms",
			lx, ly, lw, lh, cap_w, cap_h, bw, bh, radius,
			render_ms, gpu_ns >= 0 ? (double)gpu_ns / 1e6 : -1.0,
			read_ms, rest_ms);
	} else {
		wlr_scene_timer_finish(&scene_timer);
	}
	return true;
}

void taiji_blur_mark_dirty(struct taiji_server *server,
		struct wlr_output *output) {
	if (server == NULL) {
		return;
	}
	struct taiji_output *out;
	wl_list_for_each(out, &server->outputs, link) {
		if (output == NULL || out->wlr_output == output) {
			out->blur_dirty = true;
			wlr_output_schedule_frame(out->wlr_output);
			if (output != NULL) return;
		}
	}
}

void taiji_blur_mark_force(struct taiji_server *server,
		struct wlr_output *output) {
	if (server == NULL || output == NULL) {
		return;
	}
	struct taiji_output *out;
	wl_list_for_each(out, &server->outputs, link) {
		if (out->wlr_output == output) {
			out->blur_dirty = true;
			out->blur_force = true;
			wlr_output_schedule_frame(output);
			return;
		}
	}
}

void taiji_blur_before_commit(struct taiji_server *server,
		struct wlr_output *output) {
	if (server == NULL || output == NULL || server->blur_tree == NULL) {
		return;
	}
	if (getenv("TAIJI_COMPOSITOR_NO_BLUR") != NULL) {
		return;
	}
	struct taiji_output *out = NULL;
	struct taiji_output *iter;
	wl_list_for_each(iter, &server->outputs, link) {
		if (iter->wlr_output == output) {
			out = iter;
			break;
		}
	}
	if (out == NULL || !out->blur_dirty) {
		return;
	}
	/* Live backdrop: recompute on every client frame commit.  Static scenes
	 * do not commit, so this still costs 0 when nothing is moving. */
	out->blur_dirty = false;

	struct wlr_scene_output *scene_output =
		wlr_scene_get_scene_output(server->scene, output);
	if (scene_output == NULL) {
		return;
	}

	struct taiji_layer_surface *layer = find_osd_layer(server, output);
	if (layer == NULL) {
		out->blur_force = false;
		blur_hide(server, scene_output);
		return;
	}

	/* blur_dirty is set by commits of the windows *behind* the glass layer,
	 * so the backdrop changed even if the glass rect is identical.  Skipping
	 * the snapshot on a matching rect kept the first (sometimes empty) capture
	 * forever, which showed up as the control centre losing its glass. */
	(void)server->blur_rect_w;
	out->blur_force = false;
	snapshot(server, out, scene_output, layer);
}

static char g_glass_cap_path[512];

bool taiji_blur_gpu_ready(void) {
	return g_gpu.ready;
}

/* Advertise the live glass capability to the session UI.  The app only turns
 * on its GPU material when this marker exists, so an older compositor cannot
 * make it use a backend that is not there. */
static void glass_capability_write(struct taiji_server *server) {
	(void)server;
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt == NULL || *rt == '\0') return;
	char dir[512];
	snprintf(dir, sizeof(dir), "%s/taiji", rt);
	mkdir(dir, 0700);
	snprintf(g_glass_cap_path, sizeof(g_glass_cap_path),
		"%s/glass_live", dir);
	if (!g_gpu.ready) {
		unlink(g_glass_cap_path);
		g_glass_cap_path[0] = '\0';
		return;
	}
	FILE *f = fopen(g_glass_cap_path, "w");
	if (f == NULL) {
		wlr_log(WLR_INFO, "glass: cannot write capability marker %s",
			g_glass_cap_path);
		g_glass_cap_path[0] = '\0';
		return;
	}
	fputs("gpu\n", f);
	fclose(f);
	wlr_log(WLR_INFO, "glass: advertised live GPU capability at %s",
		g_glass_cap_path);
}

void taiji_blur_init(struct taiji_server *server) {
	if (server == NULL || server->blur_tree == NULL) {
		return;
	}
	taiji_blur_gpu_init(server);
	glass_capability_write(server);
	server->blur_node = wlr_scene_buffer_create(server->blur_tree, NULL);
	if (server->blur_node == NULL) {
		wlr_log(WLR_ERROR, "osd blur: cannot create scene buffer");
		return;
	}
	wlr_scene_buffer_set_filter_mode(server->blur_node,
		WLR_SCALE_FILTER_BILINEAR);
	wlr_scene_node_set_enabled(&server->blur_node->node, false);
}

void taiji_blur_fini(struct taiji_server *server) {
	if (server == NULL) {
		return;
	}
	if (g_glass_cap_path[0] != '\0') {
		unlink(g_glass_cap_path);
		g_glass_cap_path[0] = '\0';
	}
	if (server->blur_node != NULL) {
		wlr_scene_node_set_enabled(&server->blur_node->node, false);
		wlr_scene_buffer_set_buffer(server->blur_node, NULL);
	}
	if (server->blur_buffer != NULL) {
		wlr_buffer_drop(&server->blur_buffer->base);
		server->blur_buffer = NULL;
	}
	server->blur_node = NULL;
	server->blur_tree = NULL;
	server->blur_rect_x = 0;
	server->blur_rect_y = 0;
	server->blur_rect_w = 0;
	server->blur_rect_h = 0;
	memset(&g_gpu, 0, sizeof(g_gpu));
	if (g_glass_cap_path[0] != '\0') {
		unlink(g_glass_cap_path);
		g_glass_cap_path[0] = '\0';
	}
}
