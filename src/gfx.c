#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <webp/demux.h>

#include "gfx.h"
#include "rlgl.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "external/stb_truetype.h" // exact glyph advances for text layout
#pragma GCC diagnostic pop
#include "util.h"

Theme T;
float gfx_alpha = 1.0f;

static int surf_w, surf_h, surf_scale = 1;
static float origin_x, origin_y;
static Texture2D backdrop;
static int screen_w = 1, screen_h = 1;

static Rectangle clips[8];
static int nclip;

/* ---------------------------------------------------------------- shader */

static Shader sdf;
static int u_size, u_pad, u_radius, u_border, u_bcolor, u_soft, u_mode, u_color2, u_uv, u_aa;

static const char *HDR_ES2 =
    "#version 100\n"
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n"
    "varying vec2 fragTexCoord;\nvarying vec4 fragColor;\n#define TEX texture2D\n#define OUT gl_FragColor\n";
static const char *HDR_ES3 =
    "#version 300 es\nprecision highp float;\nin vec2 fragTexCoord;\nin vec4 fragColor;\nout vec4 outColor;\n"
    "#define TEX texture\n#define OUT outColor\n";
static const char *HDR_GL33 =
    "#version 330\nin vec2 fragTexCoord;\nin vec4 fragColor;\nout vec4 outColor;\n"
    "#define TEX texture\n#define OUT outColor\n";
static const char *HDR_GL21 =
    "#version 120\nvarying vec2 fragTexCoord;\nvarying vec4 fragColor;\n#define TEX texture2D\n#define OUT gl_FragColor\n";

// Modes: 0 fill, 1 shadow, 2 glass (blurred wallpaper), 3 image, 4 gradient.
static const char *FS_BODY =
    "uniform sampler2D texture0;\n"
    "uniform vec2 uSize; uniform vec2 uPad; uniform float uRadius; uniform float uBorder;\n"
    "uniform vec4 uBorderColor; uniform float uSoft; uniform float uMode; uniform vec4 uColor2;\n"
    "uniform vec4 uUV; uniform float uAA;\n"
    "float roundBox(vec2 p, vec2 b, float r) {\n"
    "    vec2 q = abs(p) - b + vec2(r);\n"
    "    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0))) - r;\n"
    "}\n"
    "float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }\n"
    "void main() {\n"
    "    vec2 local = fragTexCoord - uPad;\n"
    "    float d = roundBox(local - uSize * 0.5, uSize * 0.5, uRadius);\n"
    "    if (uMode > 0.5 && uMode < 1.5) {\n"
    "        float a = 1.0 - smoothstep(-uSoft, uSoft, d);\n"
    "        OUT = vec4(fragColor.rgb, fragColor.a * a * a);\n"
    "        return;\n"
    "    }\n"
    "    float cov = clamp(0.5 - d / uAA, 0.0, 1.0);\n"
    "    vec4 col = fragColor;\n"
    "    if (uMode > 1.5 && uMode < 2.5) {\n"
    "        vec2 uv = (uUV.xy + local) / uUV.zw;\n"
    "        vec3 bg = TEX(texture0, clamp(uv, 0.0, 1.0)).rgb;\n"
    "        vec3 glass = mix(bg, uColor2.rgb, uColor2.a);\n"
    "        glass += (hash(floor(local)) - 0.5) * 0.018;\n"
    "        col = vec4(glass, fragColor.a);\n"
    "    } else if (uMode > 2.5 && uMode < 3.5) {\n"
    "        vec2 uv = uUV.xy + local / uSize * uUV.zw;\n"
    "        col = TEX(texture0, clamp(uv, min(uUV.xy, uUV.xy + uUV.zw), max(uUV.xy, uUV.xy + uUV.zw))) * fragColor;\n"
    "    } else if (uMode > 3.5) {\n"
    "        float t = clamp(uUV.x > 0.5 ? local.y / uSize.y : local.x / uSize.x, 0.0, 1.0);\n"
    "        col = mix(fragColor, uColor2, t);\n"
    "    }\n"
    "    if (uBorder > 0.0) {\n"
    "        float inner = clamp(0.5 - (d + uBorder) / uAA, 0.0, 1.0);\n"
    "        float ba = uBorderColor.a;\n"
    "        float oa = ba + col.a * (1.0 - ba);\n"
    "        vec3 orgb = (uBorderColor.rgb * ba + col.rgb * col.a * (1.0 - ba)) / max(oa, 0.0001);\n"
    "        col = mix(col, vec4(orgb, oa), (cov - inner) / max(cov, 0.0001));\n"
    "    }\n"
    "    OUT = vec4(col.rgb, col.a * cov);\n"
    "}\n";

