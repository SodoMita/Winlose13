// Overview of open windows (Super+Tab).
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "shell.h"

enum { ID_CARD = 600, ID_CARD_X, ID_CARD_SNAP, ID_DESK, ID_NEWFILES };

static int selected;

static void open_view(void)
{
    selected = 0;
    Toplevel *last = toplevel_last_focused();
    int i = 0;
    for (Toplevel *t = toplevels; t; t = t->next, i++)
        if (t == last) selected = i;
}

static int count_windows(void)
{
    int n = 0;
    for (Toplevel *t = toplevels; t; t = t->next) n++;
    return n;
}

static Toplevel *nth(int i)
{
    Toplevel *t = toplevels;
    while (t && i-- > 0) t = t->next;
    return t;
}

static void paint_preview(Rectangle r, const void *data)
{
    const Toplevel *t = toplevel_by_uid(*(const int *)data);
    if (t) window_preview(t, r, 4);
}

// A miniature of the window: title bar and preview.
static void window_card(Ui *u, Toplevel *t, Rectangle r, bool sel)
{
    bool hot = ui_hot(u, ID_CARD, t->uid) || ui_hot(u, ID_CARD_X, t->uid) || ui_hot(u, ID_CARD_SNAP, t->uid);
    const App *a = apps_match(t->app_id);
    const char *title = t->title[0] ? t->title : (a ? a->name : t->app_id);
    const char *state = t->minimized ? _("Minimized") : t->fullscreen ? _("Full screen") : t->maximized ? _("Maximized") : "";
    Decor card = { .radius = 10, .shadow = 20, .shadow_dy = 8, .fill = T.window, .border = hot || sel ? 2.5f : 1,
                   .line = hot || sel ? T.accent : T.stroke_strong, .hit = ID_CARD, .arg = t->uid };

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(r.width), FIXED(r.height) } },
                   .floating = AT(r.x, r.y), .custom = lay_decor(card) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(34) }, .padding = { 10, hot ? 70 : 14, 10, 0 },
                                   .childGap = 7 } }) {
            lay_app(a, t->app_id, 17);
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 0, 0, 3, 0 } } }) {
                lay_label(FW_MEDIUM, 12, T.text, title);
            }
        }
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 2, 2, 0, 0 } } }) { lay_line(); }
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, GROW }, .padding = { 8, 8, 8, state[0] ? 22 : 8 } } }) {
            lay_paint(GROW, GROW, paint_preview, &t->uid, sizeof t->uid);
        }
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(r.width), FIXED(16) }, .childAlignment.y = CENTER_Y },
                       .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .offset = { 0, -8 },
                                     .attachPoints = { CLAY_ATTACH_POINT_LEFT_BOTTOM,
                                                       CLAY_ATTACH_POINT_LEFT_BOTTOM } } }) {
            lay_label_center(FW_REGULAR, 11.5f, T.text3, state);
        }
        if (hot)
            CLAY_AUTO_ID({ .layout.childGap = 2,
                           .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .offset = { -6, 4 },
                                         .attachPoints = { CLAY_ATTACH_POINT_RIGHT_TOP,
                                                           CLAY_ATTACH_POINT_RIGHT_TOP } } }) {
                lay_icon_button(28, 28, ID_CARD_SNAP, t->uid, "snap", 14, true);
                lay_icon_button(28, 28, ID_CARD_X, t->uid, "close", 13, true);
            }
    }
}

static void paint_desk(Rectangle r, const void *data)
{
    bool hot = ui_hot(lay_ui(), ID_DESK, 0);
    gfx_box(r, 17, hot ? T.card_hover : T.card, 1, T.stroke);
    gfx_glass(r, 17, hot ? 1.0f : 0.92f);
    gfx_text_center(FW_MEDIUM, 12.5f, r, T.text, _("Show desktop"));
}

