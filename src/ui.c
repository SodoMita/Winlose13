#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "layout.h"
#include "ime.h"
#include "ui.h"
#include "unicode.h"
#include "util.h"
#include "config.h"

void ui_reset(Ui *u) { u->nhit = 0; }

void ui_hit(Ui *u, Rectangle r, int id, int arg)
{
    if (u->nhit >= (int)(sizeof u->hits / sizeof u->hits[0])) return;
    Rectangle c = gfx_clip();
    float x0 = fmaxf(r.x, c.x), y0 = fmaxf(r.y, c.y);
    float x1 = fminf(r.x + r.width, c.x + c.width), y1 = fminf(r.y + r.height, c.y + c.height);
    Rectangle seen = x1 > x0 && y1 > y0 ? (Rectangle){ x0, y0, x1 - x0, y1 - y0 } : (Rectangle){ 0 };
    u->hits[u->nhit++] = (Hit){ seen, id, arg, r };
}

bool ui_hot(const Ui *u, int id, int arg) { return u->hover_id == id && u->hover_arg == arg; }
bool ui_held(const Ui *u, int id, int arg) { return u->pressing && u->press_id == id && u->press_arg == arg; }

const Hit *ui_find(const Ui *u, float x, float y)
{
    for (int i = u->nhit - 1; i >= 0; i--)
        if (CheckCollisionPointRec((Vector2){ x, y }, u->hits[i].r)) return &u->hits[i];
    return NULL;
}

const Hit *ui_hit_of(const Ui *u, int id, int arg)
{
    for (int i = u->nhit - 1; i >= 0; i--)
        if (u->hits[i].id == id && u->hits[i].arg == arg) return &u->hits[i];
    return NULL;
}

void ui_text_area(Ui *u)
{
    if (u->nhit) u->hits[u->nhit - 1].text = true;
}

UiResult ui_input(Ui *u, const Event *e, Hit *out)
{
    const Hit *h;
    if (out) *out = (Hit){ 0 };
    switch (e->type) {
    case EV_ENTER:
    case EV_MOTION: {
        u->mx = e->x;
        u->my = e->y;
        h = ui_find(u, e->x, e->y);
        if (h && h->text) wl_set_cursor("text");
        else if (u->ibeam) wl_set_cursor("default");
        u->ibeam = h && h->text;
        int id = h ? h->id : 0, arg = h ? h->arg : 0;
        bool changed = id != u->hover_id || arg != u->hover_arg;
        u->hover_id = id;
        u->hover_arg = arg;
        if (u->pressing && u->press_id) {
            if (out) *out = (Hit){ u->press_rect, u->press_id, u->press_arg };
            return UI_DRAG;
        }
        return changed ? UI_CHANGED : UI_NONE;
    }
    case EV_LEAVE:
        u->mx = u->my = -1000;
        u->ibeam = false;
        if (!u->hover_id) return UI_NONE;
        u->hover_id = u->hover_arg = 0;
        return UI_CHANGED;
    case EV_PRESS:
        u->mx = e->x;
        u->my = e->y;
        h = ui_find(u, e->x, e->y);
        if (e->button == MOUSE_BTN_RIGHT) {
            if (out && h) *out = *h;
            return UI_CONTEXT;
        }
        if (e->button != MOUSE_BTN_LEFT) return UI_NONE;
        u->pressing = true;
        u->press_id = h ? h->id : 0;
        u->press_arg = h ? h->arg : 0;
        u->press_rect = h ? h->r : (Rectangle){ 0 };
        if (out && h) *out = *h;
        return UI_PRESS;
    case EV_RELEASE: {
        if (e->button != MOUSE_BTN_LEFT || !u->pressing) return UI_NONE;
        u->pressing = false;
        h = ui_find(u, e->x, e->y);
        if (h && h->id == u->press_id && h->arg == u->press_arg) {
            if (out) *out = *h;
            return UI_CLICK;
        }
        return UI_CHANGED;
    }
    default:
        return UI_NONE;
    }
}