static void load_shader(void)
{
    const char *hdr;
    switch (rlGetVersion()) {
    case RL_OPENGL_ES_20: hdr = HDR_ES2; break;
    case RL_OPENGL_ES_30: hdr = HDR_ES3; break;
    case RL_OPENGL_21: hdr = HDR_GL21; break;
    default: hdr = HDR_GL33; break;
    }
    static char fs[8192];
    snprintf(fs, sizeof fs, "%s%s", hdr, FS_BODY);
    sdf = LoadShaderFromMemory(NULL, fs);
    u_size = GetShaderLocation(sdf, "uSize");
    u_pad = GetShaderLocation(sdf, "uPad");
    u_radius = GetShaderLocation(sdf, "uRadius");
    u_border = GetShaderLocation(sdf, "uBorder");
    u_bcolor = GetShaderLocation(sdf, "uBorderColor");
    u_soft = GetShaderLocation(sdf, "uSoft");
    u_mode = GetShaderLocation(sdf, "uMode");
    u_color2 = GetShaderLocation(sdf, "uColor2");
    u_uv = GetShaderLocation(sdf, "uUV");
    u_aa = GetShaderLocation(sdf, "uAA");
}

/* ---------------------------------------------------------------- colors */

Color gfx_fade(Color c, float a)
{
    float v = c.a * a;
    c.a = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5f);
    return c;
}

Color gfx_mix(Color a, Color b, float t)
{
    Color r;
    r.r = (unsigned char)(a.r + (b.r - a.r) * t);
    r.g = (unsigned char)(a.g + (b.g - a.g) * t);
    r.b = (unsigned char)(a.b + (b.b - a.b) * t);
    r.a = (unsigned char)(a.a + (b.a - a.a) * t);
    return r;
}

Color gfx_rgb(unsigned hex) { return (Color){ (hex >> 16) & 255, (hex >> 8) & 255, hex & 255, 255 }; }
Color gfx_rgba(unsigned hex, int a)
{
    Color c = gfx_rgb(hex);
    c.a = (unsigned char)a;
    return c;
}

void theme_set(bool dark, Color accent)
{
    T.dark = dark;
    T.accent = dark ? gfx_mix(accent, WHITE, 0.12f) : gfx_mix(accent, BLACK, 0.08f);
    T.accent_soft = gfx_fade(T.accent, dark ? 0.24f : 0.16f);
    float lum = (0.299f * T.accent.r + 0.587f * T.accent.g + 0.114f * T.accent.b) / 255.0f;
    T.on_accent = lum > 0.66f ? gfx_rgb(0x12111a) : WHITE;
    T.danger = gfx_rgb(0xE5484D);
    T.success = gfx_rgb(0x3DD68C);
    T.warning = gfx_rgb(0xF5B544);
    if (dark) {
        T.panel = gfx_rgba(0x191823, 214);
        T.card = gfx_rgba(0xffffff, 13);
        T.card_hover = gfx_rgba(0xffffff, 26);
        T.card_press = gfx_rgba(0xffffff, 8);
        T.field = gfx_rgba(0x0b0a10, 120);
        T.stroke = gfx_rgba(0xffffff, 20);
        T.stroke_strong = gfx_rgba(0xffffff, 36);
        T.text = gfx_rgb(0xF3F2F9);
        T.text2 = gfx_rgb(0xB9B6C8);
        T.text3 = gfx_rgb(0x7F7C91);
        T.window = gfx_rgb(0x1C1B26);
        T.sidebar = gfx_rgb(0x171620);
        T.shadow = gfx_rgba(0x000000, 130);
    } else {
        T.panel = gfx_rgba(0xF4F3FA, 205);
        T.card = gfx_rgba(0xffffff, 150);
        T.card_hover = gfx_rgba(0xffffff, 225);
        T.card_press = gfx_rgba(0xffffff, 110);
        T.field = gfx_rgba(0xffffff, 200);
        T.stroke = gfx_rgba(0x1c1446, 22);
        T.stroke_strong = gfx_rgba(0x1c1446, 40);
        T.text = gfx_rgb(0x1B1A27);
        T.text2 = gfx_rgb(0x55516A);
        T.text3 = gfx_rgb(0x8B879D);
        T.window = gfx_rgb(0xF7F6FB);
        T.sidebar = gfx_rgb(0xEEEDF5);
        T.shadow = gfx_rgba(0x140a3c, 70);
    }
}

