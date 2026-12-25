// One overlay surface shared by every flyout (Start, quick settings, ...).
// Context menus are drawn on top of whichever flyout is open.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "shell.h"

#define ID_MENU 2
#define MAX_MENU 64

// Start menu lifecycle, as a small finite state machine:
//
//   CLOSED --Win down (X11)--> ARMED --Win tap--> HOLD --1.0s--> OPEN
//      ^                         |                  |             |
//      |                         +---- 1.0s ------->+             |
//      +--- explicit close / focus-out (outside HOLD) <------------+
//
// In HOLD, focus-out is ignored (and focus is reclaimed, rate-limited) so a
// stray focus change cannot dismiss Start right after the Win key opened it.
// A focus-out close records a short debounce so a Win press does not toggle it
// straight back off.
#define START_HOLD 1.0       // seconds of focus-loss immunity after a Win open
#define ARMED_TIMEOUT 1.0    // safety timeout if a Super press never produces a tap
#define RECLAIM_INTERVAL 0.12 // minimum seconds between win_focus() reclaims

typedef enum { S_CLOSED, S_ARMED, S_OPEN, S_HOLD } PopupState;
typedef enum { CAUSE_WIN, CAUSE_POINTER, CAUSE_COMMAND } OpenCause;
typedef enum { CLOSE_EXPLICIT, CLOSE_FOCUS_OUT } CloseReason;
static void set_state(PopupState s);

static Win *surface;
static PopupKind current;
static Ui ui;
static double opened_at;
static PopupState state = S_CLOSED;
static OpenCause cause = CAUSE_COMMAND;
static double state_entered;
static double reclaim_at = -1e9;
static bool has_focus;
static PopupKind recently_closed_kind = POP_NONE;
static double recently_closed_at = -1e9;
static unsigned generation; // bumped on close, to ignore stale event dispatch
static struct wl_output *surface_output;
static bool surface_keyless;
static bool surface_fs;
static Rectangle surface_rect; // in output-local coordinates
static bool keyless;

// Keyboard focus: the ring the arrow keys move, on one of the flyout's areas.
static struct {
    bool on;
    int id, arg;
} focus;

static struct {
    bool active;
    bool by_key;
    MenuItem items[MAX_MENU];
    char labels[MAX_MENU][160], hints[MAX_MENU][32];
    int n;
    float x, y;
    Rectangle r;
    float scroll, scroll_max;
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
    case POP_CALENDAR: return &calendar_popup;
    case POP_WIDGETS: return &widgets_popup;
    case POP_MENU: return &menu_popup;
    case POP_TASKVIEW: return &taskview_popup;
    case POP_SNAP: return &snap_popup;
    case POP_RUN: return &run_popup;
    case POP_CLIPBOARD: return &clipboard_popup;
    case POP_SECURITY: return &security_popup;
    case POP_ASSIST: return &assist_popup;
    default: return NULL;
    }
}

static bool fullscreen_kind(PopupKind k)
{
    return k == POP_TASKVIEW || k == POP_SECURITY || k == POP_ASSIST;
}

static void popup_output(ShellOutput *out)
{
    if (!shell_output_for(surface_output, out) && !shell_output_for(shell_active_output(), out))
        shell_output_primary(out);
}

PopupKind popup_kind(void) { return current; }

static bool trace_on = false;
static void trace_init(void)
{
    const char *v = getenv("WINLOSE_POPUP_TRACE");
    trace_on = v && v[0] && strcmp(v, "0");
}
static const char *state_name(void)
{
    switch (state) {
    case S_CLOSED: return "CLOSED";
    case S_ARMED: return "ARMED";
    case S_OPEN: return "OPEN";
    case S_HOLD: return "HOLD";
    }
    return "?";
}
static void fsm_trace(const char *event)
{
    if (!trace_on) return;
    fprintf(stderr, "popup: %-14s state=%-6s kind=%d cause=%d focus=%d hold=%.3f gen=%u\n",
            event, state_name(), current, cause, has_focus,
            state == S_HOLD ? state_entered + START_HOLD - now_s() : 0.0, generation);
}

void popup_redraw(void) { win_redraw(surface); }

