// The thumbnails above a taskbar button, as on Windows 11. They live on their
// own small surface, so hovering never takes the keyboard from a window.
#include <math.h>
#include <string.h>

#include "shell.h"

#define CARD_W 216.0f
#define THUMB_H 126.0f
#define PANEL_H (THUMB_H + 56)
#define PAD 6.0f
#define CARD_GAP 4.0f
#define SHADOW 24.0f
#define LIFT (cfg.floating_taskbar ? 14.0f : 0.0f) // match the bar's gap from the screen edge
#define MAX_CARDS 16

enum { ID_CARD = 10, ID_CLOSE };

static Win *surface;
static Ui ui;
static char key[128];       // the taskbar button shown
static int uids[MAX_CARDS];
static int nuids;
static float card_w, center_x;
static double opened_at;
static struct wl_output *out_handle;

// What the pointer asked for, applied after a short delay.
static char next_key[128];
static int next_uids[MAX_CARDS];
static int next_n;
static float next_x;
static struct wl_output *next_out;
static double show_at, hide_at;
static bool over; // the pointer is on the flyout

static void destroy(void)
{
    if (surface) win_destroy(surface);
    surface = NULL;
    key[0] = 0;
    over = false;
}

void preview_hide(void)
{
    show_at = hide_at = 0;
    destroy();
}

bool preview_visible(void) { return surface != NULL; }

void preview_redraw(void) { win_redraw(surface); }

// The windows still open, in the order shown.
static int live(Toplevel **out)
{
    int n = 0;
    for (int i = 0; i < nuids; i++) {
        Toplevel *t = toplevel_by_uid(uids[i]);
        if (t) out[n++] = t;
    }
    return n;
}

static float panel_width(int n) { return n * card_w + (n - 1) * CARD_GAP + PAD * 2; }

static void card(Toplevel *t, float x, float y, float h)
{
    bool hot = (ui.hover_id == ID_CARD || ui.hover_id == ID_CLOSE) && ui.hover_arg == t->uid;
    Rectangle r = { x, y, card_w, h };
    if (hot) gfx_rect(r, 6, T.card_hover);
    else if (t->activated && !t->minimized && nuids > 1) gfx_rect(r, 6, gfx_fade(T.card_hover, 0.5f));
    apps_draw_icon(apps_match(t->app_id), t->app_id, x + 8, y + 9, 16);
    gfx_text_fit(FW_REGULAR, 12, x + 30, y + 11, card_w - (hot ? 62 : 38), T.text, window_title(t));
    window_preview(t, (Rectangle){ x + 8, y + 34, card_w - 16, h - 42 }, 4);
    ui_hit(&ui, r, ID_CARD, t->uid);
    if (!hot) return;
    Rectangle x_btn = { x + card_w - 30, y + 3, 27, 27 };
    bool on = ui.hover_id == ID_CLOSE;
    if (on) gfx_rect(x_btn, 4, (Color){ 196, 43, 28, 255 });
    gfx_glyph("close", x_btn.x + 7.5f, x_btn.y + 7.5f, 12, on ? WHITE : T.text);
    ui_hit(&ui, x_btn, ID_CLOSE, t->uid);
}

static void draw(Win *w)
{
    Toplevel *list[MAX_CARDS];
    int n = live(list);
    float t = (float)((now_s() - opened_at) / 0.12);
    if (t > 1) t = 1;
    float ease = 1 - (1 - t) * (1 - t);
    ui_reset(&ui);
    if (!n) return;
    ShellOutput out;
    if (!(out_handle && shell_output_for(out_handle, &out)) && !shell_output_for(shell_active_output(), &out))
        shell_output_primary(&out);
    float pw = panel_width(n);
    Rectangle p = { SHADOW, SHADOW + (1 - ease) * 8, pw, PANEL_H };
    float left = center_x - pw / 2;
    left = fmaxf(8, fminf(left, out.w - 8 - pw));
    gfx_set_origin(out.x + left - SHADOW, out.y + out.h - TASKBAR_ZONE - LIFT - PANEL_H - SHADOW);
    gfx_alpha = ease;
    gfx_shadow(p, 8, 16, 6, T.shadow);
    gfx_glass(p, 8, 1.0f);
    ui_hit(&ui, p, ID_PANEL, 0);
    for (int i = 0; i < n; i++) card(list[i], p.x + PAD + i * (card_w + CARD_GAP), p.y + PAD, p.height - PAD * 2);
    gfx_alpha = 1;
    win_input_region(w, &p, 1);
    if (t < 1) win_redraw(w);
}