/* ---------------------------------------------------------------- frame */

static void drop_fonts(void);
static bool atlas_stale, atlas_missed; // the glyph atlases lack something

void gfx_frame_begin(int width, int height, int scale)
{
    if (atlas_stale) drop_fonts(); // nothing is batched yet, so textures can go
    atlas_missed = false;
    surf_w = width;
    surf_h = height;
    surf_scale = scale;
    nclip = 0;
    origin_x = origin_y = 0;
    gfx_alpha = 1.0f;
    rlViewport(0, 0, width * scale, height * scale);
    rlMatrixMode(RL_PROJECTION);
    rlLoadIdentity();
    rlOrtho(0, width, height, 0, 0.0, 1.0);
    rlMatrixMode(RL_MODELVIEW);
    rlLoadIdentity();
    // Straight-alpha colors into a premultiplied framebuffer (what Wayland expects).
    rlSetBlendFactorsSeparate(RL_SRC_ALPHA, RL_ONE_MINUS_SRC_ALPHA, RL_ONE, RL_ONE_MINUS_SRC_ALPHA,
                              RL_FUNC_ADD, RL_FUNC_ADD);
    rlSetBlendMode(RL_BLEND_CUSTOM_SEPARATE);
    rlDisableScissorTest();
    ClearBackground(BLANK);
}

void gfx_frame_end(void)
{
    rlDrawRenderBatchActive();
    rlDisableScissorTest();
}

int gfx_scale(void) { return surf_scale; }

void gfx_set_backdrop(Texture2D blurred, int sw, int sh)
{
    backdrop = blurred;
    screen_w = sw > 0 ? sw : 1;
    screen_h = sh > 0 ? sh : 1;
}

void gfx_set_origin(float x, float y)
{
    origin_x = x;
    origin_y = y;
}

/* ---------------------------------------------------------------- shapes */

static void quad(Rectangle q, unsigned int tex, Color c)
{
    rlSetTexture(tex);
    rlBegin(RL_QUADS);
    rlColor4ub(c.r, c.g, c.b, c.a);
    rlNormal3f(0.0f, 0.0f, 1.0f);
    rlTexCoord2f(0, 0);
    rlVertex2f(q.x, q.y);
    rlTexCoord2f(0, q.height);
    rlVertex2f(q.x, q.y + q.height);
    rlTexCoord2f(q.width, q.height);
    rlVertex2f(q.x + q.width, q.y + q.height);
    rlTexCoord2f(q.width, 0);
    rlVertex2f(q.x + q.width, q.y);
    rlEnd();
    rlSetTexture(0);
}

typedef struct {
    float radius, border, soft, mode, pad;
    Color border_color, color2;
    float uv[4];
    unsigned int tex;
} Shape;

