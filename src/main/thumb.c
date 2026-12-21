// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "thumb.h"
#include "util.h"

#include <errno.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <jpeglib.h>
#include <png.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <webp/decode.h>
#include <webp/encode.h>

#define THUMB_MAX_DIM 256
#define THUMB_QUALITY 80.0f

static char *thumb_dir_sub(const char *sub)
{
    const char *xdg = getenv("XDG_CACHE_HOME");
    char *dir;
    if (xdg && *xdg)
        dir = xasprintf("%s/taiji/%s", xdg, sub);
    else {
        const char *home = getenv("HOME");
        dir = xasprintf("%s/.cache/taiji/%s", home && *home ? home : "/tmp", sub);
    }
    return dir;
}

static char *thumb_dir(void) { return thumb_dir_sub("covers"); }

static bool is_image_ext(const char *path)
{
    const char *ext = path_extension(path);
    return str_ieq(ext, "png") || str_ieq(ext, "jpg") || str_ieq(ext, "jpeg") ||
           str_ieq(ext, "webp");
}

static unsigned char *decode_png(const char *path, int *ow, int *oh)
{
    png_image image;
    memset(&image, 0, sizeof(image));
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&image, path)) return NULL;
    image.format = PNG_FORMAT_RGBA;
    size_t bytes = PNG_IMAGE_SIZE(image);
    unsigned char *px = malloc(bytes);
    if (!px) {
        png_image_free(&image);
        return NULL;
    }
    if (!png_image_finish_read(&image, NULL, px, 0, NULL)) {
        free(px);
        png_image_free(&image);
        return NULL;
    }
    *ow = (int)image.width;
    *oh = (int)image.height;
    png_image_free(&image);
    return px;
}

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
} JpegErr;

static void jpeg_error_exit(j_common_ptr cinfo)
{
    JpegErr *err = (JpegErr *)cinfo->err;
    longjmp(err->jb, 1);
}

static unsigned char *decode_jpeg(const char *path, int *ow, int *oh)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    struct jpeg_decompress_struct cinfo;
    JpegErr jerr;
    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpeg_error_exit;
    unsigned char *volatile rgba = NULL;
    unsigned char *volatile row = NULL;
    if (setjmp(jerr.jb)) {
        free((void *)rgba);
        free((void *)row);
        jpeg_destroy_decompress(&cinfo);
        fclose(f);
        return NULL;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, f);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);
    int w = (int)cinfo.output_width;
    int h = (int)cinfo.output_height;
    if (w <= 0 || h <= 0) {
        jpeg_destroy_decompress(&cinfo);
        fclose(f);
        return NULL;
    }
    rgba = malloc((size_t)w * (size_t)h * 4);
    row = malloc((size_t)w * 3);
    if (!rgba || !row) {
        free((void *)rgba);
        free((void *)row);
        jpeg_destroy_decompress(&cinfo);
        fclose(f);
        return NULL;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        int y = (int)cinfo.output_scanline;
        JSAMPROW rowp = (JSAMPROW)row;
        JSAMPARRAY rows = &rowp;
        jpeg_read_scanlines(&cinfo, rows, 1);
        unsigned char *dst = (unsigned char *)rgba + (size_t)y * w * 4;
        const unsigned char *srcrow = (const unsigned char *)row;
        for (int x = 0; x < w; x++) {
            dst[x * 4 + 0] = srcrow[x * 3 + 0];
            dst[x * 4 + 1] = srcrow[x * 3 + 1];
            dst[x * 4 + 2] = srcrow[x * 3 + 2];
            dst[x * 4 + 3] = 255;
        }
    }
    free((void *)row);
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(f);
    *ow = w;
    *oh = h;
    return (unsigned char *)rgba;
}

static unsigned char *decode_webp(const char *path, int *ow, int *oh)
{
    size_t len = 0;
    char *data = read_file(path, &len);
    if (!data) return NULL;
    int w = 0, h = 0;
    uint8_t *px = WebPDecodeRGBA((const uint8_t *)data, len, &w, &h);
    free(data);
    if (!px || w <= 0 || h <= 0) {
        if (px) WebPFree(px);
        return NULL;
    }
    size_t bytes = (size_t)w * (size_t)h * 4;
    unsigned char *out = malloc(bytes);
    if (!out) {
        WebPFree(px);
        return NULL;
    }
    memcpy(out, px, bytes);
    WebPFree(px);
    *ow = w;
    *oh = h;
    return out;
}

static unsigned char sample_channel(const unsigned char *px, int w, int h,
                                    float fx, float fy, int ch)
{
    int x0 = (int)floorf(fx);
    int y0 = (int)floorf(fy);
    int x1 = x0 + 1;
    int y1 = y0 + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= w) x1 = w - 1;
    if (y1 >= h) y1 = h - 1;
    if (x0 >= w) x0 = w - 1;
    if (y0 >= h) y0 = h - 1;
    float tx = fx - floorf(fx);
    float ty = fy - floorf(fy);
    float a = px[((size_t)y0 * w + x0) * 4 + ch];
    float b = px[((size_t)y0 * w + x1) * 4 + ch];
    float c = px[((size_t)y1 * w + x0) * 4 + ch];
    float d = px[((size_t)y1 * w + x1) * 4 + ch];
    float top = a + (b - a) * tx;
    float bot = c + (d - c) * tx;
    float v = top + (bot - top) * ty;
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return (unsigned char)(v + 0.5f);
}