void popup_focus_hide(void) { focus.on = false; }

void popup_focus_set(int id, int arg)
{
    focus.on = true;
    focus.id = id;
    focus.arg = arg;
}

bool popup_focus(int *id, int *arg)
{
    if (!focus.on) return false;
    if (id) *id = focus.id;
    if (arg) *arg = focus.arg;
    return true;
}

/* ---------------------------------------------------------------- keyboard */

// Areas the keyboard can reach: ids from 100 up (the panel, menus and the
// like have smaller ones).
static bool focusable(const Hit *h) { return h->id >= 100; }

static const Hit *focused(void) { return focus.on ? ui_hit_of(&ui, focus.id, focus.arg) : NULL; }

static Rectangle area(const Hit *h) { return h->full.width > 0 ? h->full : h->r; }

static void focus_on(const PopupClass *c, const Hit *h)
{
    focus.on = true;
    focus.id = h->id;
    focus.arg = h->arg;
    if (c->reveal) c->reveal(h);
}

static bool focus_first(const PopupClass *c)
{
    const Hit *best = NULL;
    for (int i = 0; i < ui.nhit; i++) {
        const Hit *h = &ui.hits[i];
        if (!focusable(h)) continue;
        if (!best) best = h;
        if (h->id == c->first_focus) {
            best = h;
            break;
        }
    }
    if (best) focus_on(c, best);
    return best != NULL;
}

static int group_of(const PopupClass *c, int id) { return c->group ? c->group(id) : id; }

static bool same_stop(const PopupClass *c, const Hit *a, const Hit *b)
{
    return !c->tab_each && group_of(c, a->id) == group_of(c, b->id);
}

// The nearest area in the direction of an arrow key.
static bool focus_move(const PopupClass *c, int dx, int dy)
{
    const Hit *from = focused();
    if (!from) return focus_first(c);
    Rectangle a = area(from);
    float acx = a.x + a.width / 2, acy = a.y + a.height / 2;
    bool from_outside = group_of(c, from->id) < 0;
    const Hit *best = NULL, *below = NULL, *fallback = NULL;
    float best_score = 1e30f, below_score = 1e30f, fallback_score = 1e30f, best_gap = 0, below_gap = 0;
    for (int i = 0; i < ui.nhit; i++) {
        const Hit *h = &ui.hits[i];
        if (!focusable(h) || (h->id == from->id && h->arg == from->arg)) continue;
        Rectangle b = area(h);
        float bcx = b.x + b.width / 2, bcy = b.y + b.height / 2;
        if ((dx ? (bcx - acx) * dx : (bcy - acy) * dy) <= 1) continue;
        float score, gap = 0, off = 0;
        if (dy) { // the next row, then the closest column
            gap = roundf(fmaxf(0, dy > 0 ? b.y - (a.y + a.height) : a.y - (b.y + b.height)));
            off = fmaxf(0, fmaxf(b.x - (a.x + a.width), a.x - (b.x + b.width)));
            score = gap * 1000 + off * 4 + fabsf(bcx - acx) * 0.1f;
        } else { // left and right stay in the row
            if (b.y >= a.y + a.height || b.y + b.height <= a.y) continue;
            score = fmaxf(0, dx > 0 ? b.x - (a.x + a.width) : a.x - (b.x + b.width)) + fabsf(bcy - acy) * 0.1f;
        }
        // Rows scrolled out of view still come before the footer below them,
        // and the footer goes up to what shows above it.
        bool outside = group_of(c, h->id) < 0;
        bool later = dy && ((!from_outside && outside && dy > 0) || (from_outside && !outside && h->r.height <= 0));
        if (later) {
            if (score < fallback_score) fallback_score = score, fallback = h;
            continue;
        }
        if (score < best_score) best_score = score, best = h, best_gap = gap;
        if (dy && off <= 0 && score < below_score) below_score = score, below = h, below_gap = gap;
    }
    // Straight down (or up) wins over a button off to the side just before it.
    if (below && below_gap <= best_gap + 80) best = below;
    if (!best) best = fallback;
    if (best) focus_on(c, best);
    else if (dy < 0 && c->field_above) focus.on = false; // back to the search box
    return true;
}