static void event(Win *w, const Event *e)
{
    if (e->type == EV_CLOSE) {
        preview_hide();
        return;
    }
    if (e->type == EV_ENTER || e->type == EV_MOTION) {
        over = true;
        show_at = hide_at = 0;
    } else if (e->type == EV_LEAVE) {
        over = false;
        hide_at = now_s() + 0.25;
    }
    if (e->type == EV_PRESS && e->button == MOUSE_BTN_MIDDLE) {
        const Hit *h = ui_find(&ui, e->x, e->y);
        Toplevel *t = h && h->id != ID_PANEL ? toplevel_by_uid(h->arg) : NULL;
        if (t) toplevel_close(t);
        return;
    }
    Hit h;
    UiResult r = ui_input(&ui, e, &h);
    if (r == UI_NONE) return;
    win_redraw(w);
    if (r != UI_CLICK) return;
    Toplevel *t = toplevel_by_uid(h.arg);
    if (!t) return;
    if (h.id == ID_CLOSE) toplevel_close(t);
    else if (h.id == ID_CARD) {
        toplevel_activate(t);
        preview_hide();
    }
}

static void show(void)
{
    destroy();
    str_copy(key, sizeof key, next_key);
    memcpy(uids, next_uids, sizeof uids);
    nuids = next_n;
    center_x = next_x;
    out_handle = next_out;
    Toplevel *list[MAX_CARDS];
    int n = live(list);
    if (!n) return;
    ShellOutput out;
    if (!(out_handle && shell_output_for(out_handle, &out)) && !shell_output_for(shell_active_output(), &out))
        shell_output_primary(&out);
    card_w = floorf(fminf(CARD_W, (out.w - 16 - PAD * 2 - (n - 1) * CARD_GAP) / n));
    float pw = panel_width(n);
    float left = fmaxf(8, fminf(roundf(center_x - pw / 2), out.w - 8 - pw));
    LayerDesc d = {
        .ns = "winlose-preview",
        .layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        .anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT,
        .width = (int)(pw + SHADOW * 2),
        .height = (int)(PANEL_H + SHADOW * 2),
        .margin_left = (int)(left - SHADOW),
        .margin_bottom = (int)(LIFT - SHADOW),
        .output = out.handle,
    };
    surface = win_layer(&d);
    if (!surface) return;
    memset(&ui, 0, sizeof ui);
    surface->draw = draw;
    surface->event = event;
    opened_at = now_s();
}

void preview_over(const char *k, const int *list, int n, float cx, struct wl_output *output)
{
    hide_at = 0;
    next_out = output;
    if (surface && !strcmp(k, key) && out_handle == output) {
        show_at = 0;
        return;
    }
    bool same = show_at && !strcmp(k, next_key) && next_out == output;
    str_copy(next_key, sizeof next_key, k);
    next_n = n < MAX_CARDS ? n : MAX_CARDS;
    memcpy(next_uids, list, sizeof *list * next_n);
    next_x = cx;
    if (surface) { // already looking: switch at once
        show_at = 0;
        show();
    } else if (!same)
        show_at = now_s() + 0.4;
}

void preview_off(void)
{
    show_at = 0;
    if (surface && !over && !hide_at) hide_at = now_s() + 0.3;
}

double preview_deadline(void)
{
    if (!show_at) return hide_at;
    if (!hide_at || show_at < hide_at) return show_at;
    return hide_at;
}

void preview_tick(void)
{
    double now = now_s();
    if (show_at && now >= show_at) {
        show_at = 0;
        show();
    }
    if (hide_at && now >= hide_at && !over) preview_hide();
    if (surface) { // windows may have closed
        Toplevel *list[MAX_CARDS];
        int n = live(list);
        if (!n) preview_hide();
    }
}