static unsigned char *resize_rgba(const unsigned char *src, int sw, int sh,
                                  int dw, int dh)
{
    unsigned char *dst = malloc((size_t)dw * (size_t)dh * 4);
    if (!dst) return NULL;
    for (int y = 0; y < dh; y++) {
        float sy = ((float)y + 0.5f) * (float)sh / (float)dh - 0.5f;
        if (sy < 0) sy = 0;
        for (int x = 0; x < dw; x++) {
            float sx = ((float)x + 0.5f) * (float)sw / (float)dw - 0.5f;
            if (sx < 0) sx = 0;
            unsigned char *o = dst + ((size_t)y * dw + x) * 4;
            for (int c = 0; c < 4; c++)
                o[c] = sample_channel(src, sw, sh, sx, sy, c);
        }
    }
    return dst;
}

static bool thumb_aspect_from_file(const char *path, float *out_aspect)
{
    if (!out_aspect) return true;
    size_t len = 0;
    char *data = read_file(path, &len);
    if (!data) return false;
    int w = 0, h = 0;
    bool ok = WebPGetInfo((const uint8_t *)data, len, &w, &h) && w > 0 && h > 0;
    free(data);
    if (ok) *out_aspect = (float)w / (float)h;
    return ok;
}

static char *thumb_ensure_impl(const char *src_path, int max_dim,
                               const char *sub, float *out_aspect)
{
    if (!src_path || !*src_path || !file_exists(src_path)) return NULL;
    if (out_aspect) *out_aspect = 0.0f;
    if (!is_image_ext(src_path)) return NULL;
    char *dir = thumb_dir_sub(sub);
    mkdir_p(dir);
    uint32_t h = fnv1a(src_path);
    char *thumb = xasprintf("%s/%08x.webp", dir, h);
    free(dir);
    struct stat ss, ts;
    if (stat(src_path, &ss) != 0) {
        free(thumb);
        return NULL;
    }
    if (stat(thumb, &ts) == 0 && ts.st_size > 0 && ts.st_mtime >= ss.st_mtime) {
        thumb_aspect_from_file(thumb, out_aspect);
        return thumb;
    }
    int sw = 0, sh = 0;
    unsigned char *src = NULL;
    const char *ext = path_extension(src_path);
    if (str_ieq(ext, "png"))
        src = decode_png(src_path, &sw, &sh);
    else if (str_ieq(ext, "jpg") || str_ieq(ext, "jpeg"))
        src = decode_jpeg(src_path, &sw, &sh);
    else if (str_ieq(ext, "webp"))
        src = decode_webp(src_path, &sw, &sh);
    if (!src || sw <= 0 || sh <= 0) {
        free(src);
        free(thumb);
        return NULL;
    }
    if (out_aspect) *out_aspect = (float)sw / (float)sh;
    int dw = sw, dh = sh;
    if (sw > max_dim || sh > max_dim) {
        float scale = fminf((float)max_dim / (float)sw,
                            (float)max_dim / (float)sh);
        dw = (int)lroundf((float)sw * scale);
        dh = (int)lroundf((float)sh * scale);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
    }
    unsigned char *scaled = NULL;
    const unsigned char *use = src;
    if (dw != sw || dh != sh) {
        scaled = resize_rgba(src, sw, sh, dw, dh);
        if (scaled) use = scaled;
        else { dw = sw; dh = sh; }
    }
    uint8_t *out = NULL;
    size_t out_len = WebPEncodeRGBA(use, dw, dh, dw * 4, THUMB_QUALITY, &out);
    free(scaled);
    free(src);
    if (!out || out_len == 0) {
        if (out) WebPFree(out);
        free(thumb);
        return NULL;
    }
    bool ok = write_file_atomic(thumb, (const char *)out, out_len);
    WebPFree(out);
    if (!ok) {
        free(thumb);
        return NULL;
    }
    return thumb;
}

char *thumb_ensure(const char *src_path, float *out_aspect)
{
    return thumb_ensure_impl(src_path, THUMB_MAX_DIM, "covers", out_aspect);
}

char *thumb_ensure_shots(const char *src_path)
{
    return thumb_ensure_impl(src_path, 480, "shots", NULL);
}

void thumb_prune(int max_age_days)
{
    if (max_age_days <= 0) return;
    char *dir = thumb_dir();
    int n = 0;
    char **entries = list_dir(dir, &n);
    time_t now = time(NULL);
    time_t limit = now - (time_t)max_age_days * 86400;
    for (int i = 0; i < n; i++) {
        if (path_extension(entries[i]) == NULL) continue;
        char *path = path_join(dir, entries[i]);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_mtime < limit)
            unlink(path);
        free(path);
    }
    free_strv(entries, n);
    free(dir);
}
