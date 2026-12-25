#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <webp/demux.h>

#include "font.h"
#include "gfx.h"
#include "unicode.h"
#include "rlgl.h"
#include "util.h"

Theme T;
float gfx_alpha = 1.0f;

static bool hard_edges;

static int surf_w, surf_h, surf_scale = 1;
static float origin_x, origin_y;
static float off_x, off_y; // where drawing starts inside the surface
static int fb_h;          // the surface's height
static bool pushed;       // a translation is on the matrix stack
static Texture2D backdrop;
static int screen_w = 1, screen_h = 1;

static Rectangle clips[8];
static int nclip;

/* ---------------------------------------------------------------- shader */

static Shader sdf;
static int u_size, u_pad, u_radius, u_border, u_bcolor, u_soft, u_mode, u_color2, u_uv, u_aa, u_hard;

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

// Modes: 0 fill, 1 shadow, 2 glass (blurred wallpaper), 3 image, 4 gradient,
// 5 line segment from uUV.xy to uUV.zw, uBorder wide.
static const char *FS_BODY =
    "uniform sampler2D texture0;\n"
    "uniform vec2 uSize; uniform vec2 uPad; uniform float uRadius; uniform float uBorder;\n"
    "uniform vec4 uBorderColor; uniform float uSoft; uniform float uMode; uniform vec4 uColor2;\n"
    "uniform vec4 uUV; uniform float uAA; uniform float uHard;\n"
    "float roundBox(vec2 p, vec2 b, float r) {\n"
    "    vec2 q = abs(p) - b + vec2(r);\n"
    "    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0))) - r;\n"
    "}\n"
    "float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }\n"
    "void main() {\n"
    "    vec2 local = fragTexCoord - uPad;\n"
    "    if (uMode > 4.5) {\n"
    "        vec2 a = uUV.xy, ab = uUV.zw - uUV.xy, ap = local - a;\n"
    "        float t = clamp(dot(ap, ab) / max(dot(ab, ab), 0.0001), 0.0, 1.0);\n"
    "        float cov = clamp(0.5 - (length(ap - ab * t) - uBorder * 0.5) / uAA, 0.0, 1.0);\n"
    "        OUT = vec4(fragColor.rgb, fragColor.a * cov);\n"
    "        return;\n"
    "    }\n"
    "    float d = roundBox(local - uSize * 0.5, uSize * 0.5, uRadius);\n"
    "    if (uMode > 0.5 && uMode < 1.5) {\n"
    "        float a = 1.0 - smoothstep(-uSoft, uSoft, d);\n"
    "        OUT = vec4(fragColor.rgb, fragColor.a * a * a);\n"
    "        return;\n"
    "    }\n"
    "    float cov = clamp(0.5 - d / uAA, 0.0, 1.0);\n"
    "    if (uHard > 0.5) cov = cov > 0.5 ? 1.0 : 0.0;\n"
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
    u_hard = GetShaderLocation(sdf, "uHard");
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

// The shade of the accent that Windows 11 uses in each mode: a darker one on
// light backgrounds, a much lighter one on dark ones.
static Color accent_shade(bool dark, Color c)
{
    if (c.r == 0 && c.g == 0x78 && c.b == 0xD4) // Windows' default blue, its exact shades
        return dark ? gfx_rgb(0x4CC2FF) : gfx_rgb(0x0067C0);
    Vector3 hsv = ColorToHSV(c);
    if (dark) return ColorFromHSV(hsv.x, hsv.y * 0.6f, fminf(1.0f, hsv.z * 1.2f));
    return ColorFromHSV(hsv.x, hsv.y, hsv.z * 0.9f);
}

