// Layout: Clay (https://github.com/nicbarker/clay) decides where things go,
// gfx paints them and ui.c hit-tests them. One layout per lay_begin/lay_end:
//
//     lay_begin(u, w->width, w->height);
//     CLAY_AUTO_ID({ .layout.padding = CLAY_PADDING_ALL(16) }) {
//         lay_text(FW_SEMIBOLD, 14, T.text, "Hello");
//     }
//     lay_end();
//
// Coordinates are logical pixels, like gfx. Padding is left, right, top, bottom.
#ifndef WINLOSE_LAYOUT_H
#define WINLOSE_LAYOUT_H

#include <stddef.h>

#include "apps.h"
#include "clay.h"
#include "ui.h"

#define FIXED(n) CLAY_SIZING_FIXED(n)
#define GROW CLAY_SIZING_GROW(0)
#define FIT CLAY_SIZING_FIT(0)
#define TTB CLAY_TOP_TO_BOTTOM
#define CENTER_X CLAY_ALIGN_X_CENTER
#define CENTER_Y CLAY_ALIGN_Y_CENTER

// Floating at a corner of the surface, such as ANCHOR(RIGHT_BOTTOM, -8, -6).
#define ANCHOR(point, dx, dy) \
    { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { (dx), (dy) }, \
      .attachPoints = { CLAY_ATTACH_POINT_##point, CLAY_ATTACH_POINT_##point } }
// Floating at an exact position on the surface.
#define AT(px, py) { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { (px), (py) } }

void lay_begin(Ui *u, float width, float height);
void lay_end(void);     // lay out, paint and register the click areas
void lay_compute(void); // lay out only; read sizes with lay_rect()
Rectangle lay_rect(Clay_ElementId id);
Ui *lay_ui(void);       // the Ui of the layout being painted

// Memory that lasts until the next lay_begin(), for strings and paint data.
void *lay_copy(const void *data, size_t n);
const char *lay_str(const char *s);

// What an element looks like and whether it reacts to the pointer. Painted in
// this order; unused fields stay zero.
typedef struct {
    float radius;
    float shadow, shadow_dy; // drop shadow: blur radius and vertical offset
    Color shadow_color;      // T.shadow when zero
    float glass;             // frosted wallpaper, opacity
    Color fill, fill2;       // with fill2: a gradient from fill to fill2
    bool vertical;
    float border;
    Color line;              // border colour
    int hit, arg;            // clickable when hit != 0
    bool text;               // the pointer turns into an I-beam over it
    void (*paint)(Rectangle r, const void *data);
    const void *data;
    Rectangle *out;          // receives the element's rectangle
} Decor;

Clay_CustomElementConfig lay_decor(Decor d);

/* ---- elements ---- */
// Text that takes exactly its own width.
void lay_text(FontWeight w, float size, Color c, const char *s);
// Text that fills the width it is given and ends in "…" when it does not fit.
void lay_label(FontWeight w, float size, Color c, const char *s);
void lay_label_center(FontWeight w, float size, Color c, const char *s);
void lay_label_right(FontWeight w, float size, Color c, const char *s);
// Right-aligned and never truncated: too long a text overflows to the left.
void lay_text_right(Clay_SizingAxis width, FontWeight w, float size, Color c, const char *s);
void lay_glyph(const char *name, float size, Color c);
void lay_appicon(const char *name, float size);
void lay_app(const App *a, const char *label, float size); // an installed app's icon
void lay_file(const char *path, bool is_dir, float size);      // a file's or folder's icon
void lay_file_alpha(const char *path, bool is_dir, float size, float alpha);
void lay_space(Clay_SizingAxis w, Clay_SizingAxis h);
void lay_line(void); // hairline across the parent
void lay_paint(Clay_SizingAxis w, Clay_SizingAxis h, void (*paint)(Rectangle, const void *), const void *data,
               size_t n);

/* ---- widgets (see ui.h) ---- */
void lay_button(float w, float h, int id, int arg, const char *label, const char *glyph, bool primary);
void lay_icon_button(float w, float h, int id, int arg, const char *glyph, float glyph_size, bool enabled);
void lay_slider(float w, float h, int id, int arg, float value, bool enabled, Rectangle *out);
void lay_switch(int id, int arg, bool on); // 40×20

typedef struct {
    TextField *field;          // not copied: it must outlive the frame
    const char *placeholder;
    bool focused;
    float size, pad;           // text size and left inset
    const char *glyph;         // optional 14px icon inside the field, at glyph_x
    float glyph_x;
} LayField;
void lay_field(float w, float h, int id, LayField f); // id 0: no hit, so no I-beam either

#endif