static void shape(Rectangle r, Color fill, const Shape *s)
{
    if (r.width <= 0 || r.height <= 0) return;
    float radius = s->radius;
    if (radius > r.width / 2) radius = r.width / 2;
    if (radius > r.height / 2) radius = r.height / 2;
    float size[2] = { r.width, r.height };
    float pad[2] = { s->pad, s->pad };
    float aa = 1.0f / (float)surf_scale;
    Color bc = gfx_fade(s->border_color, gfx_alpha);
    float bcv[4] = { bc.r / 255.f, bc.g / 255.f, bc.b / 255.f, bc.a / 255.f };
    float c2[4] = { s->color2.r / 255.f, s->color2.g / 255.f, s->color2.b / 255.f, s->color2.a / 255.f };
    if (s->mode == 4) c2[3] *= gfx_alpha;

    BeginShaderMode(sdf);
    SetShaderValue(sdf, u_size, size, SHADER_UNIFORM_VEC2);
    SetShaderValue(sdf, u_pad, pad, SHADER_UNIFORM_VEC2);
    SetShaderValue(sdf, u_radius, &radius, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sdf, u_border, &s->border, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sdf, u_bcolor, bcv, SHADER_UNIFORM_VEC4);
    SetShaderValue(sdf, u_soft, &s->soft, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sdf, u_mode, &s->mode, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sdf, u_color2, c2, SHADER_UNIFORM_VEC4);
    SetShaderValue(sdf, u_uv, s->uv, SHADER_UNIFORM_VEC4);
    SetShaderValue(sdf, u_aa, &aa, SHADER_UNIFORM_FLOAT);
    Rectangle q = { r.x - s->pad, r.y - s->pad, r.width + 2 * s->pad, r.height + 2 * s->pad };
    quad(q, s->tex ? s->tex : rlGetTextureIdDefault(), gfx_fade(fill, gfx_alpha));
    EndShaderMode();
}

void gfx_rect(Rectangle r, float radius, Color c)
{
    if (c.a == 0) return;
    Shape s = { .radius = radius, .pad = 1 };
    shape(r, c, &s);
}

void gfx_box(Rectangle r, float radius, Color fill, float border, Color border_color)
{
    Shape s = { .radius = radius, .border = border, .border_color = border_color, .pad = 1 };
    shape(r, fill, &s);
}

void gfx_gradient(Rectangle r, float radius, Color a, Color b, bool vertical)
{
    Shape s = { .radius = radius, .mode = 4, .color2 = b, .pad = 1, .uv = { vertical ? 1.f : 0.f, 0, 0, 0 } };
    shape(r, a, &s);
}

void gfx_shadow(Rectangle r, float radius, float blur, float dy, Color c)
{
    Shape s = { .radius = radius + blur * 0.3f, .soft = blur, .mode = 1, .pad = blur + 1 };
    r.y += dy;
    shape(r, c, &s);
}

void gfx_glass(Rectangle r, float radius, float opacity)
{
    Color tint = T.panel;
    Shape s = { .radius = radius, .border = 1, .border_color = T.stroke_strong, .pad = 1 };
    if (backdrop.id) {
        s.mode = 2;
        s.color2 = tint;
        s.tex = backdrop.id;
        s.uv[0] = origin_x + r.x;
        s.uv[1] = origin_y + r.y;
        s.uv[2] = (float)screen_w;
        s.uv[3] = (float)screen_h;
        shape(r, gfx_fade(WHITE, opacity), &s);
    } else {
        Color base = T.dark ? gfx_rgb(0x201f2c) : gfx_rgb(0xF1F0F7);
        shape(r, gfx_fade(base, opacity), &s);
    }
}

void gfx_circle(float cx, float cy, float radius, Color c)
{
    gfx_rect((Rectangle){ cx - radius, cy - radius, radius * 2, radius * 2 }, radius, c);
}

void gfx_image(Texture2D t, Rectangle src, Rectangle dst, float radius, Color tint)
{
    if (!t.id) return;
    Shape s = { .radius = radius, .mode = 3, .pad = 1, .tex = t.id,
                .uv = { src.x / t.width, src.y / t.height, src.width / t.width, src.height / t.height } };
    shape(dst, tint, &s);
}

void gfx_line(float x1, float y1, float x2, float y2, float thick, Color c)
{
    DrawLineEx((Vector2){ x1, y1 }, (Vector2){ x2, y2 }, thick, gfx_fade(c, gfx_alpha));
}

void gfx_fill(Rectangle r, Color c)
{
    DrawRectangleRec(r, gfx_fade(c, gfx_alpha));
}

/* ---------------------------------------------------------------- fonts */

typedef struct {
    int weight, px, ncp; // ncp: size of its glyph set when the atlas was built
    Font font;
} FontEntry;

// Codepoints to put in the atlases. Both sets grow when text needs something
// else that Inter has; large sizes start with ASCII only to stay small.
#define MAX_GLYPHS 3000
typedef struct {
    int cp[MAX_GLYPHS];
    int n;
} GlyphSet;

