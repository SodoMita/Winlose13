#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csd.h"
#include "font.h"
#include "gfx.h"
#include "rlgl.h"
#include "snaplayouts.h"
#include "thumbs.h"
#include "util.h"
#include "xdg-shell-client-protocol.h"

// Room around a floating window for its shadow.
#define MARGIN_X 28
#define MARGIN_TOP 18
#define MARGIN_BOTTOM 38
#define BTN_W 46
#define BTN_H 32
#define GRIP 6    // resize handle outside the window
#define CORNER 14 // length of the diagonal part of an edge

// Snap flyout geometry: three by two layouts.
#define FLY_W 96
#define FLY_H 64
#define FLY_GAP 12
#define FLY_PAD 12
#define FLY_MARGIN 24
#define FLY_HOVER_MS 450

enum { BTN_NONE = -1, BTN_MIN, BTN_MAX, BTN_CLOSE };
enum { GRAB_NONE, GRAB_APP, GRAB_FRAME };

struct Csd {
    char app_id[64], title[256], icon[64];
    int title_h;
    int mx, mt, mb; // shadow margins in use
    int gw, gh;     // window geometry
    int float_w, float_h;
    bool tiled;
    int hot, down;
    bool title_down;
    float press_x, press_y;
    int grab;
    bool app_inside;  // the app has seen the pointer
    unsigned edges;   // resize edges under the pointer
    bool moving;      // an interactive move was started here
    long long open_at, close_at;
    Win *flyout;
    int fly_hot, fly_down; // layout * 8 + zone, or -1
    long long thumb_at;
    bool thumb_due;
};

static bool portrait_screen(void)
{
    int w = 0, h = 0, hz, scale;
    if (!wl_output_describe(0, &w, &h, &hz, &scale)) return false;
    return h > w;
}

void csd_attach(Win *w, const char *app_id, const char *title, const char *icon)
{
    Csd *c = calloc(1, sizeof *c);
    str_copy(c->app_id, sizeof c->app_id, app_id);
    str_copy(c->title, sizeof c->title, title);
    str_copy(c->icon, sizeof c->icon, icon);
    c->title_h = CSD_TITLE_H;
    c->mx = MARGIN_X;
    c->mt = MARGIN_TOP;
    c->mb = MARGIN_BOTTOM;
    c->hot = c->down = BTN_NONE;
    c->fly_hot = c->fly_down = -1;
    w->csd = c;
}

void csd_set_title(Win *w, const char *title)
{
    if (!w->csd || !strcmp(w->csd->title, title)) return;
    str_copy(w->csd->title, sizeof w->csd->title, title);
    win_redraw(w);
}

static void flyout_close(Csd *c)
{
    if (c->flyout) win_destroy(c->flyout);
    c->flyout = NULL;
    c->open_at = c->close_at = 0;
    c->fly_hot = c->fly_down = -1;
}

void csd_free(Win *w)
{
    if (!w->csd) return;
    flyout_close(w->csd);
    free(w->csd);
    w->csd = NULL;
}

void csd_configure(Win *w, int width, int height, bool tiled)
{
    Csd *c = w->csd;
    bool bare = w->maximized || w->fullscreen || tiled;
    c->title_h = w->fullscreen ? 0 : CSD_TITLE_H;
    c->mx = bare ? 0 : MARGIN_X;
    c->mt = bare ? 0 : MARGIN_TOP;
    c->mb = bare ? 0 : MARGIN_BOTTOM;
    int cw = c->float_w ? c->float_w : w->req_width;
    int ch = c->float_h ? c->float_h : w->req_height + CSD_TITLE_H;
    c->gw = width > 0 ? width : cw;
    c->gh = height > 0 ? height : ch;
    if (!bare) {
        c->float_w = c->gw;
        c->float_h = c->gh;
    }
    w->width = c->gw;
    w->height = c->gh - c->title_h > 1 ? c->gh - c->title_h : 1;

    // Snapped by dragging the title bar: offer to fill the rest of the screen.
    if (c->moving && tiled && !c->tiled && !w->maximized) {
        char line[512];
        snprintf(line, sizeof line, "snap-drag %s %d %d %s", c->app_id, c->gw, c->gh, c->title);
        shell_send(line);
        c->moving = false;
    }
    c->tiled = tiled;
    if (w->maximized || !w->activated) flyout_close(c);
}

