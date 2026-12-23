#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shell.h"
#include "rlgl.h"

static float primary_luma = 0.35f;

float wallpaper_luma(void) { return primary_luma; }

static const char *normalize_mode(const char *m)
{
    if (!m || !m[0]) return "fill";
    if (!strcmp(m, "fit") || !strcmp(m, "crop-h") || !strcmp(m, "crop-v")) return m;
    return "fill";
}

// Fallback when an image can't be decoded: a soft diagonal gradient.
static Image procedural(int w, int h)
{
    Image img = GenImageGradientLinear(w, h, 135, cfg.dark ? gfx_rgb(0x06122B) : gfx_rgb(0xDCE9F8),
                                       cfg.dark ? gfx_rgb(0x0A2F66) : gfx_rgb(0xF5F9FD));
    return img;
}

static void fit_size(int sw, int sh, int dw, int dh, int *ow, int *oh)
{
    long long w = sw, h = sh;
    if (w <= 0 || h <= 0 || dw <= 0 || dh <= 0) { *ow = dw; *oh = dh; return; }
    if (w * dh > h * dw) { *ow = dw; *oh = (int)(h * dw / w); }
    else { *ow = (int)(w * dh / h); *oh = dh; }
    if (*ow < 1) *ow = 1;
    if (*oh < 1) *oh = 1;
}

static void crop_axis(Image *img, int w, int h, bool horizontal)
{
    // horizontal=true: keep full height ratio, crop left/right (fit height).
    // horizontal=false: keep full width ratio, crop top/bottom (fit width).
    int cw = img->width, ch = img->height;
    if (horizontal) {
        ch = img->height;
        cw = (int)((long long)ch * w / h);
        if (cw > img->width) { cw = img->width; ch = (int)((long long)cw * h / w); }
    } else {
        cw = img->width;
        ch = (int)((long long)cw * h / w);
        if (ch > img->height) { ch = img->height; cw = (int)((long long)ch * w / h); }
    }
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    ImageCrop(img, (Rectangle){ (float)((img->width - cw) / 2), (float)((img->height - ch) / 2), (float)cw, (float)ch });
}

void wallpaper_unload(Wallpaper *wp)
{
    if (!wp) return;
    if (wp->full.id) UnloadTexture(wp->full);
    if (wp->blurred.id) UnloadTexture(wp->blurred);
    memset(wp, 0, sizeof *wp);
}

void wallpaper_load(Wallpaper *wp, int screen_w, int screen_h, int scale, const char *output_name, bool primary)
{
    if (!wp) return;
    char path[700];
    config_wallpaper_path_for(output_name, path, sizeof path);
    const char *mode = normalize_mode(config_wallpaper_mode_for(output_name));
    int w = screen_w * scale, h = screen_h * scale;
    if (wp->full.id && !strcmp(path, wp->path) && !strcmp(mode, wp->mode) && w == wp->w && h == wp->h) {
        if (primary) { primary_luma = wp->icon_luma; gfx_set_backdrop(wp->blurred, screen_w, screen_h); }
        return;
    }
    str_copy(wp->path, sizeof wp->path, path);
    str_copy(wp->mode, sizeof wp->mode, mode);
    wp->w = w;
    wp->h = h;

    Image img = gfx_load_image(path);
    if (!img.data) img = procedural(w, h);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);

    // Blur/backdrop always comes from a cover-cropped image so panels have a
    // full backdrop even in fit/crop modes.
    Image blur_src = ImageCopy(img);
    gfx_crop_cover(&blur_src, w, h);
    if (blur_src.width > w) ImageResize(&blur_src, w, h);
    Image small = ImageCopy(blur_src);
    ImageResize(&small, screen_w / 10 > 16 ? screen_w / 10 : 16, screen_h / 10 > 16 ? screen_h / 10 : 16);
    ImageBlurGaussian(&small, 5);
    UnloadImage(blur_src);

    // Average brightness of the left strip, where the desktop icons sit.
    const unsigned char *px = small.data;
    int strip = small.width / 5 > 0 ? small.width / 5 : 1;
    double sum = 0;
    for (int y = 0; y < small.height; y++)
        for (int x = 0; x < strip; x++) {
            const unsigned char *p = px + (size_t)(y * small.width + x) * 4;
            sum += 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
        }
    wp->icon_luma = (float)(sum / (255.0 * strip * small.height));

    if (!strcmp(mode, "fit")) {
        int fw, fh;
        fit_size(img.width, img.height, w, h, &fw, &fh);
        if (img.width > fw || img.height > fh) ImageResize(&img, fw, fh); // never upscale
    } else if (!strcmp(mode, "crop-h")) {
        crop_axis(&img, w, h, true);
        if (img.height > h) {
            int nw = (int)((long long)img.width * h / img.height);
            ImageResize(&img, nw > 0 ? nw : 1, h);
        }
    } else if (!strcmp(mode, "crop-v")) {
        crop_axis(&img, w, h, false);
        if (img.width > w) {
            int nh = (int)((long long)img.height * w / img.width);
            ImageResize(&img, w, nh > 0 ? nh : 1);
        }
    } else {
        gfx_crop_cover(&img, w, h);
        if (img.width > w) ImageResize(&img, w, h); // never upscale on the CPU
    }

    if (wp->full.id) UnloadTexture(wp->full);
    if (wp->blurred.id) UnloadTexture(wp->blurred);
    wp->full = LoadTextureFromImage(img);
    SetTextureFilter(wp->full, TEXTURE_FILTER_BILINEAR);
    SetTextureWrap(wp->full, TEXTURE_WRAP_CLAMP);
    wp->blurred = LoadTextureFromImage(small);
    SetTextureFilter(wp->blurred, TEXTURE_FILTER_BILINEAR);
    SetTextureWrap(wp->blurred, TEXTURE_WRAP_CLAMP);
    UnloadImage(img);
    UnloadImage(small);
    if (primary) {
        primary_luma = wp->icon_luma;
        gfx_set_backdrop(wp->blurred, screen_w, screen_h);
    }
}

void wallpaper_draw(const Wallpaper *wp, int width, int height)
{
    if (!wp || !wp->full.id) return;
    Rectangle src = { 0, 0, (float)wp->full.width, (float)wp->full.height };
    Rectangle dst = { 0, 0, (float)width, (float)height };
    const char *mode = wp->mode[0] ? wp->mode : "fill";
    if (!strcmp(mode, "fit")) {
        // Contain: show the whole image, centered, with dark bars.
        float scale = fminf((float)width / wp->full.width, (float)height / wp->full.height);
        dst.width = wp->full.width * scale;
        dst.height = wp->full.height * scale;
        dst.x = (width - dst.width) / 2;
        dst.y = (height - dst.height) / 2;
        ClearBackground(cfg.dark ? (Color){ 12, 12, 12, 255 } : (Color){ 24, 24, 24, 255 });
    } else {
        // Cover-fit (fill / crop-h / crop-v). Secondary outputs with another
        // aspect ratio stay undistorted.
        float want = (float)width / height, have = (float)wp->full.width / wp->full.height;
        if (have > want) {
            src.width = wp->full.height * want;
            src.x = (wp->full.width - src.width) / 2;
        } else {
            src.height = wp->full.width / want;
            src.y = (wp->full.height - src.height) / 2;
        }
    }
    DrawTexturePro(wp->full, src, dst, (Vector2){ 0, 0 }, 0, WHITE);
}