static FontEntry fonts[64];
static int nfonts;
static GlyphSet text_set, large_set;

static void add_range(int a, int b)
{
    for (int c = a; c <= b && text_set.n < MAX_GLYPHS; c++) text_set.cp[text_set.n++] = c;
}

static const char *font_files[FW_COUNT] = {
    "Inter-Regular.otf", "Inter-Medium.otf", "Inter-SemiBold.otf", "Inter-Bold.otf",
    "InterDisplay-SemiBold.otf", "InterDisplay-Light.otf",
};

// UI sizes are line heights; drawing slightly larger matches desktop text sizes.
#define TEXT_SCALE 1.1f

static stbtt_fontinfo metrics[FW_COUNT];
static unsigned char *metrics_data[FW_COUNT];

static bool is_large(int px) { return px > 48; }

// A glyph the atlas lacks: queue it, and note that this frame needs drawing again.
static void want_glyph(const FontEntry *f, int cp)
{
    GlyphSet *set = is_large(f->px) ? &large_set : &text_set;
    int at = 0;
    while (at < set->n && set->cp[at] != cp) at++;
    if (at == set->n) {
        if (at >= MAX_GLYPHS || !stbtt_FindGlyphIndex(&metrics[f->weight], cp)) return;
        set->cp[set->n++] = cp;
        atlas_stale = true;
    }
    if (at >= f->ncp) atlas_missed = true;
}

bool gfx_frame_incomplete(void) { return atlas_missed; }

static const FontEntry *font_for(FontWeight w, float size)
{
    int px = (int)lroundf(size * TEXT_SCALE * surf_scale);
    for (int i = 0; i < nfonts; i++)
        if (fonts[i].weight == (int)w && fonts[i].px == px) return &fonts[i];
    if (nfonts >= 64) return &fonts[0];
    char path[900];
    snprintf(path, sizeof path, "%s/fonts/%s", asset_dir(), font_files[w]);
    if (!metrics_data[w]) {
        int len = 0;
        metrics_data[w] = LoadFileData(path, &len);
        if (metrics_data[w]) stbtt_InitFont(&metrics[w], metrics_data[w], 0);
    }
    GlyphSet *set = is_large(px) ? &large_set : &text_set;
    Font f = LoadFontEx(path, px, set->cp, set->n);
    SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
    fonts[nfonts] = (FontEntry){ w, px, set->n, f };
    return &fonts[nfonts++];
}

static void drop_fonts(void)
{
    for (int i = 0; i < nfonts; i++) UnloadFont(fonts[i].font);
    nfonts = 0;
    atlas_stale = false;
}

static float snap(float v) { return roundf(v * surf_scale) / surf_scale; }

// raylib rounds advances down to whole pixels, which crowds small text, so
// lay out each glyph with the font's exact advance instead.
static float text_run(FontWeight w, float size, float x, float y, Color c, const char *s, bool draw)
{
    const FontEntry *f = font_for(w, size);
    if (!f->font.glyphs || !metrics_data[w]) return 0;
    float unit = stbtt_ScaleForPixelHeight(&metrics[w], size * TEXT_SCALE);
    float cell = (float)f->px / surf_scale, pen = 0;
    float top = y - (cell - size) / 2;
    Color tint = gfx_fade(c, gfx_alpha);
    for (const char *p = s; *p;) {
        int n = 0;
        int cp = GetCodepointNext(p, &n);
        p += n > 0 ? n : 1;
        if (cp == '\n') continue;
        bool tab = cp == '\t';
        int shown = tab ? ' ' : f->font.glyphs[GetGlyphIndex(f->font, cp)].value;
        if (!tab && shown != cp && cp > 32) want_glyph(f, cp);
        if (draw && shown != ' ') DrawTextCodepoint(f->font, shown, (Vector2){ snap(x + pen), snap(top) }, cell, tint);
        int adv = 0;
        stbtt_GetCodepointHMetrics(&metrics[w], shown, &adv, NULL);
        pen += adv * unit * (tab ? 4 : 1);
    }
    return pen;
}

float gfx_text(FontWeight w, float size, float x, float y, Color c, const char *s)
{
    if (!s || !*s) return 0;
    return text_run(w, size, x, y, c, s, c.a != 0); // BLANK = measure
}