// Tab goes to the next group (a run of one), Shift+Tab to the previous one.
// With nothing focused yet, Shift+Tab starts from the end.
static bool focus_tab(const PopupClass *c, int dir)
{
    const Hit *from = focused();
    if (!from && dir > 0) return focus_first(c);
    int n = ui.nhit, at = from ? (int)(from - ui.hits) : n;
    for (int k = 1; k <= n; k++) {
        int i = ((at + dir * k) % n + n) % n;
        const Hit *h = &ui.hits[i];
        if (!focusable(h) || (from && same_stop(c, h, from))) continue;
        if (dir < 0) // to the first of the group
            for (int j = i - 1; j >= 0; j--) {
                if (!focusable(&ui.hits[j])) continue;
                if (!same_stop(c, &ui.hits[j], h)) break;
                h = &ui.hits[j];
            }
        focus_on(c, h);
        break;
    }
    return true;
}

// Enter on the focused area: a click in its middle (or a right click).
static bool focus_activate(const PopupClass *c, bool context)
{
    const Hit *h = focused();
    if (!h) return false;
    Hit hit = *h;
    if (hit.r.width <= 0) hit.r = hit.full;
    Event e = { .type = EV_RELEASE, .button = context ? MOUSE_BTN_RIGHT : MOUSE_BTN_LEFT, .clicks = 1,
                .x = hit.r.x + hit.r.width / 2, .y = hit.r.y + hit.r.height / 2 };
    if (context) {
        if (c->context) c->context(&ui, &hit, &e);
        popup_menu_by_key();
    } else if (c->click)
        c->click(&ui, &hit, &e);
    return true;
}

static bool nav_key(const PopupClass *c, const Event *e)
{
    bool shift = e->mods & MOD_SHIFT;
    switch (e->sym) {
    case XKB_KEY_Up: return focus_move(c, 0, -1);
    case XKB_KEY_Down: return focus_move(c, 0, 1);
    case XKB_KEY_Left: return focus_move(c, -1, 0);
    case XKB_KEY_Right: return focus_move(c, 1, 0);
    case XKB_KEY_Tab: return focus_tab(c, shift ? -1 : 1);
    case XKB_KEY_ISO_Left_Tab: return focus_tab(c, -1);
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space: return focus_activate(c, false);
    case XKB_KEY_Menu: return focus_activate(c, true);
    case XKB_KEY_F10: return shift && focus_activate(c, true);
    default: return false;
    }
}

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
    bool hard_edges = wl_is_x11();
    if (hard_edges) gfx_set_hard_edges(true);
    ui_reset(&ui);
    float t = ease(opened_at, 0.16);
    gfx_set_origin(0, 0);
    gfx_alpha = t;
    c->draw(w, &ui, t);
    const Hit *ring = focused();
    if (ring && ring->r.width > 0 && !menu.active) {
        Rectangle r = { ring->r.x - 1, ring->r.y - 1, ring->r.width + 2, ring->r.height + 2 };
        gfx_box(r, 7, BLANK, 2, c->on_dark ? WHITE : T.text);
    }
    gfx_alpha = 1;
    if (menu.active) {
        float mt = ease(menu.opened, 0.10);
        float mw = menu_width(menu.items, menu.n), mh = menu_height(menu.items, menu.n);
        float W = (float)win_view_w(w), H = (float)win_view_h(w);
        float max_h = H - 12;
        float vh = fminf(mh, max_h);
        menu.scroll_max = fmaxf(0, mh - vh);
        if (menu.scroll > menu.scroll_max) menu.scroll = menu.scroll_max;
        if (menu.scroll < 0) menu.scroll = 0;
        float x = fminf(menu.x, W - mw - 6), y = fminf(menu.y, H - vh - 6);
        menu.r = (Rectangle){ roundf(fmaxf(6, x)), roundf(fmaxf(6, y) + (1 - mt) * 8), mw, vh };
        ui_hit(&ui, menu.r, ID_PANEL, 0);
        gfx_alpha = mt;
        menu_draw(&ui, menu.r, menu.items, menu.n, ID_MENU, menu.scroll);
        gfx_alpha = 1;
        if (current == POP_MENU) popup_fit_rect(menu.r);
        if (mt < 1) win_redraw(w);
    }
    if (t < 1) win_redraw(w);
    if (hard_edges) gfx_set_hard_edges(false);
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
    if (!trace_on) trace_init();
    unsigned gen = generation;