// Colors after Windows 11 (WinUI): Mica windows, acrylic flyouts, one accent.
void theme_set(bool dark, Color accent)
{
    T.dark = dark;
    T.accent = accent_shade(dark, accent);
    T.accent_soft = gfx_fade(T.accent, dark ? 0.24f : 0.14f);
    float lum = (0.299f * T.accent.r + 0.587f * T.accent.g + 0.114f * T.accent.b) / 255.0f;
    T.on_accent = lum > 0.6f ? gfx_rgb(0x000000) : WHITE;
    T.danger = gfx_rgb(0xC42B1C);
    T.success = gfx_rgb(dark ? 0x6CCB5F : 0x0F7B0F);
    T.warning = gfx_rgb(dark ? 0xFCE100 : 0x9D5D00);
    if (dark) {
        T.panel = gfx_rgba(0x202020, 218);
        T.card = gfx_rgba(0xffffff, 14);
        T.card_hover = gfx_rgba(0xffffff, 24);
        T.card_press = gfx_rgba(0xffffff, 9);
        T.field = gfx_rgba(0xffffff, 16);
        T.stroke = gfx_rgba(0xffffff, 18);
        T.stroke_strong = gfx_rgba(0xffffff, 40);
        T.text = gfx_rgb(0xFFFFFF);
        T.text2 = gfx_rgb(0xC8C8C8);
        T.text3 = gfx_rgb(0x969696);
        T.window = gfx_rgb(0x202020);
        T.subtle = gfx_rgba(0xffffff, 15);
        T.memory = gfx_rgb(0xB565D0);
        T.sidebar = gfx_rgb(0x202020);
        T.layer = gfx_rgb(0x272727);
        T.shadow = gfx_rgba(0x000000, 120);
    } else {
        T.panel = gfx_rgba(0xF3F3F3, 214);
        T.card = gfx_rgba(0xffffff, 180);
        T.card_hover = gfx_rgba(0xffffff, 240);
        T.card_press = gfx_rgba(0xffffff, 120);
        T.field = gfx_rgba(0xffffff, 235);
        T.stroke = gfx_rgba(0x000000, 18);
        T.stroke_strong = gfx_rgba(0x000000, 38);
        T.text = gfx_rgb(0x1A1A1A);
        T.text2 = gfx_rgb(0x5D5D5D);
        T.text3 = gfx_rgb(0x8A8A8A);
        T.window = gfx_rgb(0xF3F3F3);
        T.subtle = gfx_rgba(0x000000, 10);
        T.memory = gfx_rgb(0x8B12AE);
        T.sidebar = gfx_rgb(0xF3F3F3);
        T.layer = gfx_rgb(0xFFFFFF);
        T.shadow = gfx_rgba(0x000000, 56);
    }
}

/* ---------------------------------------------------------------- frame */

void gfx_frame_begin(int width, int height, int scale)
{
    surf_w = width;
    surf_h = fb_h = height;
    surf_scale = scale;
    off_x = off_y = 0;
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

static void set_translation(float x, float y)
{
    rlDrawRenderBatchActive();
    if (pushed) rlPopMatrix();
    pushed = x || y;
    if (pushed) {
        rlPushMatrix();
        rlTranslatef(x, y, 0);
    }
    off_x = x;
    off_y = y;
}

void gfx_set_offset(float x, float y, int width, int height)
{
    set_translation(x, y);
    surf_w = width;
    surf_h = height;
    nclip = 0;
    rlDisableScissorTest();
}

void gfx_frame_end(void)
{
    set_translation(0, 0);
    rlDisableScissorTest();
}

void gfx_window_frame(Rectangle r, float radius, Color border, Color shadow, float blur, float dy)
{
    // Erase what lies outside the rounded corners (destination times coverage)...
    rlDrawRenderBatchActive();
    rlSetBlendFactorsSeparate(RL_ZERO, RL_SRC_ALPHA, RL_ZERO, RL_SRC_ALPHA, RL_FUNC_ADD, RL_FUNC_ADD);
    rlSetBlendMode(RL_BLEND_CUSTOM_SEPARATE);
    gfx_rect(r, radius, WHITE);
    rlDrawRenderBatchActive();
    // ...then put the shadow underneath, where nothing is yet.
    if (shadow.a > 0 && blur > 0) {
        rlSetBlendFactorsSeparate(RL_ONE_MINUS_DST_ALPHA, RL_ONE, RL_ONE_MINUS_DST_ALPHA, RL_ONE, RL_FUNC_ADD,
                                  RL_FUNC_ADD);
        rlSetBlendMode(RL_BLEND_CUSTOM_SEPARATE);
        gfx_shadow(r, radius, blur, dy, shadow);
        rlDrawRenderBatchActive();
    }
    rlSetBlendFactorsSeparate(RL_SRC_ALPHA, RL_ONE_MINUS_SRC_ALPHA, RL_ONE, RL_ONE_MINUS_SRC_ALPHA, RL_FUNC_ADD,
                              RL_FUNC_ADD);
    rlSetBlendMode(RL_BLEND_CUSTOM_SEPARATE);
    gfx_box(r, radius, BLANK, 1, border);
}

int gfx_scale(void) { return surf_scale; }

void gfx_set_backdrop(Texture2D blurred, int sw, int sh)
{
    backdrop = blurred;
    screen_w = sw > 0 ? sw : 1;
    screen_h = sh > 0 ? sh : 1;
}

Vector2 gfx_offset(void) { return (Vector2){ off_x, off_y }; }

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
    float hard = hard_edges ? 1.0f : 0.0f;
    SetShaderValue(sdf, u_hard, &hard, SHADER_UNIFORM_FLOAT);
    Rectangle q = { r.x - s->pad, r.y - s->pad, r.width + 2 * s->pad, r.height + 2 * s->pad };
    quad(q, s->tex ? s->tex : rlGetTextureIdDefault(), gfx_fade(fill, gfx_alpha));
    EndShaderMode();
}