float gfx_text_w(FontWeight w, float size, const char *s)
{
    if (!s || !*s) return 0;
    return text_run(w, size, 0, 0, BLANK, s, false);
}

// Copy s into out, shortening with an ellipsis so it fits in maxw.
static void ellipsize(FontWeight w, float size, const char *s, float maxw, char *out, size_t n)
{
    str_copy(out, n, s);
    if (gfx_text_w(w, size, out) <= maxw) return;
    int len = (int)strlen(out);
    int lo = 0, hi = len;
    char tmp[1024];
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        int cut = mid;
        while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;
        snprintf(tmp, sizeof tmp, "%.*s…", cut, s);
        if (gfx_text_w(w, size, tmp) <= maxw) lo = mid;
        else hi = mid - 1;
    }
    while (lo > 0 && ((unsigned char)s[lo] & 0xC0) == 0x80) lo--;
    while (lo > 0 && s[lo - 1] == ' ') lo--;
    snprintf(out, n, "%.*s…", lo, s);
}

void gfx_text_fit(FontWeight w, float size, float x, float y, float maxw, Color c, const char *s)
{
    char buf[1024];
    ellipsize(w, size, s, maxw, buf, sizeof buf);
    gfx_text(w, size, x, y, c, buf);
}

void gfx_text_center(FontWeight w, float size, Rectangle r, Color c, const char *s)
{
    char buf[1024];
    ellipsize(w, size, s, r.width, buf, sizeof buf);
    float tw = gfx_text_w(w, size, buf);
    gfx_text(w, size, r.x + (r.width - tw) / 2, r.y + (r.height - size) / 2, c, buf);
}

void gfx_text_right(FontWeight w, float size, float right, float y, Color c, const char *s)
{
    gfx_text(w, size, right - gfx_text_w(w, size, s), y, c, s);
}

int gfx_break_name(FontWeight w, float size, const char *s, float maxw, char *first, size_t n)
{
    str_copy(first, n, s);
    int fit = (int)strlen(first);
    if (gfx_text_w(w, size, first) <= maxw) return fit;
    while (fit > 1) {
        fit = utf8_prev(s, fit);
        snprintf(first, n, "%.*s", fit, s);
        if (gfx_text_w(w, size, first) <= maxw) break;
    }
    // Prefer a space, an extension's dot, '-' or '_', unless that leaves only a stub.
    for (int i = fit; i > 3 && i > fit / 3; i--) {
        bool space = s[i] == ' ';
        if (!space && s[i] != '.' && s[i - 1] != '-' && s[i - 1] != '_') continue;
        snprintf(first, n, "%.*s", i, s);
        return i + space;
    }
    return fit;
}

int gfx_text_wrap(FontWeight w, float size, float x, float y, float maxw, int maxlines, Color c, const char *s)
{
    int lines = 0;
    const char *p = s;
    while (*p && lines < maxlines) {
        // Greedy wrap on spaces; very long words are split.
        const char *end = p, *last_space = NULL;
        char tmp[1024];
        while (*end && *end != '\n') {
            const char *next = end + 1;
            while (((unsigned char)*next & 0xC0) == 0x80) next++;
            snprintf(tmp, sizeof tmp, "%.*s", (int)(next - p), p);
            if (gfx_text_w(w, size, tmp) > maxw && end > p) break;
            if (*end == ' ') last_space = end;
            end = next;
        }
        const char *stop = end;
        if (*end && *end != '\n' && last_space) stop = last_space;
        snprintf(tmp, sizeof tmp, "%.*s", (int)(stop - p), p);
        bool more = *stop && !(*stop == '\n' && !stop[1]);
        if (lines == maxlines - 1 && more) {
            char cut[1024];
            snprintf(cut, sizeof cut, "%s…", tmp);
            gfx_text_fit(w, size, x, y + lines * size * 1.4f, maxw, c, cut);
        } else
            gfx_text(w, size, x, y + lines * size * 1.4f, c, tmp);
        lines++;
        p = stop;
        while (*p == ' ') p++;
        if (*p == '\n') p++;
    }
    return lines;
}

/* ---------------------------------------------------------------- textures */