/* ---------------------------------------------------------------- widgets */

void ui_card(Ui *u, Rectangle r, int id, int arg, float radius)
{
    Color c = id && ui_held(u, id, arg) ? T.card_press : id && ui_hot(u, id, arg) ? T.card_hover : T.card;
    gfx_box(r, radius, c, 1, T.stroke);
    if (id) ui_hit(u, r, id, arg);
}

void ui_button(Ui *u, Rectangle r, int id, int arg, const char *label, const char *glyph, bool primary)
{
    bool hot = ui_hot(u, id, arg), held = ui_held(u, id, arg);
    Color fg = T.text;
    if (primary) {
        Color bg = held ? gfx_fade(T.accent, 0.8f) : hot ? gfx_mix(T.accent, WHITE, 0.1f) : T.accent;
        gfx_rect(r, 7, bg);
        fg = T.on_accent;
    } else
        gfx_box(r, 7, held ? T.card_press : hot ? T.card_hover : T.card, 1, T.stroke);
    float tw = label ? gfx_text_w(FW_MEDIUM, 13, label) : 0;
    float total = tw + (glyph ? 16 + (label ? 8 : 0) : 0);
    float x = r.x + (r.width - total) / 2;
    if (glyph) {
        gfx_glyph(glyph, x, r.y + (r.height - 16) / 2, 16, fg);
        x += 24;
    }
    if (label) gfx_text(FW_MEDIUM, 13, x, r.y + (r.height - 13) / 2, fg, label);
    ui_hit(u, r, id, arg);
}

void ui_icon_button(Ui *u, Rectangle r, int id, int arg, const char *glyph, float size, bool enabled)
{
    if (enabled && (ui_hot(u, id, arg) || ui_held(u, id, arg)))
        gfx_rect(r, 7, ui_held(u, id, arg) ? T.card_press : T.card_hover);
    gfx_glyph(glyph, r.x + (r.width - size) / 2, r.y + (r.height - size) / 2, size, enabled ? T.text : T.text3);
    if (enabled) ui_hit(u, r, id, arg);
}

void ui_switch(Ui *u, float x, float y, int id, int arg, bool on)
{
    Rectangle r = { x, y, 40, 20 };
    bool hot = ui_hot(u, id, arg);
    if (on)
        gfx_rect(r, 10, hot ? gfx_mix(T.accent, WHITE, 0.12f) : T.accent);
    else
        gfx_box(r, 10, hot ? T.card_hover : T.card, 1, T.text3);
    float k = hot ? 14 : 12;
    gfx_circle(on ? x + 30 : x + 10, y + 10, k / 2, on ? T.on_accent : T.text2);
    ui_hit(u, (Rectangle){ x - 4, y - 4, 48, 28 }, id, arg);
}

void ui_slider(Ui *u, Rectangle r, int id, int arg, float value, bool enabled)
{
    value = value < 0 ? 0 : value > 1 ? 1 : value;
    float cy = r.y + r.height / 2;
    gfx_rect((Rectangle){ r.x, cy - 2, r.width, 4 }, 2, T.stroke_strong);
    Color fill = enabled ? T.accent : T.text3;
    gfx_rect((Rectangle){ r.x, cy - 2, r.width * value, 4 }, 2, fill);
    float kx = r.x + 10 + (r.width - 20) * value;
    gfx_circle(kx, cy, 10, T.dark ? gfx_rgb(0x454545) : WHITE);
    gfx_circle(kx, cy, enabled && (ui_hot(u, id, arg) || ui_held(u, id, arg)) ? 7 : 5, fill);
    if (enabled) ui_hit(u, r, id, arg);
}

float ui_slider_value(Rectangle r, float x)
{
    float v = (x - r.x - 10) / (r.width - 20);
    if (v < 0.005f) v = 0;
    if (v > 0.995f) v = 1;
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    return v;
}