void csd_surface_size(const Win *w, int *width, int *height)
{
    const Csd *c = w->csd;
    *width = c->gw + 2 * c->mx;
    *height = c->gh + c->mt + c->mb;
}

void csd_begin(Win *w)
{
    Csd *c = w->csd;
    gfx_set_offset((float)c->mx, (float)(c->mt + c->title_h), w->width, w->height);
    gfx_push_clip((Rectangle){ 0, 0, (float)w->width, (float)w->height });
}

/* ---------------------------------------------------------------- drawing */

static Color over(Color base, Color tint)
{
    float a = tint.a / 255.0f;
    return (Color){ (unsigned char)(base.r + (tint.r - base.r) * a), (unsigned char)(base.g + (tint.g - base.g) * a),
                    (unsigned char)(base.b + (tint.b - base.b) * a), 255 };
}

// The 10 px caption glyphs, from Segoe Fluent Icons when it is installed.
static void caption_glyph(int b, bool maximized, float x, float y, Color fg, Color bg)
{
    unsigned cp = b == BTN_MIN ? 0xE921 : b == BTN_CLOSE ? 0xE8BB : maximized ? 0xE923 : 0xE922;
    if (font_icon(cp, x, y, 10, fg, gfx_scale())) return;
    if (b == BTN_MIN)
        gfx_fill((Rectangle){ x, y + 5, 10, 1 }, fg);
    else if (b == BTN_MAX && !maximized)
        gfx_box((Rectangle){ x, y, 10, 10 }, 1.5f, BLANK, 1, fg);
    else if (b == BTN_MAX) { // restore: two squares
        gfx_box((Rectangle){ x + 2, y, 8, 8 }, 2, BLANK, 1, fg);
        gfx_box((Rectangle){ x, y + 2, 8, 8 }, 1.5f, bg, 1, fg);
    } else {
        gfx_seg(x + 0.5f, y + 0.5f, x + 9.5f, y + 9.5f, 1.0f, fg);
        gfx_seg(x + 9.5f, y + 0.5f, x + 0.5f, y + 9.5f, 1.0f, fg);
    }
}

static void draw_title(Win *w, Csd *c)
{
    float W = (float)c->gw, th = (float)c->title_h;
    gfx_fill((Rectangle){ 0, 0, W, th }, T.window);
    Color fg = w->activated ? T.text : T.dark ? gfx_rgb(0x7A7A7A) : gfx_rgb(0x9B9B9B);
    float tx = 12;
    if (c->icon[0]) {
        gfx_appicon(c->icon, 12, roundf((th - 16) / 2), 16);
        tx = 36;
    }
    float maxw = W - tx - 3 * BTN_W - 8;
    if (maxw > 8) gfx_text_fit(FW_REGULAR, 12, tx, roundf((th - 12) / 2), maxw, fg, c->title);
    for (int b = BTN_MIN; b <= BTN_CLOSE; b++) {
        Rectangle r = { W - (3 - b) * BTN_W, 0, BTN_W, BTN_H };
        bool hot = c->hot == b && (c->down == BTN_NONE || c->down == b);
        bool pressed = hot && c->down == b;
        Color bg = T.window, glyph = fg;
        if (hot && b == BTN_CLOSE) {
            bg = gfx_rgb(0xC42B1C);
            if (pressed) bg.a = 230;
            glyph = WHITE;
        } else if (hot) {
            bg = over(T.window, T.dark ? (Color){ 255, 255, 255, pressed ? 10 : 15 }
                                       : (Color){ 0, 0, 0, pressed ? 6 : 10 });
            glyph = T.text;
        }
        if (hot) gfx_fill(r, bg);
        caption_glyph(b, w->maximized, r.x + 18, r.y + 11, glyph, bg);
    }
}