typedef struct {
    char *path;
    Texture2D tex;
} TexEntry;

static TexEntry *textures;
static int ntex, captex;

static bool is_pot(int v) { return v > 0 && (v & (v - 1)) == 0; }

// Fill RGB of fully transparent pixels from neighbours to avoid dark fringes.
static void bleed(Image *img, bool white)
{
    ImageFormat(img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    unsigned char *p = img->data;
    int w = img->width, h = img->height;
    if (white) {
        for (int i = 0; i < w * h; i++) p[i * 4] = p[i * 4 + 1] = p[i * 4 + 2] = 255;
        return;
    }
    for (int pass = 0; pass < 3; pass++)
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                unsigned char *d = p + (y * w + x) * 4;
                if (d[3]) continue;
                int r = 0, g = 0, b = 0, n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int xx = x + dx, yy = y + dy;
                        if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                        unsigned char *s = p + (yy * w + xx) * 4;
                        if (s[3] || (s[0] | s[1] | s[2])) r += s[0], g += s[1], b += s[2], n++;
                    }
                if (n) d[0] = r / n, d[1] = g / n, d[2] = b / n;
            }
}

// raylib has no WebP decoder, so WebP goes through libwebp and the rest through
// raylib. The animation decoder also reads still pictures; for an animation the
// first frame is returned.
Image gfx_load_image(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot || strcasecmp(dot, ".webp")) return LoadImage(path);

    Image img = { 0 };
    int size = 0, ms = 0;
    unsigned char *file = LoadFileData(path, &size);
    if (!file) return img;

    WebPData data = { file, (size_t)size };
    WebPAnimDecoderOptions opt;
    WebPAnimDecoder *dec = NULL;
    WebPAnimInfo info;
    uint8_t *frame = NULL;
    if (WebPAnimDecoderOptionsInit(&opt)) {
        opt.color_mode = MODE_RGBA;
        dec = WebPAnimDecoderNew(&data, &opt);
    }
    if (dec && WebPAnimDecoderGetInfo(dec, &info) && WebPAnimDecoderGetNext(dec, &frame, &ms)) {
        size_t bytes = (size_t)info.canvas_width * info.canvas_height * 4;
        img.data = MemAlloc(bytes); // owned by raylib from here on
        if (img.data) {
            memcpy(img.data, frame, bytes);
            img.width = info.canvas_width;
            img.height = info.canvas_height;
            img.mipmaps = 1;
            img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
        }
    }
    WebPAnimDecoderDelete(dec);
    UnloadFileData(file);
    return img;
}

static Texture2D load_texture(const char *path, bool white)
{
    for (int i = 0; i < ntex; i++)
        if (!strcmp(textures[i].path, path)) return textures[i].tex;
    Texture2D t = { 0 };
    if (file_exists(path)) {
        Image img = gfx_load_image(path);
        if (img.data) {
            bleed(&img, white);
            if (!(is_pot(img.width) && is_pot(img.height))) {
                int side = 1;
                while (side < img.width || side < img.height) side *= 2;
                if (side > 256) side = 256;
                ImageResize(&img, side, side);
            }
            t = LoadTextureFromImage(img);
            UnloadImage(img);
            GenTextureMipmaps(&t);
            SetTextureFilter(t, TEXTURE_FILTER_TRILINEAR);
            SetTextureWrap(t, TEXTURE_WRAP_CLAMP);
        }
    }
    if (ntex == captex) {
        captex = captex ? captex * 2 : 64;
        textures = realloc(textures, captex * sizeof *textures);
    }
    textures[ntex].path = strdup(path);
    textures[ntex++].tex = t;
    return t;
}

Texture2D gfx_texture_file(const char *path) { return load_texture(path, false); }

static void draw_icon(Texture2D t, float x, float y, float size, Color tint)
{
    if (!t.id) return;
    Rectangle src = { 0, 0, (float)t.width, (float)t.height };
    Rectangle dst = { snap(x), snap(y), size, size };
    DrawTexturePro(t, src, dst, (Vector2){ 0, 0 }, 0, gfx_fade(tint, gfx_alpha));
}