void ui_scrollbar(Rectangle view, float content_h, float scroll)
{
    if (content_h <= view.height + 1) return;
    float h = fmaxf(30, view.height * view.height / content_h);
    float y = view.y + (view.height - h) * (scroll / (content_h - view.height));
    gfx_rect((Rectangle){ view.x + view.width - 5, y, 3, h }, 1.5f, T.stroke_strong);
}

/* ---------------------------------------------------------------- scrolling */

#define WHEEL_PX 6.0f    // per wheel unit: 90px for a notch of 15 (smooth mode)
#define FINGER_PX 2.0f   // per touchpad unit
#define EASE_S 0.07f     // the time constant of ease-to-target
#define STOP_PX_S 30.0f  // velocity cutoff

static float within(float v, float max) { return v < 0 || max <= 0 ? 0 : v > max ? max : v; }

void scroll_jump(Scroll *s, float pos)
{
    s->pos = s->target = pos;
    s->velocity = 0;
    s->pending = 0;
    s->fingers = 0;
}

void scroll_to(Scroll *s, float pos, float max)
{
    s->velocity = 0;
    s->pending = 0;
    s->target = within(pos, max);
}

void scroll_event(Scroll *s, const Event *e, float max)
{
    if (e->source == SCROLL_FINGER || e->source == SCROLL_CONTINUOUS) {
        if (e->stop) { // the fingers lifted: coast at their last speed, unless they had rested
            float sum = 0;
            uint32_t first = e->time;
            for (int i = 0; i < 8 && i < s->fingers; i++) {
                int at = (s->fingers - 1 - i) % 8;
                if (e->time - s->finger[at].time > 100) break;
                sum += s->finger[at].by;
                first = s->finger[at].time;
            }
            s->velocity = e->source == SCROLL_FINGER && sum ? sum / ((e->time - first + 16) / 1000.0f) : 0;
            s->fingers = 0;
            return;
        }
        float by = e->scroll * FINGER_PX;
        s->finger[s->fingers % 8].time = e->time;
        s->finger[s->fingers % 8].by = by;
        s->fingers++;
        s->velocity = 0;
        s->pos = s->target = within(s->pos + by, max);
        return;
    }
    if (e->stop) return;
    if (strcmp(cfg.scroll_mode, "smooth") == 0) {
        if (s->velocity) s->target = s->pos;
        scroll_to(s, s->target + e->scroll * WHEEL_PX, max);
        return;
    }
    /* Wheel: physics inertia (impulse + coast) instead of a fixed ease target. */
    if (!s->velocity && !s->pending) s->target = s->pos;
    float impulse = e->scroll * cfg.scroll_force / cfg.scroll_weight;
    if (isfinite(impulse)) {
        if (cfg.scroll_smooth > 0)
            s->pending += impulse; /* applied gradually in scroll_step */
        else
            s->velocity += impulse;
    }
    s->target = s->pos;
}

bool scroll_step(Scroll *s, float max)
{
    double now = now_s();
    float dt = (float)(now - s->stepped);
    s->stepped = now;
    if (dt > 0.05f) dt = 1.0f / 60; // the first frame after a rest
    if (s->velocity || s->pending) {
        float drag = cfg.scroll_drag;
        if (s->pending) {
            float smooth = cfg.scroll_smooth;
            if (smooth <= 0.0f) { s->velocity += s->pending; s->pending = 0; }
            else {
                float k = 1.0f - expf(-dt / smooth);
                if (!isfinite(k)) k = 1.0f;
                float apply = s->pending * k;
                s->velocity += apply;
                s->pending -= apply;
                if (fabsf(s->pending) < STOP_PX_S * 0.25f) { s->velocity += s->pending; s->pending = 0; }
            }
        }
        if (!isfinite(s->velocity)) s->velocity = 0;
        if (!isfinite(s->pending)) s->pending = 0;
        float to = s->pos + s->velocity * dt;
        s->velocity *= expf(-dt * drag);
        if (!isfinite(s->velocity)) s->velocity = 0;
        if (to <= 0 || to >= max) { s->velocity = 0; s->pending = 0; }
        if (fabsf(s->velocity) < STOP_PX_S && !s->pending) s->velocity = 0;
        s->pos = s->target = within(to, max);
        if (!isfinite(s->pos)) { s->pos = s->target = 0; s->velocity = 0; s->pending = 0; }
        return s->velocity != 0 || s->pending != 0;
    }
    s->target = within(s->target, max);
    s->pos = within(s->pos, max);
    float left = s->target - s->pos;
    if (fabsf(left) < 0.75f) {
        s->pos = s->target;
        return false;
    }
    s->pos += left * (1 - expf(-dt / EASE_S));
    return true;
}

