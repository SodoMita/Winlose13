// Drawing toolkit on top of raylib: anti-aliased rounded rectangles, soft
// shadows, wallpaper-tinted "glass", text and icons. All coordinates are
// logical pixels; HiDPI scaling happens in the projection.
#ifndef WINLOSE_GFX_H
#define WINLOSE_GFX_H

#include <stdbool.h>
#include "raylib.h"

typedef enum { FW_REGULAR, FW_MEDIUM, FW_SEMIBOLD, FW_BOLD, FW_DISPLAY, FW_LIGHT, FW_COUNT } FontWeight;

typedef struct {
    bool dark;
    Color accent, accent_soft, on_accent;
    Color panel;            // glass tint; alpha = tint strength over blurred wallpaper
    Color card, card_hover, card_press;
    Color field;
    Color stroke, stroke_strong;
    Color text, text2, text3;
    Color window, sidebar;  // application backgrounds (Mica)
    Color layer;            // content areas on the Mica background
    Color subtle;           // hover and selection in lists
    Color memory;           // memory graphs, as in Task Manager
    Color shadow, danger, success, warning;
} Theme;

extern Theme T;
extern float gfx_alpha;     // global opacity multiplier (used for animations)

void gfx_init(void);
void theme_set(bool dark, Color accent);
void gfx_frame_begin(int width, int height, int scale);
void gfx_frame_end(void);
// For windows that draw their own frame: later drawing starts at (x, y) and
// sees a width x height canvas.
void gfx_set_offset(float x, float y, int width, int height);
// Rounds the corners of what was drawn inside r and adds a border and a shadow.
void gfx_window_frame(Rectangle r, float radius, Color border, Color shadow, float blur, float dy);
int gfx_scale(void);
void gfx_set_backdrop(Texture2D blurred, int screen_w, int screen_h);
void gfx_set_origin(float x, float y);   // position of the surface on screen
Vector2 gfx_offset(void);                 // where drawing coordinates start in the surface

Color gfx_fade(Color c, float a);
Color gfx_mix(Color a, Color b, float t);
Color gfx_rgb(unsigned hex);             // 0xRRGGBB
Color gfx_rgba(unsigned hex, int a);

void gfx_rect(Rectangle r, float radius, Color c);
void gfx_box(Rectangle r, float radius, Color fill, float border, Color border_color);
void gfx_gradient(Rectangle r, float radius, Color a, Color b, bool vertical);
void gfx_shadow(Rectangle r, float radius, float blur, float dy, Color c);
void gfx_glass(Rectangle r, float radius, float opacity);   // panel material
void gfx_circle(float cx, float cy, float radius, Color c);
void gfx_image(Texture2D t, Rectangle src, Rectangle dst, float radius, Color tint);
void gfx_line(float x1, float y1, float x2, float y2, float thick, Color c);
void gfx_seg(float x0, float y0, float x1, float y1, float width, Color c); // anti-aliased
void gfx_fill(Rectangle r, Color c);     // sharp rectangle

float gfx_text(FontWeight w, float size, float x, float y, Color c, const char *s);
float gfx_text_w(FontWeight w, float size, const char *s);
void gfx_text_fit(FontWeight w, float size, float x, float y, float maxw, Color c, const char *s);
void gfx_text_center(FontWeight w, float size, Rectangle r, Color c, const char *s);
// Splits a name for a two-line label: fills `first` and returns where line two starts.
int gfx_break_name(FontWeight w, float size, const char *s, float maxw, char *first, size_t n);
void gfx_text_right(FontWeight w, float size, float right, float y, Color c, const char *s);
int gfx_text_wrap(FontWeight w, float size, float x, float y, float maxw, int maxlines, Color c, const char *s);

Image gfx_load_image(const char *path);             // raylib formats plus WebP
void gfx_crop_cover(Image *img, int w, int h);       // to the aspect ratio of w x h
Texture2D gfx_texture_file(const char *path);       // cached; id 0 on failure
// Icons follow the icon theme and the user's choices; see icons.h, which
// implements these two.
void gfx_glyph(const char *name, float x, float y, float size, Color tint);
void gfx_appicon(const char *name, float x, float y, float size);
// The bundled symbols and art: the default theme, and what themes fall back to.
void gfx_symbol_builtin(const char *name, float x, float y, float size, Color tint);
void gfx_art_builtin(const char *name, float x, float y, float size);
bool gfx_has_art(const char *name);
void gfx_letter_icon(const char *label, float x, float y, float size);

void gfx_set_hard_edges(bool on);       // X11 no-compositor: avoid semi-transparent fringes
void gfx_push_clip(Rectangle r);
void gfx_pop_clip(void);
Rectangle gfx_clip(void);    // current clip (whole surface when none)

#endif