void gfx_glyph(const char *name, float x, float y, float size, Color tint)
{
    char path[900];
    snprintf(path, sizeof path, "%s/icons/webp/glyphs/%s.webp", asset_dir(), name);
    draw_icon(load_texture(path, true), x, y, size, tint);
}

static void appicon_path(const char *name, char *path, size_t n)
{
    snprintf(path, n, "%s/icons/webp/apps/%s.webp", asset_dir(), name);
}

bool gfx_has_appicon(const char *name)
{
    char path[900];
    appicon_path(name, path, sizeof path);
    return file_exists(path);
}

void gfx_appicon(const char *name, float x, float y, float size)
{
    char path[900];
    appicon_path(name, path, sizeof path);
    draw_icon(load_texture(path, false), x, y, size, WHITE);
}

void gfx_letter_icon(const char *label, float x, float y, float size)
{
    unsigned h = 2166136261u;
    for (const char *p = label; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
    static const unsigned pairs[][2] = {
        { 0x7C6CFF, 0x4B3FC6 }, { 0x2DC7B0, 0x14826F }, { 0xFF7A90, 0xC2415A },
        { 0x4C9BFF, 0x2660C8 }, { 0xF2A93B, 0xC0701C }, { 0x9B8AA8, 0x5E5070 },
    };
    const unsigned *c = pairs[h % 6];
    float pad = size * 0.06f;
    gfx_gradient((Rectangle){ x + pad, y + pad, size - 2 * pad, size - 2 * pad }, size * 0.26f,
                 gfx_rgb(c[0]), gfx_rgb(c[1]), true);
    char first[8] = "?";
    if (label && *label) {
        int n = utf8_next(label, 0);
        snprintf(first, sizeof first, "%.*s", n, label);
        if (first[0] >= 'a' && first[0] <= 'z') first[0] -= 32;
    }
    float fs = roundf(size * 0.46f);
    gfx_text_center(FW_SEMIBOLD, fs, (Rectangle){ x, y, size, size }, WHITE, first);
}

/* ---------------------------------------------------------------- clip */

Rectangle gfx_clip(void)
{
    return nclip ? clips[nclip - 1] : (Rectangle){ 0, 0, (float)surf_w, (float)surf_h };
}

static void apply_clip(void)
{
    rlDrawRenderBatchActive();
    if (!nclip) {
        rlDisableScissorTest();
        return;
    }
    Rectangle r = clips[nclip - 1];
    int s = surf_scale;
    rlEnableScissorTest();
    rlScissor((int)(r.x * s), (int)((surf_h - r.y - r.height) * s), (int)(r.width * s), (int)(r.height * s));
}

void gfx_push_clip(Rectangle r)
{
    Rectangle c = gfx_clip();
    float x0 = fmaxf(r.x, c.x), y0 = fmaxf(r.y, c.y);
    float x1 = fminf(r.x + r.width, c.x + c.width), y1 = fminf(r.y + r.height, c.y + c.height);
    if (nclip < 8) clips[nclip++] = (Rectangle){ x0, y0, fmaxf(0, x1 - x0), fmaxf(0, y1 - y0) };
    apply_clip();
}

void gfx_pop_clip(void)
{
    if (nclip) nclip--;
    apply_clip();
}

void gfx_init(void)
{
    add_range(32, 126);
    add_range(160, 383);      // Latin-1 and Latin Extended-A
    add_range(0x400, 0x45F);  // Cyrillic
    add_range(0x490, 0x491);
    add_range(0x2010, 0x2027);
    add_range(0x2030, 0x203A);
    add_range(0x20AC, 0x20AC);
    add_range(0x2116, 0x2116);
    add_range(0x2122, 0x2122);
    add_range(0x2190, 0x2193);
    add_range(0x2212, 0x2212);
    add_range(0x25CF, 0x25CF);
    add_range(0x391, 0x3C9);    // Greek
    add_range(0x20BD, 0x20BD);  // ruble
    add_range(0x221A, 0x221A);
    add_range(0x221E, 0x221E);
    add_range(0x2260, 0x2265);
    for (int c = 32; c <= 126; c++) large_set.cp[large_set.n++] = c;
    SetShapesTexture((Texture2D){ rlGetTextureIdDefault(), 1, 1, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 },
                     (Rectangle){ 0, 0, 1, 1 });
    load_shader();
}