static void smooth_sync(Smooth *m, float offset)
{
    if (offset != m->seen) scroll_jump(&m->s, offset);
    m->seen = offset;
}

void smooth_event(Smooth *m, float *offset, const Event *e, float max)
{
    smooth_sync(m, *offset);
    scroll_event(&m->s, e, max);
    *offset = m->seen = m->s.pos;
}

bool smooth_step(Smooth *m, float *offset, float max)
{
    smooth_sync(m, *offset);
    if (!m->s.velocity && !m->s.pending && m->s.pos == m->s.target) return false; // at rest: `max` may be stale
    bool moving = scroll_step(&m->s, max);
    *offset = m->seen = m->s.pos;
    return moving;
}

/* ---------------------------------------------------------------- text field */

void tf_set(TextField *f, const char *s)
{
    str_copy(f->text, sizeof f->text, s);
    f->cursor = (int)strlen(f->text);
    f->select_all = false;
    f->sel_len = 0;
}

// Deletes the selected start of the text; false if nothing is selected there.
static bool tf_cut_sel(TextField *f)
{
    int len = (int)strlen(f->text);
    if (f->sel_len <= 0 || f->sel_len > len) return f->sel_len = 0, false;
    memmove(f->text, f->text + f->sel_len, len - f->sel_len + 1);
    f->cursor = f->sel_len = 0;
    return true;
}

static void tf_insert(TextField *f, const char *s)
{
    if (f->select_all) {
        f->text[0] = 0;
        f->cursor = 0;
        f->select_all = false;
    }
    tf_cut_sel(f);
    size_t len = strlen(f->text), add = strlen(s);
    if (len + add >= sizeof f->text) return;
    memmove(f->text + f->cursor + add, f->text + f->cursor, len - f->cursor + 1);
    memcpy(f->text + f->cursor, s, add);
    f->cursor += (int)add;
}

bool tf_key(TextField *f, const Event *e)
{
    int len = (int)strlen(f->text);
    if (f->cursor > len) f->cursor = len;
    if (e->mods & MOD_CTRL) {
        if (e->sym == XKB_KEY_a) {
            f->select_all = len > 0;
            f->sel_len = 0;
            return true;
        }
        if (e->sym == XKB_KEY_c && (f->select_all || f->sel_len)) {
            char part[sizeof f->text];
            snprintf(part, sizeof part, "%.*s", f->select_all ? len : f->sel_len, f->text);
            wl_copy(part);
            return true;
        }
        if (e->sym == XKB_KEY_v) {
            char *p = wl_paste();
            if (p) {
                p[strcspn(p, "\r\n")] = 0;
                tf_insert(f, p);
                free(p);
            }
            return true;
        }
        if (e->sym == XKB_KEY_BackSpace) {
            if (tf_cut_sel(f)) return true;
            int i = f->cursor;
            while (i > 0 && f->text[i - 1] == ' ') i--;
            while (i > 0 && f->text[i - 1] != ' ') i = utf8_prev(f->text, i);
            memmove(f->text + i, f->text + f->cursor, len - f->cursor + 1);
            f->cursor = i;
            f->select_all = false;
            return true;
        }
        return false;
    }
    switch (e->sym) {
    case XKB_KEY_BackSpace:
    case XKB_KEY_Delete:
        if (f->select_all) {
            tf_set(f, "");
            return true;
        }
        if (tf_cut_sel(f)) return true;
        if (e->sym == XKB_KEY_BackSpace && f->cursor > 0) {
            int p = uc_backspace(f->text, f->cursor);
            memmove(f->text + p, f->text + f->cursor, len - f->cursor + 1);
            f->cursor = p;
        } else if (e->sym == XKB_KEY_Delete && f->cursor < len) {
            int n = uc_next_grapheme(f->text, f->cursor);
            memmove(f->text + f->cursor, f->text + n, len - n + 1);
        }
        return true;
    case XKB_KEY_Left: // collapses a selected start to its beginning, Right to its end
        f->cursor = f->sel_len ? 0 : uc_prev_grapheme(f->text, f->cursor);
        f->sel_len = 0;
        f->select_all = false;
        return true;
    case XKB_KEY_Right:
        f->cursor = f->sel_len ? f->sel_len : uc_next_grapheme(f->text, f->cursor);
        f->sel_len = 0;
        f->select_all = false;
        return true;
    case XKB_KEY_Home:
        f->cursor = 0;
        f->select_all = false;
        f->sel_len = 0;
        return true;
    case XKB_KEY_End:
        f->cursor = len;
        f->select_all = false;
        f->sel_len = 0;
        return true;
    default:
        if (e->text[0]) {
            tf_insert(f, e->text);
            return true;
        }
        return false;
    }
}