void csd_end(Win *w)
{
    Csd *c = w->csd;
    gfx_set_offset((float)c->mx, (float)c->mt, c->gw, c->gh);
    if (c->title_h) draw_title(w, c);
    Rectangle r = { 0, 0, (float)c->gw, (float)c->gh };
    Color border = T.dark ? (w->activated ? gfx_rgb(0x474747) : gfx_rgb(0x3A3A3A))
                          : (w->activated ? gfx_rgb(0xB4B4B4) : gfx_rgb(0xD0D0D0));
    bool bare = !c->mx;
    if (!bare)
        gfx_window_frame(r, 8, border, (Color){ 0, 0, 0, w->activated ? 96 : 52 }, w->activated ? 26 : 14,
                         w->activated ? 10 : 5);
    else if (!w->maximized && !w->fullscreen)
        gfx_box(r, 0, BLANK, 1, border);

    int sw, sh;
    csd_surface_size(w, &sw, &sh);
    xdg_surface_set_window_geometry(w->xsurf, c->mx, c->mt, c->gw, c->gh);
    Rectangle in = bare ? (Rectangle){ 0, 0, (float)sw, (float)sh }
                        : (Rectangle){ (float)c->mx - GRIP, (float)c->mt - GRIP, (float)c->gw + 2 * GRIP,
                                       (float)c->gh + 2 * GRIP };
    win_input_region(w, &in, 1);

    // Publish a preview, at most about once a second.
    long long now = now_ms();
    if (now - c->thumb_at >= 900) {
        c->thumb_at = now;
        c->thumb_due = false;
        int s = gfx_scale();
        rlDrawRenderBatchActive();
        unsigned char *px = rlReadScreenPixels(sw * s, sh * s);
        if (px) {
            Image img = { px, sw * s, sh * s, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
            ImageCrop(&img, (Rectangle){ (float)(c->mx * s), (float)(c->mt * s), (float)(c->gw * s),
                                         (float)(c->gh * s) });
            thumb_publish(c->app_id, c->title, &img);
            UnloadImage(img);
        }
    } else
        c->thumb_due = true;
}

/* ---------------------------------------------------------------- snap flyout */

static const int fly_w = 2 * FLY_PAD + 3 * FLY_W + 2 * FLY_GAP;
static const int fly_h = 2 * FLY_PAD + 2 * FLY_H + FLY_GAP;

static Rectangle zone_rect(int l, int k)
{
    const Zone *z = &zones[layouts[portrait_screen()][l][k]];
    float bx = FLY_PAD + (l % 3) * (FLY_W + FLY_GAP), by = FLY_PAD + (l / 3) * (FLY_H + FLY_GAP);
    return (Rectangle){ roundf(bx + z->x * FLY_W) + 1.5f, roundf(by + z->y * FLY_H) + 1.5f,
                        roundf(z->w * FLY_W) - 3, roundf(z->h * FLY_H) - 3 };
}

static int zone_at(float x, float y)
{
    bool portrait = portrait_screen();
    for (int l = 0; l < NLAYOUT; l++)
        for (int k = 0; k < LAYOUT_MAX && layouts[portrait][l][k] >= 0; k++)
            if (CheckCollisionPointRec((Vector2){ x, y }, zone_rect(l, k))) return l * 8 + k;
    return -1;
}

static void fly_draw(Win *f)
{
    Win *parent = f->user;
    Csd *c = parent->csd;
    Rectangle r = { 0, 0, (float)f->width, (float)f->height };
    gfx_shadow(r, 8, 18, 6, (Color){ 0, 0, 0, 70 });
    gfx_box(r, 8, T.dark ? gfx_rgb(0x2C2C2C) : gfx_rgb(0xF9F9F9), 1, T.dark ? gfx_rgb(0x454545) : gfx_rgb(0xDADADA));
    bool portrait = portrait_screen();
    for (int l = 0; l < NLAYOUT; l++)
        for (int k = 0; k < LAYOUT_MAX && layouts[portrait][l][k] >= 0; k++) {
            bool hot = c->fly_hot == l * 8 + k;
            Color fill = hot ? T.accent : T.dark ? gfx_rgb(0x4A4A4A) : gfx_rgb(0xE5E5E5);
            Color line = hot ? T.accent : T.dark ? gfx_rgb(0x8A8A8A) : gfx_rgb(0x9A9A9A);
            gfx_box(zone_rect(l, k), 3.5f, fill, 1, line);
        }
}

static void fly_event(Win *f, const Event *e)
{
    Win *parent = f->user;
    Csd *c = parent->csd;
    if (!c || c->flyout != f) return;
    switch (e->type) {
    case EV_ENTER:
    case EV_MOTION: {
        c->close_at = 0;
        int hot = zone_at(e->x, e->y);
        if (hot != c->fly_hot) {
            c->fly_hot = hot;
            win_redraw(f);
        }
        break;
    }
    case EV_LEAVE:
        c->fly_hot = -1;
        c->close_at = now_ms() + 350;
        win_redraw(f);
        break;
    case EV_PRESS:
        if (e->button == MOUSE_BTN_LEFT) c->fly_down = zone_at(e->x, e->y);
        break;
    case EV_RELEASE:
        if (e->button == MOUSE_BTN_LEFT && c->fly_down >= 0 && zone_at(e->x, e->y) == c->fly_down) {
            char line[512];
            snprintf(line, sizeof line, "snap-window %s %d %d %s", c->app_id, c->fly_down / 8, c->fly_down % 8,
                     c->title);
            flyout_close(c);
            shell_send(line);
        }
        break;
    default: break;
    }
}

static void flyout_open(Win *w)
{
    Csd *c = w->csd;
    c->open_at = 0;
    if (c->flyout || w->fullscreen) return;
    // Anchored under the maximize button, in window geometry coordinates.
    c->flyout = win_popup(w, c->gw - 2 * BTN_W, 0, BTN_W, BTN_H, fly_w, fly_h, FLY_MARGIN);
    if (!c->flyout) return;
    c->flyout->user = w;
    c->flyout->draw = fly_draw;
    c->flyout->event = fly_event;
}

/* ---------------------------------------------------------------- input */

static void set_hot(Win *w, int hot)
{
    Csd *c = w->csd;
    if (hot == c->hot) return;
    c->hot = hot;
    if (hot == BTN_MAX) {
        c->close_at = 0;
        if (!c->flyout) c->open_at = now_ms() + FLY_HOVER_MS;
    } else {
        c->open_at = 0;
        if (c->flyout) c->close_at = now_ms() + 350;
    }
    win_redraw(w);
}

static int button_at(const Csd *c, float x, float y)
{
    if (y < 0 || y >= BTN_H || y >= c->title_h || x < c->gw - 3 * BTN_W || x >= c->gw) return BTN_NONE;
    return (int)((x - (c->gw - 3 * BTN_W)) / BTN_W);
}

static unsigned edges_at(const Win *w, const Csd *c, float x, float y)
{
    if (w->maximized || w->fullscreen) return 0;
    float outer = c->tiled ? 0 : GRIP, inner = c->tiled ? 4 : 1;
    if (x < -outer || y < -outer || x >= c->gw + outer || y >= c->gh + outer) return 0;
    bool l = x < inner, r = x >= c->gw - inner, t = y < inner, b = y >= c->gh - inner;
    if (!(l || r || t || b)) return 0;
    if ((l || r) && y < CORNER) t = true;
    if ((l || r) && y >= c->gh - CORNER) b = true;
    if ((t || b) && x < CORNER) l = true;
    if ((t || b) && x >= c->gw - CORNER) r = true;
    unsigned e = 0;
    if (t) e |= XDG_TOPLEVEL_RESIZE_EDGE_TOP;
    else if (b) e |= XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;
    if (l) e |= XDG_TOPLEVEL_RESIZE_EDGE_LEFT;
    else if (r) e |= XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
    return e;
}

static const char *edge_cursor(unsigned e)
{
    switch (e) {
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP: return "top_side";
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM: return "bottom_side";
    case XDG_TOPLEVEL_RESIZE_EDGE_LEFT: return "left_side";
    case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT: return "right_side";
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT: return "top_left_corner";
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT: return "top_right_corner";
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT: return "bottom_left_corner";
    default: return "bottom_right_corner";
    }
}

static void press_button_action(Win *w, int b)
{
    Csd *c = w->csd;
    if (b == BTN_MIN) win_minimize(w);
    else if (b == BTN_MAX) win_set_maximized(w, !w->maximized);
    else {
        Event close = { .type = EV_CLOSE };
        if (w->event) w->event(w, &close);
    }
    flyout_close(c);
}

// Keeps the app from seeing the pointer while it is on the frame.
static bool app_leave(Csd *c, Event *e)
{
    if (!c->app_inside) return false;
    c->app_inside = false;
    e->type = EV_LEAVE;
    e->x = e->y = -1000;
    return true;
}

bool csd_pointer(Win *w, Event *e)
{
    Csd *c = w->csd;
    float x = e->x - c->mx, y = e->y - c->mt;
    bool in_title = c->title_h && x >= 0 && x < c->gw && y >= 0 && y < c->title_h;
    bool inside = x >= 0 && x < c->gw && y >= 0 && y < c->gh;
    switch (e->type) {
    case EV_LEAVE:
        set_hot(w, BTN_NONE);
        if (c->edges) wl_set_frame_cursor(NULL);
        c->edges = 0;
        c->title_down = false;
        c->down = BTN_NONE;
        c->grab = GRAB_NONE;
        return app_leave(c, e);
    case EV_ENTER:
    case EV_MOTION: {
        if (c->grab == GRAB_APP) break;
        if (c->title_down && hypotf(x - c->press_x, y - c->press_y) > 4) {
            c->title_down = false;
            c->grab = GRAB_NONE;
            c->moving = true;
            win_interactive_move(w);
            return false;
        }
        unsigned edges = c->down == BTN_NONE && c->grab == GRAB_NONE ? edges_at(w, c, x, y) : 0;
        if (edges != c->edges) {
            c->edges = edges;
            wl_set_frame_cursor(edges ? edge_cursor(edges) : NULL);
        }
        set_hot(w, edges ? BTN_NONE : button_at(c, x, y));
        if (edges || in_title || !inside || c->grab == GRAB_FRAME) return app_leave(c, e);
        break;
    }
    case EV_PRESS:
        flyout_close(c);
        c->moving = false;
        if (c->edges && e->button == MOUSE_BTN_LEFT) {
            win_interactive_resize(w, c->edges);
            c->edges = 0;
            return false;
        }
        if (in_title) {
            c->grab = GRAB_FRAME;
            int b = button_at(c, x, y);
            if (e->button == MOUSE_BTN_LEFT) {
                if (b != BTN_NONE) c->down = b;
                else if (e->clicks == 2) win_set_maximized(w, !w->maximized);
                else {
                    c->title_down = true;
                    c->press_x = x;
                    c->press_y = y;
                }
            } else if (e->button == MOUSE_BTN_RIGHT && b == BTN_NONE)
                win_window_menu(w, (int)x, (int)y);
            win_redraw(w);
            return false;
        }
        if (!inside) return false;
        c->grab = GRAB_APP;
        break;
    case EV_RELEASE:
        if (c->grab == GRAB_APP) {
            c->grab = GRAB_NONE;
            break;
        }
        c->title_down = false;
        c->grab = GRAB_NONE;
        if (c->down != BTN_NONE) {
            int b = c->down;
            c->down = BTN_NONE;
            win_redraw(w);
            if (button_at(c, x, y) == b) press_button_action(w, b);
        }
        return false;
    default:
        if (in_title || !inside) return false;
        break;
    }
    c->app_inside = true;
    e->x = x;
    e->y = y - c->title_h;
    return true;
}

int csd_timeout(Win *w)
{
    Csd *c = w->csd;
    long long now = now_ms(), next = 0;
    if (c->open_at) next = c->open_at;
    if (c->close_at && (!next || c->close_at < next)) next = c->close_at;
    if (c->thumb_due && (!next || c->thumb_at + 900 < next)) next = c->thumb_at + 900;
    if (!next) return -1;
    return next > now ? (int)(next - now) : 0;
}

void csd_tick(Win *w)
{
    Csd *c = w->csd;
    long long now = now_ms();
    if (c->open_at && now >= c->open_at) flyout_open(w);
    if (c->close_at && now >= c->close_at) flyout_close(c);
    if (c->thumb_due && now >= c->thumb_at + 900) {
        c->thumb_due = false;
        c->thumb_at = 0;
        win_redraw(w);
    }
}
