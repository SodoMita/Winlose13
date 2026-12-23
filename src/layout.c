#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLAY_IMPLEMENTATION
#include "icons.h"
#include "layout.h"

#define ARENA_SIZE (256 * 1024)

static _Alignas(16) unsigned char arena[ARENA_SIZE];
static size_t used;
static Ui *current;

/* ---------------------------------------------------------------- setup */

static void on_error(Clay_ErrorData e)
{
    fprintf(stderr, "layout: %.*s\n", (int)e.errorText.length, e.errorText.chars);
}

// Clay hands over unterminated slices; fontSize carries half pixels.
static Clay_Dimensions measure(Clay_StringSlice s, Clay_TextElementConfig *c, void *user)
{
    char buf[1024];
    size_t n = s.length < (int)sizeof buf - 1 ? (size_t)s.length : sizeof buf - 1;
    memcpy(buf, s.chars, n);
    buf[n] = 0;
    float size = c->fontSize / 2.0f;
    return (Clay_Dimensions){ gfx_text_w((FontWeight)c->fontId, size, buf), size };
}

static void init(void)
{
    static bool done;
    if (done) return;
    done = true;
    Clay_SetMaxElementCount(16384); // the Start menu lists every app
    size_t n = Clay_MinMemorySize();
    Clay_Initialize(Clay_CreateArenaWithCapacityAndMemory(n, malloc(n)), (Clay_Dimensions){ 1, 1 },
                    (Clay_ErrorHandler){ on_error, NULL });
    Clay_SetMeasureTextFunction(measure, NULL);
    // Keep elements scrolled far out of view: the keyboard navigates to them.
    Clay_SetCullingEnabled(false);
}

/* ---------------------------------------------------------------- frame */

void *lay_copy(const void *data, size_t n)
{
    size_t at = (used + 15) & ~(size_t)15;
    if (at + n > ARENA_SIZE) return NULL;
    used = at + n;
    if (data) memcpy(arena + at, data, n);
    return arena + at;
}

const char *lay_str(const char *s)
{
    if (!s) return "";
    char *p = lay_copy(s, strlen(s) + 1);
    return p ? p : "";
}

void lay_begin(Ui *u, float width, float height)
{
    init();
    current = u;
    used = 0;
    // Widths change when the font atlas gains glyphs, so nothing is cached
    // between frames (measuring is cheap).
    Clay_ResetMeasureTextCache();
    // Clay keeps a record for every scroll container it has seen and finds it
    // by the element's address, which the next frame reuses. A record left by
    // another view would then take this view's measurements (Start could not be
    // scrolled after a search). Scroll positions are kept by the callers.
    Clay_GetCurrentContext()->scrollContainerDatas.length = 0;
    Clay_SetLayoutDimensions((Clay_Dimensions){ width, height });
    Clay_BeginLayout();
}

Ui *lay_ui(void) { return current; }

// Clay shares out free space in floats. Snapping to 1/64 px keeps a result like
// 187.99999 from rounding the other way when it is drawn.
static float snap(float v) { return roundf(v * 64) / 64; }

static Rectangle rect_of(Clay_BoundingBox b)
{
    return (Rectangle){ snap(b.x), snap(b.y), snap(b.width), snap(b.height) };
}

Rectangle lay_rect(Clay_ElementId id) { return rect_of(Clay_GetElementData(id).boundingBox); }

static Color color_of(Clay_Color c)
{
    return (Color){ (unsigned char)c.r, (unsigned char)c.g, (unsigned char)c.b, (unsigned char)c.a };
}

static void paint_decor(Rectangle r, const Decor *d)
{
    if (d->shadow > 0)
        gfx_shadow(r, d->radius, d->shadow, d->shadow_dy, d->shadow_color.a ? d->shadow_color : T.shadow);
    if (d->glass > 0) gfx_glass(r, d->radius, d->glass);
    if (d->fill2.a)
        gfx_gradient(r, d->radius, d->fill, d->fill2, d->vertical);
    else if (d->border > 0)
        gfx_box(r, d->radius, d->fill, d->border, d->line);
    else if (d->fill.a) {
        if (d->radius > 0) gfx_rect(r, d->radius, d->fill);
        else gfx_fill(r, d->fill);
    }
    if (d->hit && current) ui_hit(current, r, d->hit, d->arg);
    if (d->text && d->hit && current) ui_text_area(current);
    if (d->paint) d->paint(r, d->data);
}

static bool visible(Rectangle r)
{
    Rectangle c = gfx_clip();
    return r.x < c.x + c.width && r.x + r.width > c.x && r.y < c.y + c.height && r.y + r.height > c.y;
}

