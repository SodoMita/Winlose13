#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shell.h"
#include "rlgl.h"

static Texture2D full, blurred;
static char loaded_path[700];
static int loaded_w, loaded_h;
static float icon_luma;

// Fallback when an image can't be decoded: a soft diagonal gradient.
static Image procedural(int w, int h)
{
    Image img = GenImageGradientLinear(w, h, 135, cfg.dark ? gfx_rgb(0x0d1033) : gfx_rgb(0xdfe2fb),
                                       cfg.dark ? gfx_rgb(0x3a2466) : gfx_rgb(0xfbe4ea));
    return img;
}

static void cover_crop(Image *img, int w, int h)
{
    float want = (float)w / h, have = (float)img->width / img->height;
    Rectangle r = { 0, 0, (float)img->width, (float)img->height };
    if (have > want) {
        r.width = img->height * want;
        r.x = (img->width - r.width) / 2;
    } else {
        r.height = img->width / want;
        r.y = (img->height - r.height) / 2;
    }
    ImageCrop(img, r);
}

void wallpaper_load(int screen_w, int screen_h, int scale)
{
    char path[700];
    config_wallpaper_path(path, sizeof path);
    int w = screen_w * scale, h = screen_h * scale;
    if (full.id && !strcmp(path, loaded_path) && w == loaded_w && h == loaded_h) return;
    str_copy(loaded_path, sizeof loaded_path, path);
    loaded_w = w;
    loaded_h = h;

    Image img = gfx_load_image(path);
    if (!img.data) img = procedural(w, h);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    cover_crop(&img, w, h);
    if (img.width > w) ImageResize(&img, w, h); // never upscale on the CPU

    Image small = ImageCopy(img);
    ImageResize(&small, screen_w / 10 > 16 ? screen_w / 10 : 16, screen_h / 10 > 16 ? screen_h / 10 : 16);
    ImageBlurGaussian(&small, 5);

    // Average brightness of the left strip, where the desktop icons sit.
    const unsigned char *px = small.data;
    int strip = small.width / 5 > 0 ? small.width / 5 : 1;
    double sum = 0;
    for (int y = 0; y < small.height; y++)
        for (int x = 0; x < strip; x++) {
            const unsigned char *p = px + (size_t)(y * small.width + x) * 4;
            sum += 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
        }
    icon_luma = (float)(sum / (255.0 * strip * small.height));

    if (full.id) UnloadTexture(full);
    if (blurred.id) UnloadTexture(blurred);
    full = LoadTextureFromImage(img);
    SetTextureFilter(full, TEXTURE_FILTER_BILINEAR);
    SetTextureWrap(full, TEXTURE_WRAP_CLAMP);
    blurred = LoadTextureFromImage(small);
    SetTextureFilter(blurred, TEXTURE_FILTER_BILINEAR);
    SetTextureWrap(blurred, TEXTURE_WRAP_CLAMP);
    UnloadImage(img);
    UnloadImage(small);
    gfx_set_backdrop(blurred, screen_w, screen_h);
}

void wallpaper_draw(int width, int height)
{
    if (!full.id) return;
    // Cover-fit, so secondary outputs with another aspect ratio stay undistorted.
    float want = (float)width / height, have = (float)full.width / full.height;
    Rectangle src = { 0, 0, (float)full.width, (float)full.height };
    if (have > want) {
        src.width = full.height * want;
        src.x = (full.width - src.width) / 2;
    } else {
        src.height = full.width / want;
        src.y = (full.height - src.height) / 2;
    }
    DrawTexturePro(full, src, (Rectangle){ 0, 0, (float)width, (float)height }, (Vector2){ 0, 0 }, 0, WHITE);
}

float wallpaper_luma(void) { return icon_luma; }