void gfx_set_hard_edges(bool on) { hard_edges = on; }

void gfx_rect(Rectangle r, float radius, Color c)
{
    if (c.a == 0 || r.width <= 0 || r.height <= 0) return;
    if (radius <= 0) { DrawRectangleRec(r, gfx_fade(c, gfx_alpha)); return; }
    Shape s = { .radius = radius, .pad = 1 };
    shape(r, c, &s);
}

void gfx_box(Rectangle r, float radius, Color fill, float border, Color border_color)
{
    if (r.width <= 0 || r.height <= 0) return;
    if (radius <= 0 && border <= 0) { if (fill.a) DrawRectangleRec(r, gfx_fade(fill, gfx_alpha)); return; }
    if (radius <= 0) {
        if (fill.a) DrawRectangleRec(r, gfx_fade(fill, gfx_alpha));
        if (border > 0 && border_color.a) {
            Color bc = gfx_fade(border_color, gfx_alpha);
            DrawRectangleRec((Rectangle){r.x, r.y, r.width, border}, bc);
            DrawRectangleRec((Rectangle){r.x, r.y + r.height - border, r.width, border}, bc);
            DrawRectangleRec((Rectangle){r.x, r.y + border, border, r.height - border * 2}, bc);
            DrawRectangleRec((Rectangle){r.x + r.width - border, r.y + border, border, r.height - border * 2}, bc);
        }
        return;
    }
    Shape s = { .radius = radius, .border = border, .border_color = border_color, .pad = 1 };
    shape(r, fill, &s);
}

void gfx_gradient(Rectangle r, float radius, Color a, Color b, bool vertical)
{
    Shape s = { .radius = radius, .mode = 4, .color2 = b, .pad = 1, .uv = { vertical ? 1.f : 0.f, 0, 0, 0 } };
    shape(r, a, &s);
}

void gfx_seg(float x0, float y0, float x1, float y1, float width, Color c)
{
    Rectangle r = { fminf(x0, x1), fminf(y0, y1), fmaxf(fabsf(x1 - x0), 1), fmaxf(fabsf(y1 - y0), 1) };
    Shape s = { .mode = 5, .border = width, .pad = width + 1,
                .uv = { x0 - r.x, y0 - r.y, x1 - r.x, y1 - r.y } };
    shape(r, c, &s);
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
        Color base = T.dark ? gfx_rgb(0x2C2C2C) : gfx_rgb(0xF3F3F3);
        shape(r, gfx_fade(base, opacity), &s);
    }
}