const char *tf_composed(const TextField *f, char *buf, size_t n, int *caret, int *from, int *to)
{
    *caret = f->cursor;
    *from = *to = 0;
    if (!*ime_preedit()) return f->text;
    int len = (int)strlen(f->text); // typing replaces a selection, which starts the text
    int sel = f->select_all || f->sel_len > len ? len : f->sel_len;
    *from = sel ? 0 : f->cursor;
    *caret = ime_compose(f->text + sel, *from, buf, n, to);
    return buf;
}

void tf_shown(const TextField *f, char *buf, size_t n, float size, float maxw, TfShown *out)
{
    int cursor = f->cursor, from = 0, to = 0;
    out->text = tf_composed(f, buf, n, &cursor, &from, &to);
    out->cursor = cursor;
    out->from = from;
    out->to = to;
    char before[1600];
    snprintf(before, sizeof before, "%.*s", cursor, out->text);
    out->caret = gfx_text_w(FW_REGULAR, size, before);
    out->scroll = out->caret > maxw - 2 ? out->caret - maxw + 2 : 0;
}

void tf_underline(float x, float y, float size, const char *text, int from, int to)
{
    if (to <= from) return;
    char part[1600];
    snprintf(part, sizeof part, "%.*s", from, text);
    float x0 = x + gfx_text_w(FW_REGULAR, size, part);
    snprintf(part, sizeof part, "%.*s", to, text);
    gfx_fill((Rectangle){ x0, y + size + 1, x + gfx_text_w(FW_REGULAR, size, part) - x0, 1 }, T.text);
}