void lay_end(void)
{
    Clay_RenderCommandArray cmds = Clay_EndLayout(0);
    int clips = 0;
    for (int i = 0; i < cmds.length; i++) {
        Clay_RenderCommand *c = Clay_RenderCommandArray_Get(&cmds, i);
        Rectangle r = rect_of(c->boundingBox);
        if (c->commandType == CLAY_RENDER_COMMAND_TYPE_CUSTOM) {
            const Decor *d = c->renderData.custom.customData;
            if (d && d->out) *d->out = r;
        }
        // Rows scrolled out of a list are neither painted nor clickable, but
        // the keyboard can still go to them.
        if (clips && c->commandType != CLAY_RENDER_COMMAND_TYPE_SCISSOR_START &&
            c->commandType != CLAY_RENDER_COMMAND_TYPE_SCISSOR_END && !visible(r)) {
            if (c->commandType == CLAY_RENDER_COMMAND_TYPE_CUSTOM) {
                const Decor *d = c->renderData.custom.customData;
                if (d && d->hit && current) ui_hit(current, r, d->hit, d->arg);
            }
            continue;
        }
        switch (c->commandType) {
        case CLAY_RENDER_COMMAND_TYPE_RECTANGLE:
            gfx_rect(r, c->renderData.rectangle.cornerRadius.topLeft,
                     color_of(c->renderData.rectangle.backgroundColor));
            break;
        case CLAY_RENDER_COMMAND_TYPE_BORDER: // uniform borders only
            gfx_box(r, c->renderData.border.cornerRadius.topLeft, BLANK, c->renderData.border.width.left,
                    color_of(c->renderData.border.color));
            break;
        case CLAY_RENDER_COMMAND_TYPE_TEXT: {
            const Clay_TextRenderData *t = &c->renderData.text;
            char buf[1024];
            size_t n = t->stringContents.length < (int)sizeof buf - 1 ? (size_t)t->stringContents.length
                                                                     : sizeof buf - 1;
            memcpy(buf, t->stringContents.chars, n);
            buf[n] = 0;
            gfx_text((FontWeight)t->fontId, t->fontSize / 2.0f, r.x, r.y, color_of(t->textColor), buf);
            break;
        }
        case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START:
            gfx_push_clip(r);
            clips++;
            break;
        case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END:
            gfx_pop_clip();
            clips--;
            break;
        case CLAY_RENDER_COMMAND_TYPE_CUSTOM:
            paint_decor(r, c->renderData.custom.customData);
            break;
        default: break;
        }
    }
    while (clips-- > 0) gfx_pop_clip();
    current = NULL;
}

void lay_compute(void)
{
    Clay_EndLayout(0);
    current = NULL;
}

/* ---------------------------------------------------------------- elements */

Clay_CustomElementConfig lay_decor(Decor d)
{
    return (Clay_CustomElementConfig){ .customData = lay_copy(&d, sizeof d) };
}

static Clay_String clay_str(const char *s)
{
    s = lay_str(s);
    return (Clay_String){ .length = (int32_t)strlen(s), .chars = s };
}

void lay_text(FontWeight w, float size, Color c, const char *s)
{
    CLAY_TEXT(clay_str(s), { .textColor = { c.r, c.g, c.b, c.a }, .fontId = (uint16_t)w,
                             .fontSize = (uint16_t)lroundf(size * 2), .wrapMode = CLAY_TEXT_WRAP_NONE });
}

typedef struct {
    FontWeight w;
    float size;
    Color c;
    int align; // 0 left, 1 centred, 2 right
    const char *s;
} Label;

static void paint_label(Rectangle r, const void *data)
{
    const Label *l = data;
    if (l->align == 1) {
        gfx_text_center(l->w, l->size, r, l->c, l->s);
        return;
    }
    float x = r.x;
    if (l->align == 2) x += fmaxf(0, r.width - gfx_text_w(l->w, l->size, l->s));
    gfx_text_fit(l->w, l->size, x, r.y, r.x + r.width - x + 0.01f, l->c, l->s);
}

static void label(FontWeight w, float size, Color c, int align, const char *s)
{
    Label l = { w, size, c, align, lay_str(s) };
    lay_paint(GROW, FIXED(size), paint_label, &l, sizeof l);
}

static void paint_text_right(Rectangle r, const void *data)
{
    const Label *l = data;
    gfx_text_right(l->w, l->size, r.x + r.width, r.y, l->c, l->s);
}

void lay_text_right(Clay_SizingAxis width, FontWeight w, float size, Color c, const char *s)
{
    Label l = { w, size, c, 0, lay_str(s) };
    lay_paint(width, FIXED(size), paint_text_right, &l, sizeof l);
}

void lay_label(FontWeight w, float size, Color c, const char *s) { label(w, size, c, 0, s); }
void lay_label_center(FontWeight w, float size, Color c, const char *s) { label(w, size, c, 1, s); }
void lay_label_right(FontWeight w, float size, Color c, const char *s) { label(w, size, c, 2, s); }

typedef struct {
    const char *name;
    Color c;
} Icon;

static void paint_glyph(Rectangle r, const void *data)
{
    const Icon *i = data;
    gfx_glyph(i->name, r.x, r.y, r.width, i->c);
}

void lay_glyph(const char *name, float size, Color c)
{
    Icon i = { lay_str(name), c };
    lay_paint(FIXED(size), FIXED(size), paint_glyph, &i, sizeof i);
}