void gfx_circle(float cx, float cy, float radius, Color c)
{
    if (c.a == 0 || radius <= 0) return;
    Rectangle r = { cx - radius, cy - radius, radius * 2, radius * 2 };
    Shape s = { .radius = radius, .pad = 1 };
    shape(r, c, &s);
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
    if (c.a == 0) return;
    DrawRectangleRec(r, gfx_fade(c, gfx_alpha));
}

/* ---------------------------------------------------------------- text */

static float snap(float v) { return roundf(v * surf_scale) / surf_scale; }

float gfx_text(FontWeight w, float size, float x, float y, Color c, const char *s)
{
    if (!s || !*s) return 0;
    return font_run(w, size, x, y, gfx_fade(c, gfx_alpha), s, c.a != 0, surf_scale); // BLANK = measure
}

float gfx_text_w(FontWeight w, float size, const char *s)
{
    if (!s || !*s) return 0;
    return font_run(w, size, 0, 0, BLANK, s, false, surf_scale);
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
    int end = 0; // never cut a character in two
    for (int next; end < lo && (next = uc_next_grapheme(s, end)) <= lo;) end = next;
    lo = end;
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
        fit = uc_prev_grapheme(s, fit);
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
        // Greedy wrap at spaces and between Chinese characters; longer words are split.
        const char *end = p, *brk = NULL;
        unsigned before = 0;
        char tmp[1024];
        while (*end && *end != '\n') {
            const char *next = s + uc_next_grapheme(s, (int)(end - s)), *q = end;
            unsigned c = uc_decode(&q);
            if (end > p && (c == ' ' || uc_can_break(before, c))) brk = end;
            if (next - p >= (long)sizeof tmp) break;
            snprintf(tmp, sizeof tmp, "%.*s", (int)(next - p), p);
            if (gfx_text_w(w, size, tmp) > maxw && end > p) break;
            before = c;
            end = next;
        }
        const char *stop = end;
        if (*end && *end != '\n' && brk) stop = brk;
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

// Keeps the middle of an image. Whole pixels only: raylib's ImageCrop writes
// past its buffer when the rectangle is fractional.
void gfx_crop_cover(Image *img, int w, int h)
{
    int cw = img->width, ch = img->height;
    if ((long long)cw * h > (long long)ch * w) cw = (int)((long long)ch * w / h);
    else ch = (int)((long long)cw * h / w);
    cw = cw < 1 ? 1 : cw;
    ch = ch < 1 ? 1 : ch;
    ImageCrop(img, (Rectangle){ (float)((img->width - cw) / 2), (float)((img->height - ch) / 2), (float)cw, (float)ch });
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

// Segoe Fluent Icons codepoints of the glyphs in assets/icons/glyphs, which
// are drawn instead when that font is not installed.
static const struct {
    const char *name;
    unsigned cp;
} segoe_icons[] = {
    { "airplane", 0xE709 },    { "arrow-left", 0xE72B },  { "arrow-right", 0xE72A }, { "arrow-up", 0xE74A },
    { "backspace", 0xE94F },   { "battery", 0xE83F },     { "bell", 0xEA8F },        { "bell-off", 0xE7ED },
    { "bluetooth", 0xE702 },   { "brightness", 0xE706 },  { "check", 0xE73E },       { "chevron-down", 0xE70D },
    { "chevron-left", 0xE76B }, { "chevron-right", 0xE76C }, { "chevron-up", 0xE70E }, { "clock", 0xE917 },
    { "close", 0xE711 },       { "copy", 0xE8C8 },        { "cpu", 0xEEA1 },         { "cut", 0xE8C6 },
    { "document", 0xE8A5 },    { "download", 0xE896 },    { "drive", 0xEDA2 },       { "ethernet", 0xE839 },
    { "external", 0xE8A7 },    { "eye", 0xE7B3 },         { "eye-off", 0xED1A },     { "focus", 0xE708 },
    { "folder", 0xE8B7 },      { "gear", 0xE713 },        { "grid", 0xF0E2 },        { "home", 0xE80F },
    { "image", 0xEB9F },       { "info", 0xE946 },        { "list", 0xEA37 },        { "lock", 0xE72E },
    { "logout", 0xF3B1 },      { "maximize", 0xE922 },    { "minus", 0xE921 },       { "monitor", 0xE7F4 },
    { "moon", 0xE7A1 },        { "more", 0xE712 },        { "performance", 0xE9D9 }, { "process", 0xECAA },        { "music", 0xEC4F },       { "night", 0xF08C },
    { "palette", 0xE790 },     { "paste", 0xE77F },       { "pin", 0xE718 },         { "plus", 0xE710 },
    { "power", 0xE7E8 },       { "refresh", 0xE72C },     { "rename", 0xE8AC },      { "restart", 0xE777 },
    { "search", 0xE721 },      { "share", 0xE72D },       { "sleep", 0xE708 },       { "snap", 0xE90C },
    { "sort", 0xE8CB },        { "taskbar", 0xE952 },     { "taskview", 0xE7C4 },    { "terminal", 0xE756 },
    { "trash", 0xE74D },       { "unpin", 0xE77A },       { "video", 0xE714 },       { "view", 0xE890 },
    { "volume", 0xE995 },      { "volume-low", 0xE993 },  { "volume-mute", 0xE74F }, { "widgets", 0xF246 },
    { "wifi", 0xE701 },        { "wifi-off", 0xF384 },    { "phone", 0xE8EA },       { "user", 0xE77B },
    { "globe", 0xE774 },       { "shield", 0xEA18 },      { "send", 0xE724 },        { "message", 0xE8BD },
};

static unsigned segoe_icon(const char *name)
{
    int level;
    if (sscanf(name, "battery-%d", &level) == 1) return level >= 10 ? 0xE83F : 0xE850 + (unsigned)level;
    if (sscanf(name, "charging-%d", &level) == 1) return level >= 10 ? 0xEA93 : level == 9 ? 0xE83E : 0xE85A + (unsigned)level;
    for (size_t i = 0; i < sizeof segoe_icons / sizeof *segoe_icons; i++)
        if (!strcmp(segoe_icons[i].name, name)) return segoe_icons[i].cp;
    return 0;
}

void gfx_symbol_builtin(const char *name, float x, float y, float size, Color tint)
{
    unsigned cp = segoe_icon(name);
    if (cp && font_icon(cp, x, y, size, gfx_fade(tint, gfx_alpha), surf_scale)) return;
    if (!strncmp(name, "battery-", 8) || !strncmp(name, "charging-", 9)) name = "battery"; // no levels in the SVGs
    char path[900];
    snprintf(path, sizeof path, "%s/icons/webp/glyphs/%s.webp", asset_dir(), name);
    draw_icon(load_texture(path, true), x, y, size, tint);
}

static void appicon_path(const char *name, char *path, size_t n)
{
    snprintf(path, n, "%s/icons/webp/apps/%s.webp", asset_dir(), name);
}

bool gfx_has_art(const char *name)
{
    char path[900];
    appicon_path(name, path, sizeof path);
    return file_exists(path);
}

void gfx_art_builtin(const char *name, float x, float y, float size)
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
        { 0x3A96DD, 0x0063B1 }, { 0x00B7C3, 0x038387 }, { 0xE74856, 0xA4262C },
        { 0x4C9BFF, 0x2660C8 }, { 0xF7A32B, 0xCA5010 }, { 0x6B88A8, 0x4A5A78 },
    };
    const unsigned *c = pairs[h % 6];
    float pad = size * 0.06f;
    gfx_gradient((Rectangle){ x + pad, y + pad, size - 2 * pad, size - 2 * pad }, size * 0.18f,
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
    rlScissor((int)((r.x + off_x) * s), (int)((fb_h - r.y - off_y - r.height) * s), (int)(r.width * s),
              (int)(r.height * s));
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
    SetShapesTexture((Texture2D){ rlGetTextureIdDefault(), 1, 1, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 },
                     (Rectangle){ 0, 0, 1, 1 });
    load_shader();
}