void tf_draw(Rectangle r, TextField *f, const char *placeholder, bool focused, float size, float pad)
{
    // Windows 11's text box: a stronger bottom edge, in the accent color when typing.
    gfx_box(r, 4, T.field, 1, T.stroke);
    gfx_fill((Rectangle){ r.x + 2, r.y + r.height - (focused ? 2 : 1), r.width - 4, focused ? 2 : 1 },
             focused ? T.accent : T.stroke_strong);
    float tx = r.x + pad, ty = r.y + (r.height - size) / 2, maxw = r.width - pad - 12;
    gfx_push_clip((Rectangle){ tx - 1, r.y, maxw + 2, r.height });
    char shown[1600];
    TfShown sh = { .text = f->text, .cursor = f->cursor };
    if (focused) tf_shown(f, shown, sizeof shown, size, maxw, &sh);
    const char *text = sh.text;
    int cursor = sh.cursor, from = sh.from, to = sh.to;
    bool composing = text != f->text;
    float caret = tx;
    if (!text[0]) {
        gfx_text(FW_REGULAR, size, tx + (focused ? 3 : 0), ty, T.text3, placeholder); // after the caret
        if (focused) gfx_fill((Rectangle){ tx, ty, 1, size + 1 }, T.text);
    } else {
        float cw = sh.caret;
        float off = sh.scroll;
        int len = (int)strlen(text);
        // highlighted from the start
        int sel = composing ? 0 : f->select_all || f->sel_len > len ? len : f->sel_len;
        char before[1600];
        snprintf(before, sizeof before, "%.*s", sel, text);
        float sw = sel ? gfx_text_w(FW_REGULAR, size, before) : 0;
        if (sel) {
            gfx_fill((Rectangle){ tx - off, ty - 2, sw, size + 4 }, T.accent);
            gfx_text(FW_REGULAR, size, tx - off, ty, T.on_accent, before);
        }
        gfx_text(FW_REGULAR, size, tx - off + sw, ty, T.text, text + sel);
        tf_underline(tx - off, ty, size, text, from, to);
        caret = tx - off + cw;
        if (focused && !sel) gfx_fill((Rectangle){ caret, ty, 1.2f, size + 1 }, T.text);
    }
    if (focused) ime_field(caret, ty, size + 1);
    gfx_pop_clip();
}

/* ---------------------------------------------------------------- menus */

#define MENU_ROW 32
#define MENU_SEP 9
#define MENU_PAD 5

float menu_height(const MenuItem *items, int n)
{
    float h = MENU_PAD * 2;
    for (int i = 0; i < n; i++) h += items[i].separator ? MENU_SEP : MENU_ROW;
    return h;
}

// A keyed item's label, and where its access key is in it. A translation
// without that letter gets it in parentheses, as in Chinese Windows.
static const char *key_label(const MenuItem *m, char *out, size_t n)
{
    str_copy(out, n, m->label);
    const char *at = strchr(out, tolower((unsigned char)m->key));
    if (!at) at = strchr(out, toupper((unsigned char)m->key));
    if (at) return at;
    size_t l = strlen(out);
    if (l + 5 > n) return NULL;
    snprintf(out + l, n - l, " (%c)", toupper((unsigned char)m->key));
    return out + l + 2;
}

float ui_button_width(const char *label, float min)
{
    return fmaxf(min, ceilf(gfx_text_w(FW_MEDIUM, 13, label)) + 24);
}

float menu_width(const MenuItem *items, int n)
{
    float w = 190;
    for (int i = 0; i < n; i++) {
        if (items[i].separator) continue;
        char keyed[256];
        if (items[i].key) key_label(&items[i], keyed, sizeof keyed);
        float iw = 56 + gfx_text_w(FW_REGULAR, 13, items[i].key ? keyed : items[i].label);
        if (items[i].hint) iw += 24 + gfx_text_w(FW_REGULAR, 12, items[i].hint);
        if (iw > w) w = iw;
    }
    return w > 400 ? 400 : w;
}

typedef struct {
    void (*icon)(int id, float x, float y, float size);
    int id;
} MenuIcon;

static void paint_menu_icon(Rectangle r, const void *data)
{
    const MenuIcon *i = data;
    i->icon(i->id, r.x, r.y, r.width);
}

// The label with its accelerator letter underlined, as in the Win+X menu.
static void paint_key_label(Rectangle r, const void *data)
{
    const MenuItem *m = data;
    Color fg = m->disabled ? T.text3 : m->danger ? T.danger : T.text;
    float x = r.x, y = r.y;
    char label[256];
    const char *at = key_label(m, label, sizeof label);
    gfx_text_fit(FW_REGULAR, 13, x, y, r.width, fg, label);
    if (!at) return;
    char before[256], one[2] = { *at, 0 };
    snprintf(before, sizeof before, "%.*s", (int)(at - label), label);
    float from = x + gfx_text_w(FW_REGULAR, 13, before);
    gfx_fill((Rectangle){ from, y + 14.5f, gfx_text_w(FW_REGULAR, 13, one), 1 }, fg);
}