static void paint_appicon(Rectangle r, const void *data)
{
    const Icon *i = data;
    gfx_appicon(i->name, r.x, r.y, r.width);
}

void lay_appicon(const char *name, float size)
{
    Icon i = { lay_str(name), BLANK };
    lay_paint(FIXED(size), FIXED(size), paint_appicon, &i, sizeof i);
}

typedef struct {
    const App *app;
    const char *label;
} AppIcon;

static void paint_app(Rectangle r, const void *data)
{
    const AppIcon *a = data;
    apps_draw_icon(a->app, a->label, r.x, r.y, r.width);
}

void lay_app(const App *a, const char *label, float size)
{
    AppIcon i = { a, lay_str(label) };
    lay_paint(FIXED(size), FIXED(size), paint_app, &i, sizeof i);
}

typedef struct {
    const char *path;
    bool is_dir;
    float alpha;
} FileIcon;

static void paint_file(Rectangle r, const void *data)
{
    const FileIcon *f = data;
    float a = gfx_alpha;
    gfx_alpha *= f->alpha;
    icons_draw_file(f->path, f->is_dir, r.x, r.y, r.width);
    gfx_alpha = a;
}

void lay_file_alpha(const char *path, bool is_dir, float size, float alpha)
{
    FileIcon i = { lay_str(path), is_dir, alpha };
    lay_paint(FIXED(size), FIXED(size), paint_file, &i, sizeof i);
}

void lay_file(const char *path, bool is_dir, float size) { lay_file_alpha(path, is_dir, size, 1); }

void lay_space(Clay_SizingAxis w, Clay_SizingAxis h)
{
    CLAY_AUTO_ID({ .layout.sizing = { w, h } }) {}
}

void lay_line(void)
{
    CLAY_AUTO_ID({ .layout.sizing = { GROW, FIXED(1) }, .custom = lay_decor((Decor){ .fill = T.stroke }) }) {}
}

typedef struct {
    int id, arg;
    const char *label, *glyph;
    float glyph_size;
    bool on; // primary or enabled
    float value;
} Widget;

static void paint_button(Rectangle r, const void *data)
{
    const Widget *w = data;
    ui_button(current, r, w->id, w->arg, w->label, w->glyph, w->on);
}

static void paint_icon_button(Rectangle r, const void *data)
{
    const Widget *w = data;
    ui_icon_button(current, r, w->id, w->arg, w->glyph, w->glyph_size, w->on);
}

static void paint_slider(Rectangle r, const void *data)
{
    const Widget *w = data;
    ui_slider(current, r, w->id, w->arg, w->value, w->on);
}

void lay_button(float width, float height, int id, int arg, const char *label, const char *glyph, bool primary)
{
    Widget w = { .id = id, .arg = arg, .label = label ? lay_str(label) : NULL,
                 .glyph = glyph ? lay_str(glyph) : NULL, .on = primary };
    lay_paint(FIXED(width), FIXED(height), paint_button, &w, sizeof w);
}

void lay_icon_button(float width, float height, int id, int arg, const char *glyph, float glyph_size, bool enabled)
{
    Widget w = { .id = id, .arg = arg, .glyph = lay_str(glyph), .glyph_size = glyph_size, .on = enabled };
    lay_paint(FIXED(width), FIXED(height), paint_icon_button, &w, sizeof w);
}

void lay_slider(float width, float height, int id, int arg, float value, bool enabled, Rectangle *out)
{
    Widget w = { .id = id, .arg = arg, .value = value, .on = enabled };
    Decor d = { .paint = paint_slider, .data = lay_copy(&w, sizeof w), .out = out };
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(width), FIXED(height) }, .custom = lay_decor(d) }) {}
}

static void paint_switch(Rectangle r, const void *data)
{
    const Widget *w = data;
    ui_switch(current, r.x, r.y, w->id, w->arg, w->on);
}

void lay_switch(int id, int arg, bool on)
{
    Widget w = { .id = id, .arg = arg, .on = on };
    lay_paint(FIXED(40), FIXED(20), paint_switch, &w, sizeof w);
}

static void paint_field(Rectangle r, const void *data)
{
    const LayField *f = data;
    tf_draw(r, f->field, f->placeholder, f->focused, f->size, f->pad);
    if (f->glyph) gfx_glyph(f->glyph, r.x + f->glyph_x, r.y + (r.height - 14) / 2, 14, T.text2);
}

void lay_field(float width, float height, int id, LayField f)
{
    Decor d = { .hit = id, .text = true, .paint = paint_field, .data = lay_copy(&f, sizeof f) };
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(width), FIXED(height) }, .custom = lay_decor(d) }) {}
}

void lay_paint(Clay_SizingAxis w, Clay_SizingAxis h, void (*paint)(Rectangle, const void *), const void *data,
               size_t n)
{
    Decor d = { .paint = paint, .data = data ? lay_copy(data, n) : NULL };
    CLAY_AUTO_ID({ .layout.sizing = { w, h }, .custom = lay_decor(d) }) {}
}
