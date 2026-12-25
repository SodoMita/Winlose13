// Notification storage plus the toast stack above the tray.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "shell.h"

#define TOAST_W 372
#define MAX_TOASTS 3

enum { ID_TOAST = 800, ID_TOAST_X };

Note notes[MAX_NOTES];
int nnotes;

static uint32_t next_id = 1;
static Win *surface;
static Ui ui;

static void changed(void)
{
    toasts_update();
    taskbar_redraw();
    if (popup_kind() == POP_CENTER) popup_redraw();
}

uint32_t note_add(uint32_t replaces, const char *app, const char *icon, const char *summary, const char *body,
                  int timeout_ms, bool has_default, bool urgent)
{
    Note *n = NULL;
    for (int i = 0; replaces && i < nnotes; i++)
        if (notes[i].id == replaces) n = &notes[i];
    bool fresh = !n;
    if (!n) {
        if (nnotes == MAX_NOTES) {
            notifyd_closed(notes[0].id, 4);
            memmove(notes, notes + 1, sizeof *notes * (MAX_NOTES - 1));
            nnotes--;
        }
        n = &notes[nnotes++];
        memset(n, 0, sizeof *n);
        n->id = replaces ? replaces : next_id++;
    }
    str_copy(n->app, sizeof n->app, app ? app : "");
    str_copy(n->icon, sizeof n->icon, icon ? icon : "");
    str_copy(n->summary, sizeof n->summary, summary ? summary : "");
    str_copy(n->body, sizeof n->body, body ? body : "");
    n->has_default = has_default;
    n->time = (long long)time(NULL);
    n->toast = !cfg.dnd;
    n->urgent = urgent;
    n->ms = timeout_ms < 0 ? 6000 : timeout_ms;
    n->expire = n->ms ? now_s() + n->ms / 1000.0 : 0;
    if (fresh) n->born = now_s();
    uint32_t id = n->id;
    changed();
    return id;
}

void note_remove(uint32_t id, int reason)
{
    for (int i = 0; i < nnotes; i++)
        if (notes[i].id == id) {
            memmove(&notes[i], &notes[i + 1], sizeof *notes * (nnotes - i - 1));
            nnotes--;
            notifyd_closed(id, reason);
            changed();
            return;
        }
}

void note_clear(void)
{
    for (int i = 0; i < nnotes; i++) notifyd_closed(notes[i].id, 2);
    nnotes = 0;
    changed();
}

void note_draw_icon(const Note *n, float x, float y, float size)
{
    const char *icon = n->icon;
    if (!strncmp(icon, "file://", 7)) icon += 7;
    if (icon[0] == '/') {
        if (icons_draw_named(icon, x, y, size)) return;
    } else if (icon[0] && gfx_has_art(icon)) {
        gfx_appicon(icon, x, y, size);
        return;
    }
    const App *a = icon[0] && icon[0] != '/' ? apps_match(icon) : NULL;
    if (!a && icon[0] && icon[0] != '/' && strcmp(icon, "info") && icons_draw_named(icon, x, y, size))
        return; // a theme icon such as "dialog-warning"
    if (!a && n->app[0]) a = apps_match(n->app);
    if (a) {
        apps_draw_icon(a, n->app, x, y, size);
        return;
    }
    gfx_rect((Rectangle){ x, y, size, size }, size * 0.28f, T.accent_soft);
    gfx_glyph(!strcmp(icon, "info") ? "info" : "bell", x + size * 0.22f, y + size * 0.22f, size * 0.56f, T.accent);
}

static void paint_note_icon(Rectangle r, const void *data)
{
    note_draw_icon(*(const Note *const *)data, r.x, r.y, r.width);
}

void lay_note_icon(const Note *n, float size)
{
    lay_paint(FIXED(size), FIXED(size), paint_note_icon, &n, sizeof n);
}

static void paint_note_body(Rectangle r, const void *data)
{
    gfx_text_wrap(FW_REGULAR, 12.5f, r.x, r.y, r.width, 3, T.text2, data);
}

void lay_note_body(const Note *n, float height) // up to three wrapped lines
{
    lay_paint(GROW, FIXED(height), paint_note_body, n->body, strlen(n->body) + 1);
}

/* ---------------------------------------------------------------- toasts */

// While a full-screen window has the focus, toasts wait until it is over (they
// are in the notification center at once). Critical ones still come through.
static bool held(const Note *n) { return !n->urgent && toplevel_fullscreen_focused(); }

// What waited gets its full time from now, and slides in.
static void release_held(void)
{
    double now = now_s();
    for (int i = 0; i < nnotes; i++) {
        Note *n = &notes[i];
        if (!n->toast || n->urgent) continue;
        if (n->ms) n->expire = now + n->ms / 1000.0;
        n->born = now;
    }
}

static int visible(int *out)
{
    int n = 0;
    for (int i = nnotes - 1; i >= 0 && n < MAX_TOASTS; i--)
        if (notes[i].toast && !cfg.dnd && !held(&notes[i])) out[n++] = i;
    return n;
}

static float toast_height(const Note *n)
{
    int lines = n->body[0] ? gfx_text_wrap(FW_REGULAR, 12.5f, 0, 0, TOAST_W - 24 - 68, 3, BLANK, n->body) : 0;
    return 60 + lines * 17.5f + (lines ? 6 : 0);
}