#define STALE() (generation != gen || surface != w)
    const PopupClass *c = class_of(current);
    if (e->type == EV_CLOSE) {
        popup_close();
        return;
    }
    if (e->type == EV_FOCUS_IN) {
        popup_focus_in();
        return;
    }
    if (e->type == EV_FOCUS_OUT) {
        popup_focus_out();
        return;
    }
    // Real user interaction ends the aggressive hold; focus-loss protection is
    // only for the "just opened, WM stole focus" window.
    if (state == S_HOLD && (e->type == EV_KEY || e->type == EV_PRESS || e->type == EV_SCROLL)) {
        fsm_trace("hold-user-input");
        set_state(S_OPEN);
    }
    if (!c || e->type == EV_CONFIGURE) return;
    if (current == POP_ASSIST) assist_pointer(e);
    // A menu opened by key stays lit although its new surface reports the still pointer.
    if (menu.active && menu.by_key && e->type == EV_ENTER) return;

    if (e->type == EV_KEY) {
        if ((e->sym == 0xffeb || e->sym == 0xffec)) {
            popup_win_key();
            return;
        }
        if (menu.active) {
            if (e->sym == XKB_KEY_Escape) menu_dismiss();
            else {
                bool used;
                int id = menu_key(&ui, e, menu.items, menu.n, ID_MENU, &used);
                if (id) menu_choose(id);
                else {
                    if (STALE()) return;
                    float y = 5;
                    for (int i = 0; i < menu.n; i++) {
                        float h = menu.items[i].separator ? 9 : 32;
                        if (!menu.items[i].separator && ui.hover_id == ID_MENU && ui.hover_arg == menu.items[i].id) {
                            if (y - menu.scroll < 0) menu.scroll = y;
                            if (y + h - menu.scroll > menu.r.height - 5) menu.scroll = y + h - (menu.r.height - 5);
                            if (menu.scroll < 0) menu.scroll = 0;
                            if (menu.scroll > menu.scroll_max) menu.scroll = menu.scroll_max;
                            break;
                        }
                        y += h;
                    }
                    popup_redraw();
                }
            }
            return;
        }
        // Typing goes back to the search box.
        if (focus.on && e->text[0] && e->sym != XKB_KEY_space) focus.on = false;
        if (c->key && c->key(e)) popup_redraw();
        else if (nav_key(c, e)) popup_redraw();
        else if (e->sym == XKB_KEY_Escape) popup_close();
        return;
    }
    if (e->type == EV_SCROLL) {
        if (menu.active) {
            menu.scroll += e->scroll * 28.0f;
            if (menu.scroll < 0) menu.scroll = 0;
            if (menu.scroll > menu.scroll_max) menu.scroll = menu.scroll_max;
            popup_redraw();
        } else if (c->scroll) {
            c->scroll(e);
            if (STALE()) return;
            popup_redraw();
        }
        return;
    }

    if (e->type == EV_PRESS && focus.on) {
        focus.on = false;
        popup_redraw();
    }

    Hit h;
    UiResult r = ui_input(&ui, e, &h);
    if (menu.active) {
        if ((r == UI_PRESS || r == UI_CONTEXT) && !in_rect(e->x, e->y, menu.r)) {
            ui.pressing = false;
            menu_dismiss();
        } else if (r == UI_CLICK && h.id == ID_MENU)
            menu_choose(h.arg);
        else if (r != UI_NONE && !STALE())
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
        if (STALE()) return;
        popup_redraw();
        break;
    case UI_DRAG:
        if (c->drag) c->drag(&h, e);
        if (STALE()) return;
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
    case UI_CHANGED: if (!STALE()) popup_redraw(); break;
    default: break;
    }
    if (e->type == EV_RELEASE && !STALE() && current != POP_NONE && c == class_of(current) && c->release) {
        c->release(&ui, e);
        if (STALE()) return;
        popup_redraw();
    }
