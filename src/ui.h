// Small retained-hit-region UI layer: views draw with gfx_* and register
// clickable rectangles; input events are resolved against them.
#ifndef WINLOSE_UI_H
#define WINLOSE_UI_H

#include <stdbool.h>
#include "gfx.h"
#include "wl.h"

typedef struct {
    Rectangle r;    // what the pointer reaches (clipped; empty when scrolled away)
    int id, arg;
    Rectangle full; // unclipped, for keyboard navigation
    bool text;      // a text field
} Hit;

typedef struct {
    Hit hits[1200];
    int nhit;
    int hover_id, hover_arg;
    int press_id, press_arg;
    Rectangle press_rect;
    bool pressing;
    float mx, my;
    bool ibeam; // the pointer is over a text field
} Ui;

typedef enum { UI_NONE, UI_CHANGED, UI_PRESS, UI_CLICK, UI_CONTEXT, UI_DRAG } UiResult;

void ui_reset(Ui *u);
void ui_hit(Ui *u, Rectangle r, int id, int arg);
void ui_text_area(Ui *u); // the hit just added takes typed text
bool ui_hot(const Ui *u, int id, int arg);
bool ui_held(const Ui *u, int id, int arg);
const Hit *ui_find(const Ui *u, float x, float y);
const Hit *ui_hit_of(const Ui *u, int id, int arg); // the area registered for id/arg, or NULL
UiResult ui_input(Ui *u, const Event *e, Hit *out);

// widgets
void ui_card(Ui *u, Rectangle r, int id, int arg, float radius);
void ui_button(Ui *u, Rectangle r, int id, int arg, const char *label, const char *glyph, bool primary);
void ui_icon_button(Ui *u, Rectangle r, int id, int arg, const char *glyph, float glyph_size, bool enabled);
void ui_switch(Ui *u, float x, float y, int id, int arg, bool on);
void ui_slider(Ui *u, Rectangle r, int id, int arg, float value, bool enabled);
float ui_slider_value(Rectangle r, float x);
void ui_scrollbar(Rectangle view, float content_h, float scroll);

// A scroll offset. The wheel and keys set a target that it eases to; a
// touchpad moves it directly, and it coasts on after the fingers lift.
typedef struct {
    float pos, target;
    float velocity;      // coasting, in px/s
    float pending;       // wheel impulse not yet applied (smoothed), in px/s
    double stepped;      // when pos last moved
    struct {             // recent finger moves, to tell how fast they were
        uint32_t time;
        float by;
    } finger[8];
    int fingers;
} Scroll;

void scroll_jump(Scroll *s, float pos);                // at once
void scroll_to(Scroll *s, float pos, float max);       // eased
void scroll_event(Scroll *s, const Event *e, float max); // the wheel or a touchpad
bool scroll_step(Scroll *s, float max);                // true while still moving

// Smooth scrolling for a view that keeps its own offset, which other code may
// also set (to show a selection, say): such a change stops the motion.
typedef struct {
    Scroll s;
    float seen; // the offset this last left
} Smooth;
void smooth_event(Smooth *m, float *offset, const Event *e, float max);
bool smooth_step(Smooth *m, float *offset, float max); // true while still moving

typedef struct {
    char text[1024];
    int cursor;
    bool select_all;
    int sel_len; // bytes selected from the start, as when renaming "name.txt"
} TextField;

void tf_set(TextField *f, const char *s);
bool tf_key(TextField *f, const Event *e);   // true if the key was used
void tf_draw(Rectangle r, TextField *f, const char *placeholder, bool focused, float size, float pad_left);
// f's text with what the input method is composing at the cursor (replacing a
// selection), else f->text. [*from, *to) is the composed part.
const char *tf_composed(const TextField *f, char *buf, size_t n, int *caret, int *from, int *to);

// What a field shows and where its caret falls: the text (in buf), the caret's
// offset in it, the composed part, and how far to scroll to keep the caret in
// a line `maxw` wide.
typedef struct {
    const char *text;
    float caret, scroll;
    int cursor, from, to;
} TfShown;
void tf_shown(const TextField *f, char *buf, size_t n, float size, float maxw, TfShown *out);
void tf_underline(float x, float y, float size, const char *text, int from, int to); // the composed part

typedef struct {
    const char *label, *glyph, *hint;
    int id;
    char key; // accelerator: this letter chooses the row
    bool separator, disabled, danger;
    void (*icon)(int id, float x, float y, float size); // instead of a glyph
} MenuItem;

float menu_height(const MenuItem *items, int n);
float menu_width(const MenuItem *items, int n);
// A button's width for its label: the text plus padding, at least `min`.
float ui_button_width(const char *label, float min);
void menu_draw(Ui *u, Rectangle r, const MenuItem *items, int n, int hit_id, float scroll);
// Arrows, Enter and accelerators in a menu drawn with menu_draw(), which
// highlights the row under u->hover_id/arg. Returns the chosen id, or 0.
int menu_key(Ui *u, const Event *e, const MenuItem *items, int n, int hit_id, bool *used);

#endif