static void toast_card(const Note *n, float height, Rectangle *out)
{
    int id = (int)n->id;
    bool hot = ui_hot(&ui, ID_TOAST, id) || ui_hot(&ui, ID_TOAST_X, id);
    Decor card = { .radius = 14, .shadow = 12, .shadow_dy = 4, .shadow_color = gfx_fade(T.shadow, 0.9f),
                   .glass = 1, .hit = ID_TOAST, .arg = id, .out = out };
    if (wl_is_x11()) {
        Color fill = T.panel; fill.a = 255;
        card = (Decor){ .radius = 14, .fill = fill, .border = 1, .line = T.stroke, .hit = ID_TOAST, .arg = id, .out = out };
    }
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(TOAST_W - 16), FIXED(height) }, .padding = { 14, 8, 0, 0 },
                               .childGap = 12 },
                   .custom = lay_decor(card) }) {
        CLAY_AUTO_ID({ .layout.padding = { 0, 0, 14, 0 } }) { lay_note_icon(n, 34); }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .padding = { 0, 0, 11, 0 } } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(19) }, .padding = { 0, 32, 0, 0 } } }) {
                lay_label(FW_REGULAR, 11.5f, T.text3, n->app[0] ? n->app : _("Notification"));
            }
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(21) }, .padding = { 0, 4, 0, 0 } } }) {
                lay_label(FW_SEMIBOLD, 13.5f, T.text, n->summary);
            }
            if (n->body[0]) lay_note_body(n, height - 66);
        }
        CLAY_AUTO_ID({ .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .offset = { -6, 6 },
                                     .attachPoints = { CLAY_ATTACH_POINT_RIGHT_TOP, CLAY_ATTACH_POINT_RIGHT_TOP } } }) {
            lay_icon_button(24, 24, ID_TOAST_X, id, "close", hot ? 12 : 10, true);
        }
    }
}

static void toast_draw(Win *w)
{
    int idx[MAX_TOASTS];
    int count = visible(idx);
    ui_reset(&ui);
    Rectangle regions[MAX_TOASTS] = { 0 };
    bool animating = false;
    ShellOutput out; if (!shell_output_for(popup_output_handle(), &out)) shell_output_primary(&out);
    bool hard_edges = wl_is_x11();
    if (hard_edges) gfx_set_hard_edges(true);
    gfx_set_origin(out.w - w->width, out.h - TASKBAR_ZONE - w->height); // for the glass
    lay_begin(&ui, (float)w->width, (float)w->height);
    // Stacked upwards from the bottom, the newest one lowest.
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(w->width), FIXED(w->height) },
                               .padding = { 0, 0, 0, 8 }, .childGap = 8,
                               .childAlignment.y = CLAY_ALIGN_Y_BOTTOM } }) {
        for (int k = count - 1; k >= 0; k--) {
            const Note *n = &notes[idx[k]];
            float t = (float)((now_s() - n->born) / 0.22);
            if (t < 1) animating = true;
            else t = 1;
            float ease = 1 - (1 - t) * (1 - t) * (1 - t);
            // New toasts slide in from the right.
            CLAY_AUTO_ID({ .layout.padding.left = (uint16_t)lroundf(8 + (1 - ease) * (TOAST_W + 8)) }) {
                toast_card(n, toast_height(n), &regions[k]);
            }
        }
    }
    lay_end();
    win_input_region(w, regions, count);
    if (animating) win_redraw(w);
    if (hard_edges) gfx_set_hard_edges(false);
}

static void toast_event(Win *w, const Event *e)
{
    if (e->type == EV_CLOSE) {
        win_destroy(w);
        surface = NULL;
        return;
    }
    Hit h;
    UiResult r = ui_input(&ui, e, &h);
    if (r == UI_NONE) return;
    win_redraw(w);
    if (r != UI_CLICK) return;
    uint32_t id = (uint32_t)h.arg;
    if (h.id == ID_TOAST)
        for (int i = 0; i < nnotes; i++)
            if (notes[i].id == id && notes[i].has_default) notifyd_action(id, "default");
    if (h.id == ID_TOAST || h.id == ID_TOAST_X) note_remove(id, 2);
}

void toasts_update(void)
{
    static bool fullscreen;
    bool was = fullscreen;
    fullscreen = toplevel_fullscreen_focused();
    if (was && !fullscreen) release_held();

    int idx[MAX_TOASTS];
    int count = visible(idx);
    if (!count) {
        if (surface) win_destroy(surface);
        surface = NULL;
        return;
    }
    float h = 0;
    for (int k = 0; k < count; k++) h += toast_height(&notes[idx[k]]) + 8;
    int height = (int)ceilf(h) + 6;
    if (!surface) {
        ShellOutput out; if (!shell_output_for(shell_active_output(), &out)) shell_output_primary(&out);
        LayerDesc d = {
            .ns = "winlose-toasts",
            .layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
            .anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
            .width = TOAST_W,
            .height = height,
            .output = out.handle,
        };
        surface = win_layer(&d);
        if (!surface) return;
        memset(&ui, 0, sizeof ui);
        surface->draw = toast_draw;
        surface->event = toast_event;
    } else if (surface->height != height)
        win_resize_layer(surface, TOAST_W, height);
    win_redraw(surface);
}

void toasts_tick(void)
{
    bool update = false;
    double now = now_s();
    for (int i = 0; i < nnotes; i++) {
        Note *n = &notes[i];
        if (!n->toast || !n->expire || held(n)) continue;
        if (ui.hover_id && surface) { // hovering keeps toasts open
            if (n->expire < now + 2) n->expire = now + 2;
        } else if (now >= n->expire) {
            n->toast = false;
            update = true;
        }
    }
    if (update) toasts_update();
}

int toasts_timeout(void)
{
    double now = now_s(), next = 0;
    for (int i = 0; i < nnotes; i++) {
        Note *n = &notes[i];
        if (!n->toast || !n->expire || held(n)) continue;
        if (!next || n->expire < next) next = n->expire;
    }
    if (!next) return -1;
    double remaining = (next - now) * 1000;
    return remaining <= 0 ? 0 : (int)ceil(remaining);
}