#undef STALE
}

// The desktop's menu leaves the keyboard with the desktop, which passes keys
// on: labwc would not give it back afterwards.

static void apply_popup_bounds(void)
{
    if (!surface) return;
    ShellOutput out;
    popup_output(&out);
    Rectangle r = surface_rect;
    if (fullscreen_kind(current)) r = (Rectangle){ 0, 0, (float)out.w, (float)out.h };
    int x = (int)floorf(r.x);
    int y = (int)floorf(r.y);
    int w = (int)ceilf(r.x + r.width) - x;
    int h = (int)ceilf(r.y + r.height) - y;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    // Clamp to output.
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > out.w) w = out.w - x;
    if (y + h > out.h) h = out.h - y;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    surface->view_x = x;
    surface->view_y = y;
    surface->view_w = out.w;
    surface->view_h = out.h;
    win_set_bounds(surface, x, y, w, h);
}

void popup_fit_rect(Rectangle r)
{
    if (!surface || fullscreen_kind(current)) return;
    // Add a small margin for shadows/animation.
    Rectangle pad = { r.x - 20, r.y - 20, r.width + 40, r.height + 40 };
    ShellOutput out;
    popup_output(&out);
    if (pad.x < 0) pad.x = 0;
    if (pad.y < 0) pad.y = 0;
    if (pad.x + pad.width > out.w) pad.width = out.w - pad.x;
    if (pad.y + pad.height > out.h) pad.height = out.h - pad.y;
    if (fabsf(pad.x - surface_rect.x) < 1 && fabsf(pad.y - surface_rect.y) < 1 &&
        fabsf(pad.width - surface_rect.width) < 1 && fabsf(pad.height - surface_rect.height) < 1) return;
    surface_rect = pad;
    apply_popup_bounds();
}

struct wl_output *popup_output_handle(void) { return surface_output; }

void popup_open_on(PopupKind kind, struct wl_output *output)
{
    if (output) shell_set_active_output(output);
    popup_open(kind);
}

// The Ctrl+Alt+Del screen covers the taskbar too; other flyouts sit above it.
static bool ensure_surface(bool full)
{
    (void)full;
    struct wl_output *want_out = shell_active_output();
    ShellOutput out;
    if (!shell_output_for(want_out, &out)) shell_output_primary(&out);
    want_out = out.handle;
    bool fs = !keyless && toplevel_fullscreen_on_output(want_out);
    if (surface && (surface_keyless != keyless || surface_fs != fs || surface_output != want_out)) {
        win_destroy(surface);
        surface = NULL;
    }
    if (surface) return true;
    surface_keyless = keyless;
    surface_fs = fs;
    surface_output = want_out;
    uint32_t keyboard = keyless ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE
                        : fs ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND
                             : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
    LayerDesc d = {
        .ns = "winlose-popup",
        .layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        .anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT,
        .exclusive_zone = -1,
        .keyboard = keyboard,
        .output = want_out,
        .width = 1,
        .height = 1,
    };
    surface = win_layer(&d);
    if (!surface) return false;
    surface->draw = popup_draw;
    surface->event = popup_event;
    return true;
}

