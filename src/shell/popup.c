// One overlay surface shared by every flyout (Start, quick settings, ...).
// Context menus are drawn on top of whichever flyout is open.
#include <math.h>
#include <string.h>

#include "shell.h"

#define ID_MENU 2
#define MAX_MENU 16

static Win *surface;
static PopupKind current;
static Ui ui;
static double opened_at;

static struct {
    bool active;
    MenuItem items[MAX_MENU];
    char labels[MAX_MENU][96], hints[MAX_MENU][32];
    int n;
    float x, y;
    Rectangle r;
    MenuAction action;
    double opened;
} menu;

static void no_draw(Win *w, Ui *u, float t) {}
const PopupClass menu_popup = { .draw = no_draw };

static const PopupClass *class_of(PopupKind k)
{
    switch (k) {
    case POP_START:
    case POP_SEARCH: return &start_popup;
    case POP_QUICK: return &quick_popup;
    case POP_CENTER: return &center_popup;
    case POP_WIDGETS: return &widgets_popup;
    case POP_MENU: return &menu_popup;
    case POP_TASKVIEW: return &taskview_popup;
    case POP_SNAP: return &snap_popup;
    default: return NULL;
    }
}

PopupKind popup_kind(void) { return current; }

void popup_redraw(void) { win_redraw(surface); }

static float ease(double since, double duration)
{
    float t = (float)((now_s() - since) / duration);
    if (t >= 1) return 1;
    if (t < 0) t = 0;
    float u = 1 - t;
    return 1 - u * u * u;
}

static void popup_draw(Win *w)
{
    const PopupClass *c = class_of(current);
    if (!c) return;
    ui_reset(&ui);
    float t = ease(opened_at, 0.16);
    gfx_set_origin(0, 0);
    gfx_alpha = t;
    c->draw(w, &ui, t);
    gfx_alpha = 1;
    if (menu.active) {
        float mt = ease(menu.opened, 0.10);
        float mw = menu_width(menu.items, menu.n), mh = menu_height(menu.items, menu.n);
        float x = fminf(menu.x, w->width - mw - 6), y = fminf(menu.y, w->height - mh - 6);
        menu.r = (Rectangle){ roundf(fmaxf(6, x)), roundf(fmaxf(6, y) + (1 - mt) * 8), mw, mh };
        ui_hit(&ui, menu.r, ID_PANEL, 0);
        gfx_alpha = mt;
        menu_draw(&ui, menu.r, menu.items, menu.n, ID_MENU);
        gfx_alpha = 1;
        if (mt < 1) win_redraw(w);
    }
    if (t < 1) win_redraw(w);
}

static void menu_dismiss(void)
{
    if (!menu.active) return;
    menu.active = false;
    if (current == POP_MENU) popup_close();
    else popup_redraw();
}

static void menu_choose(int id)
{
    MenuAction a = menu.action;
    menu_dismiss();
    if (a) a(id);
}

static bool in_rect(float x, float y, Rectangle r)
{
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

static void popup_event(Win *w, const Event *e)
{
    const PopupClass *c = class_of(current);
    if (e->type == EV_CLOSE) {
        popup_close();
        return;
    }
    if (!c || e->type == EV_CONFIGURE) return;

    if (e->type == EV_KEY) {
        if (menu.active) {
            if (e->sym == XKB_KEY_Escape) menu_dismiss();
            return;
        }
        if (c->key && c->key(e)) popup_redraw();
        else if (e->sym == XKB_KEY_Escape) popup_close();
        return;
    }
    if (e->type == EV_SCROLL) {
        if (!menu.active && c->scroll) {
            c->scroll(e);
            popup_redraw();
        }
        return;
    }

    Hit h;
    UiResult r = ui_input(&ui, e, &h);
    if (menu.active) {
        if ((r == UI_PRESS || r == UI_CONTEXT) && !in_rect(e->x, e->y, menu.r)) {
            ui.pressing = false;
            menu_dismiss();
        } else if (r == UI_CLICK && h.id == ID_MENU)
            menu_choose(h.arg);
        else if (r != UI_NONE)
            popup_redraw();
        return;
    }
    switch (r) {
    case UI_PRESS:
        if (!h.id) {
            popup_close();
            return;
        }
        if (c->drag) c->drag(&h, e);
        popup_redraw();
        break;
    case UI_DRAG:
        if (c->drag) c->drag(&h, e);
        popup_redraw();
        break;
    case UI_CLICK:
        popup_redraw();
        if (c->click) c->click(&ui, &h, e);
        break;
    case UI_CONTEXT:
        if (c->context) c->context(&ui, &h, e);
        else if (!h.id) popup_close();
        break;
    case UI_CHANGED: popup_redraw(); break;
    default: break;
    }
}

static bool ensure_surface(void)
{
    if (surface) return true;
    LayerDesc d = {
        .ns = "winlose-popup",
        .layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        .anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                  ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
        .keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE,
    };
    surface = win_layer(&d);
    if (!surface) return false;
    surface->draw = popup_draw;
    surface->event = popup_event;
    return true;
}

void popup_open(PopupKind kind)
{
    if (kind == POP_NONE) {
        popup_close();
        return;
    }
    menu.active = false;
    if (!ensure_surface()) return;
    current = kind;
    memset(&ui, 0, sizeof ui);
    opened_at = now_s();
    start_set_search_mode(kind == POP_SEARCH);
    const PopupClass *c = class_of(kind);
    if (c->open) c->open();
    win_redraw(surface);
    taskbar_redraw();
}

void popup_toggle(PopupKind kind)
{
    if (current == kind) popup_close();
    else popup_open(kind);
}

void popup_close(void)
{
    if (current == POP_NONE && !surface) return;
    current = POP_NONE;
    menu.active = false;
    if (surface) win_destroy(surface);
    surface = NULL;
    taskbar_redraw();
}

void menu_show(float x, float y, const MenuItem *items, int n, MenuAction action)
{
    if (n > MAX_MENU) n = MAX_MENU;
    MenuItem copy[MAX_MENU];
    char labels[MAX_MENU][96] = { { 0 } }, hints[MAX_MENU][32] = { { 0 } };
    for (int i = 0; i < n; i++) { // the caller's strings may not outlive this call
        copy[i] = items[i];
        str_copy(labels[i], sizeof labels[i], items[i].label ? items[i].label : "");
        str_copy(hints[i], sizeof hints[i], items[i].hint ? items[i].hint : "");
    }
    if (current == POP_NONE) popup_open(POP_MENU);
    if (current == POP_NONE) return;
    memcpy(menu.labels, labels, sizeof labels);
    memcpy(menu.hints, hints, sizeof hints);
    for (int i = 0; i < n; i++) {
        menu.items[i] = copy[i];
        menu.items[i].label = menu.labels[i];
        menu.items[i].hint = copy[i].hint ? menu.hints[i] : NULL;
    }
    menu.n = n;
    menu.x = x;
    menu.y = y;
    menu.action = action;
    menu.active = true;
    menu.opened = now_s();
    popup_redraw();
}