// The cards, in the column count that makes them largest, centred row by row.
static void window_grid(Ui *u, float W, float H, int n, float t)
{
    float aspect = 1.55f, gap = 24, best_w = 0;
    int cols = 1;
    float area_w = W - 80, area_h = H - 120;
    for (int c = 1; c <= n && c <= 6; c++) {
        int rows = (n + c - 1) / c;
        float cw = (area_w - gap * (c - 1)) / c;
        float ch = (area_h - gap * (rows - 1)) / rows;
        float fit = fminf(cw, ch * aspect);
        if (fit > best_w) best_w = fit, cols = c;
    }
    float cw = fminf(best_w, 320), ch = cw / aspect;
    int rows = (n + cols - 1) / cols;
    float total_h = rows * ch + (rows - 1) * gap;
    float scale = 0.94f + 0.06f * t;
    float top = (H - total_h) / 2;

    int i = 0;
    for (Toplevel *tl = toplevels; tl; tl = tl->next, i++) {
        int row = i / cols, col = i % cols;
        int in_row = row == rows - 1 ? n - row * cols : cols;
        float row_w = in_row * cw + (in_row - 1) * gap;
        Rectangle r = { (W - row_w) / 2 + col * (cw + gap), top + row * (ch + gap), cw, ch };
        r.x += r.width * (1 - scale) / 2;
        r.y += r.height * (1 - scale) / 2;
        r.width *= scale;
        r.height *= scale;
        window_card(u, tl, r, i == selected);
    }
}

static void draw_view(Win *w, Ui *u, float t)
{
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    int n = count_windows();
    if (selected >= n) selected = n - 1;
    Color dim = gfx_rgba(cfg.dark ? 0x000000 : 0x202020, (int)(150 * t));

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) },
                               .padding = { 0, 0, n ? 0 : (uint16_t)fmaxf(0, H / 2 - 40), 0 } },
                   .custom = lay_decor((Decor){ .fill = dim }) }) { // presses on it close
        if (!n) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(28) }, .childAlignment.y = CENTER_Y } }) {
                lay_label_center(FW_SEMIBOLD, 20, WHITE, _("No open windows"));
            }
            lay_space(FIXED(0), FIXED(4));
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(20) }, .childAlignment.y = CENTER_Y } }) {
                lay_label_center(FW_REGULAR, 13, gfx_rgba(0xffffff, 190),
                                 _("Open an app from Start and it will show up here."));
            }
        } else {
            window_grid(u, W, H, n, t);
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(140), FIXED(34) }, .floating = AT(W / 2 - 70, H - 52),
                           .custom = lay_decor((Decor){ .paint = paint_desk, .hit = ID_DESK }) }) {}
        }
    }
    lay_end();
}

static void activate_uid(int uid)
{
    Toplevel *t = toplevel_by_uid(uid);
    popup_close();
    if (t) toplevel_activate(t);
}

static void click_view(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_CARD: activate_uid(h->arg); break;
    case ID_CARD_X: {
        Toplevel *t = toplevel_by_uid(h->arg);
        if (t) toplevel_close(t);
        break;
    }
    case ID_CARD_SNAP: {
        Toplevel *t = toplevel_by_uid(h->arg);
        popup_close();
        if (t) {
            toplevel_activate(t);
            popup_open(POP_SNAP);
        }
        break;
    }
    case ID_DESK:
        popup_close();
        toplevel_show_desktop();
        break;
    }
}

static bool key_view(const Event *e)
{
    int n = count_windows();
    if (!n) return false;
    if (e->sym == XKB_KEY_Tab || e->sym == XKB_KEY_Right || e->sym == XKB_KEY_Down) {
        selected = (selected + 1) % n;
        return true;
    }
    if (e->sym == XKB_KEY_Left || e->sym == XKB_KEY_Up || e->sym == XKB_KEY_ISO_Left_Tab) {
        selected = (selected + n - 1) % n;
        return true;
    }
    if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_space) {
        Toplevel *t = nth(selected);
        if (t) activate_uid(t->uid);
        return true;
    }
    if (e->sym == XKB_KEY_Delete) {
        Toplevel *t = nth(selected);
        if (t) toplevel_close(t);
        return true;
    }
    return false;
}

const PopupClass taskview_popup = { .open = open_view, .draw = draw_view, .click = click_view, .key = key_view };