static void default_popup_rect(PopupKind kind)
{
    ShellOutput out;
    popup_output(&out);
    if (fullscreen_kind(kind)) {
        surface_rect = (Rectangle){ 0, 0, (float)out.w, (float)out.h };
        return;
    }
    // Default: a right/bottom anchored flyout sized by kind; draw code may refine.
    float w = 420, h = 520;
    switch (kind) {
    case POP_START: w = fminf(860.0f, out.w - 16.0f); h = fminf(860.0f, out.h - 16.0f); break;
    case POP_SEARCH: w = fminf(460.0f, out.w - 16.0f); h = fminf(420.0f, out.h - 16.0f); break;
    case POP_QUICK: w = 390; h = 430; break;
    case POP_CENTER: w = 390; h = fminf(520.0f, out.h - 16.0f); break;
    case POP_CALENDAR: w = 390; h = fminf(420.0f, out.h - 16.0f); break;
    case POP_WIDGETS: w = 400; h = fminf(640.0f, out.h - 16.0f); break;
    case POP_CLIPBOARD: w = 390; h = fminf(520.0f, out.h - 16.0f); break;
    case POP_RUN: w = 440; h = 250; break;
    case POP_SNAP: w = fminf(560.0f, out.w - 24.0f); h = 360; break;
    case POP_MENU: w = 320; h = 320; break;
    default: break;
    }
    // position defaults; specific draw code will reposition precisely.
    float x = out.w - w - 8;
    float y = out.h - TASKBAR_ZONE - h - 6;
    if (kind == POP_START || kind == POP_SEARCH || kind == POP_RUN || kind == POP_SNAP) {
        x = cfg.center_taskbar ? roundf((out.w - w) / 2.0f) : 8;
        y = out.h - TASKBAR_ZONE - h - 8;
    }
    if (kind == POP_WIDGETS) { x = 8; y = out.h - TASKBAR_ZONE - h - 6; }
    if (kind == POP_MENU) { x = 8; y = 8; }
    if (x < 4) x = 4;
    if (y < 4) y = 4;
    surface_rect = (Rectangle){ x, y, w, h };
}

/* ---------------------------------------------------------------- FSM */

static void set_state(PopupState s)
{
    if (state == s) return;
    state = s;
    state_entered = now_s();
    if (s == S_CLOSED) generation++;
    fsm_trace("transition");
}

static void fsm_close(CloseReason why)
{
    if (state == S_CLOSED && !surface) return;
    fsm_trace(why == CLOSE_FOCUS_OUT ? "close:focus" : "close");
    if (why == CLOSE_FOCUS_OUT && current != POP_NONE) {
        recently_closed_kind = current;
        recently_closed_at = now_s();
    } else
        recently_closed_kind = POP_NONE;
    set_state(S_CLOSED); // invalidates in-flight event dispatch before destroy
    current = POP_NONE;
    has_focus = false;
    menu.active = false;
    if (surface) win_destroy(surface);
    surface = NULL;
    taskbar_redraw();
}

static void fsm_open(PopupKind kind, OpenCause how)
{
    if (kind == POP_NONE) {
        fsm_close(CLOSE_EXPLICIT);
        return;
    }
    recently_closed_kind = POP_NONE;
    cause = how;
    if (state != S_CLOSED && current == kind) {
        // Already showing this kind: keep its state, just re-take focus.
        // A Win press refreshes the hold window.
        if (how == CAUSE_WIN && kind == POP_START) set_state(S_HOLD);
        else if (state == S_ARMED) set_state(S_OPEN);
        if (!keyless && surface) win_focus(surface);
        fsm_trace("reopen:focus");
        return;
    }
    if (state != S_CLOSED) fsm_close(CLOSE_EXPLICIT);
    menu.active = false;
    preview_hide();
    if (!ensure_surface(fullscreen_kind(kind))) return;
    current = kind;
    has_focus = false;
    focus.on = false;
    memset(&ui, 0, sizeof ui);
    opened_at = now_s();
    // Start gets a short hold on any open: WMs/compositors can steal focus
    // right after mapping, which would otherwise close it immediately.
    set_state(kind == POP_START ? S_HOLD : S_OPEN);
    default_popup_rect(kind);
    apply_popup_bounds();
    start_set_search_mode(kind == POP_SEARCH);
    const PopupClass *c = class_of(kind);
    if (c && c->open) c->open();
    win_redraw(surface);
    if (!keyless) win_focus(surface);
    taskbar_redraw();
    fsm_trace("open");
}

static void fsm_focus_out(void)
{
    has_focus = false;
    if (state == S_HOLD) {
        // A fullscreen app may legitimately reclaim focus; don't fight it.
        if (toplevel_fullscreen_on_output(surface_output)) {
            fsm_close(CLOSE_FOCUS_OUT);
            return;
        }
        double t = now_s();
        if (!keyless && surface && t - reclaim_at >= RECLAIM_INTERVAL) {
            reclaim_at = t;
            win_focus(surface);
        }
        fsm_trace("focus-out:hold");
        return;
    }
    fsm_trace("focus-out");
    if (!keyless && state != S_CLOSED && !toplevel_fullscreen_on_output(surface_output))
        fsm_close(CLOSE_FOCUS_OUT);
}