static void menu_row(Ui *u, const MenuItem *m, float height, int hit_id)
{
    bool hot = !m->disabled && ui_hot(u, hit_id, m->id);
    Color fg = m->disabled ? T.text3 : m->danger ? T.danger : T.text;
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(height) }, .padding = { 0, m->hint ? 10 : 8, 0, 0 },
                               .childAlignment.y = CENTER_Y },
                   .custom = lay_decor((Decor){ .radius = 6, .fill = hot ? T.card_hover : BLANK,
                                                .hit = m->disabled ? 0 : hit_id, .arg = m->id }) }) {
        // A 36px column for the icon, so labels line up.
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(36), FIT }, .padding = { m->icon ? 8 : 9, 0, 0, 0 } } }) {
            if (m->icon) {
                MenuIcon icon = { m->icon, m->id };
                lay_paint(FIXED(18), FIXED(18), paint_menu_icon, &icon, sizeof icon);
            } else if (m->glyph)
                lay_glyph(m->glyph, 16, fg);
        }
        if (m->key) {
            MenuItem copy = *m;
            copy.label = lay_str(m->label);
            lay_paint(GROW, FIXED(13), paint_key_label, &copy, sizeof copy);
        } else
            lay_label(FW_REGULAR, 13, fg, m->label);
        if (m->hint) lay_text(FW_REGULAR, 12, T.text3, m->hint);
    }
}

static bool choosable(const MenuItem *m) { return !m->separator && !m->disabled; }

int menu_key(Ui *u, const Event *e, const MenuItem *items, int n, int hit_id, bool *used)
{
    *used = true;
    int at = -1;
    for (int i = 0; i < n; i++)
        if (choosable(&items[i]) && u->hover_id == hit_id && u->hover_arg == items[i].id) at = i;
    int step = 0, from = at;
    switch (e->sym) {
    case XKB_KEY_Down:
    case XKB_KEY_Tab: step = 1; break;
    case XKB_KEY_Up:
    case XKB_KEY_ISO_Left_Tab: step = -1; from = at < 0 ? n : at; break;
    case XKB_KEY_Home: step = 1; from = -1; break;
    case XKB_KEY_End: step = -1; from = n; break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space: return at >= 0 ? items[at].id : 0;
    default: {
        int c = e->text[0] ? tolower((unsigned char)e->text[0])
                : e->sym >= XKB_KEY_a && e->sym <= XKB_KEY_z ? (int)('a' + e->sym - XKB_KEY_a) : 0;
        for (int i = 0; c && i < n; i++)
            if (choosable(&items[i]) && items[i].key && tolower((unsigned char)items[i].key) == c) return items[i].id;
        *used = false;
        return 0;
    }
    }
    for (int k = 1; k <= n; k++) {
        int i = ((from + step * k) % n + n) % n;
        if (!choosable(&items[i])) continue;
        u->hover_id = hit_id;
        u->hover_arg = items[i].id;
        break;
    }
    return 0;
}

void menu_draw(Ui *u, Rectangle r, const MenuItem *items, int n, int hit_id, float scroll)
{
    float full_h = menu_height(items, n);
    bool scrolled = full_h > r.height + 1;

    lay_begin(u, r.x + r.width, r.y + r.height);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(r.width), FIXED(r.height) },
                               .padding = CLAY_PADDING_ALL(MENU_PAD) },
                   .floating = AT(r.x, r.y),
                   .custom = lay_decor((Decor){ .radius = 10, .shadow = 18, .shadow_dy = 6, .glass = 1 }) }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW } },
                       .clip = { .vertical = scrolled, .childOffset = { 0, -scroll } } }) {
            for (int i = 0; i < n; i++) {
                if (!items[i].separator) {
                    menu_row(u, &items[i], MENU_ROW, hit_id);
                    continue;
                }
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(MENU_SEP) },
                                           .padding = { MENU_PAD, MENU_PAD, MENU_SEP / 2, 0 } } }) {
                    lay_line();
                }
            }
        }
    }
    lay_end();
}