void popup_open(PopupKind kind) { fsm_open(kind, CAUSE_COMMAND); }

void popup_toggle(PopupKind kind)
{
    if (state != S_CLOSED && current == kind) fsm_close(CLOSE_EXPLICIT);
    else fsm_open(kind, CAUSE_COMMAND);
}

void popup_close(void) { fsm_close(CLOSE_EXPLICIT); }
void popup_focus_out(void) { fsm_focus_out(); }
void popup_focus_in(void) { has_focus = true; fsm_trace("focus-in"); }

// X11 holds a keyboard grab from Super down to tap; arm before any surface
// exists so grab-time focus changes cannot dismiss or confuse Start.
void popup_win_arm(void)
{
    if (state == S_CLOSED) set_state(S_ARMED);
    else if (state == S_OPEN && current == POP_START) set_state(S_HOLD);
    else if (state == S_HOLD) state_entered = now_s();
    fsm_trace("win-down");
}

// Win opens Start aggressively; when Start is already shown, Win closes it
// immediately (even during the hold window). Focus-loss alone is ignored in HOLD.
void popup_win_key(void)
{
    fsm_trace("win-tap");
    if (state != S_CLOSED && current == POP_START) {
        fsm_close(CLOSE_EXPLICIT);
        return;
    }
    fsm_open(POP_START, CAUSE_WIN);
}

void popup_toggle_from_taskbar(PopupKind kind)
{
    fsm_trace("taskbar-click");
    if (state != S_CLOSED && current == kind) {
        fsm_close(CLOSE_EXPLICIT);
        return;
    }
    // Focus-out may have just closed this popup because the click moved focus to
    // the taskbar; in that case the click is a toggle-close, not a reopen.
    if (popup_just_focus_closed(kind)) return;
    fsm_open(kind, CAUSE_POINTER);
}

static double debounce_for(PopupKind kind)
{
    return kind == POP_START ? START_HOLD : 0.2;
}

bool popup_just_focus_closed(PopupKind kind)
{
    return state == S_CLOSED && recently_closed_kind == kind &&
           now_s() - recently_closed_at < debounce_for(kind);
}

void popup_tick(void)
{
    double t = now_s();
    // HOLD does not expire by timer: it ends on real user interaction (handled
    // in popup_event) or explicit close. This keeps Start from being dismissed
    // by stray focus steals after the initial 1s window.
    if (state == S_ARMED && t - state_entered >= ARMED_TIMEOUT) {
        fsm_trace("arm-expired");
        set_state(S_CLOSED);
    }
    if (recently_closed_kind != POP_NONE &&
        t - recently_closed_at >= debounce_for(recently_closed_kind))
        recently_closed_kind = POP_NONE;
}

/* ---------------------------------------------------------------- menus */

void menu_show(float x, float y, const MenuItem *items, int n, MenuAction action)
{
    if (n > MAX_MENU) n = MAX_MENU;
    MenuItem copy[MAX_MENU];
    char labels[MAX_MENU][160] = { { 0 } }, hints[MAX_MENU][32] = { { 0 } };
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
    menu.by_key = false;
    menu.scroll = 0;
    menu.scroll_max = 0;
    menu.opened = now_s();
    popup_redraw();
}

void popup_desktop_menu(float x, float y, const MenuItem *items, int n, MenuAction action)
{
    popup_close();
    keyless = true;
    menu_show(x, y, items, n, action);
    keyless = false;
}

void popup_key(const Event *e)
{
    if (surface) popup_event(surface, e);
}

void popup_menu_by_key(void)
{
    if (!menu.active) return;
    bool used;
    menu_key(&ui, &(Event){ .type = EV_KEY, .sym = XKB_KEY_Down }, menu.items, menu.n, ID_MENU, &used);
    menu.by_key = true;
    popup_redraw();
}
