// Snap Assist: once a window is snapped, offer the others for the remaining
// zones, as Windows 11 does. Also draws the window previews.
#include <math.h>
#include <string.h>

#include "shell.h"
#include "../snaplayouts.h"
#include "../thumbs.h"
#include "rlgl.h"

enum { ID_WINDOW = 900 };

#define CARD_W 240.0f
#define CARD_H 184.0f
#define CARD_GAP 16.0f

static int queue[LAYOUT_MAX], nqueue, at; // zones still to fill
static int placed[LAYOUT_MAX + 1], nplaced;
static double start_at;    // open once the snap has happened
static bool probing;       // a drag: which half it went to shows with the pointer
static double probe_until;

static Texture2D cap_tex;
static void *cap_handle;

void window_preview(const Toplevel *t, Rectangle r, float radius)
{
    const Texture2D *tex = thumb_find(t->app_id, t->title);
    if (tex) {
        float s = fminf(r.width / tex->width, r.height / tex->height);
        float w = roundf(tex->width * s), h = roundf(tex->height * s);
        Rectangle dst = { roundf(r.x + (r.width - w) / 2), roundf(r.y + (r.height - h) / 2), w, h };
        gfx_image(*tex, (Rectangle){ 0, 0, (float)tex->width, (float)tex->height }, dst, radius, WHITE);
        gfx_box(dst, radius, BLANK, 1, T.stroke_strong);
        return;
    }
    // Fallback: capture foreign X11 windows on demand.
    if (t->handle && cap_handle != t->handle) {
        Image img = wl_capture_window(t->handle);
        if (img.data) {
            if (cap_tex.id) { rlDrawRenderBatchActive(); UnloadTexture(cap_tex); }
            cap_tex = LoadTextureFromImage(img);
            SetTextureFilter(cap_tex, TEXTURE_FILTER_BILINEAR);
            UnloadImage(img);
            cap_handle = t->handle;
        }
    }
    if (cap_handle == t->handle && cap_tex.id) {
        float s = fminf(r.width / cap_tex.width, r.height / cap_tex.height);
        float w = roundf(cap_tex.width * s), h = roundf(cap_tex.height * s);
        Rectangle dst = { roundf(r.x + (r.width - w) / 2), roundf(r.y + (r.height - h) / 2), w, h };
        gfx_image(cap_tex, (Rectangle){ 0, 0, (float)cap_tex.width, (float)cap_tex.height }, dst, radius, WHITE);
        gfx_box(dst, radius, BLANK, 1, T.stroke_strong);
        return;
    }
    // No preview available: icon on a plain card.
    float w = fminf(r.width, r.height * 1.5f);
    Rectangle card = { roundf(r.x + (r.width - w) / 2), r.y, roundf(w), r.height };
    gfx_box(card, radius, T.window, 1, T.stroke);
    float s = roundf(fminf(48, r.height * 0.45f));
    apps_draw_icon(apps_match(t->app_id), t->app_id, roundf(card.x + (card.width - s) / 2),
                   roundf(card.y + (card.height - s) / 2), s);
}

const char *window_title(const Toplevel *t)
{
    if (t->title[0]) return t->title;
    const App *a = apps_match(t->app_id);
    return a ? a->name : t->app_id;
}

// Windows not yet placed, the most recently used first.
static int candidates(Toplevel **out, int max)
{
    int n = 0;
    for (Toplevel *t = toplevels; t; t = t->next) {
        bool used = false;
        for (int i = 0; i < nplaced; i++) used |= placed[i] == t->uid;
        if (used) continue;
        int k = n < max ? n++ : max - 1;
        while (k > 0 && out[k - 1]->focus_seq < t->focus_seq) out[k] = out[k - 1], k--;
        out[k] = t;
    }
    return n;
}

void assist_start(int uid, const int *list, int n)
{
    if (popup_kind() == POP_ASSIST) popup_close();
    nqueue = at = nplaced = 0;
    probing = false;
    start_at = 0;
    probe_until = 0;
    if (uid) placed[nplaced++] = uid;
    for (int i = 0; i < n && nqueue < LAYOUT_MAX; i++) queue[nqueue++] = list[i];
    Toplevel *one[1];
    if (nqueue && candidates(one, 1)) start_at = now_s() + 0.4;
}

void assist_drag(int uid, int width)
{
    ShellOutput out; shell_output_primary(&out);
    if (width > out.w * 0.6f) return; // not a half
    static const int halves[2] = { 0, 1 };
    assist_start(uid, halves, 2);
    if (!start_at) return;
    start_at = now_s() + 0.05;
    probing = true;
}

double assist_deadline(void)
{
    double deadline = start_at;
    if (probing && popup_kind() == POP_ASSIST && probe_until > 0 && (!deadline || probe_until < deadline))
        deadline = probe_until;
    return deadline;
}

void assist_tick(void)
{
    if (probing && popup_kind() == POP_ASSIST && now_s() > probe_until) popup_close();
    if (!start_at || now_s() < start_at) return;
    start_at = 0;
    Toplevel *one[1];
    if (at < nqueue && candidates(one, 1)) {
        probe_until = now_s() + 1.0;
        popup_open(POP_ASSIST);
    }
}

// The first pointer position after a drag: the window is on that side.
void assist_pointer(const Event *e)
{
    if (!probing || (e->type != EV_ENTER && e->type != EV_MOTION)) return;
    probing = false;
    ShellOutput out; popup_output_handle() ? shell_output_for(popup_output_handle(), &out) : shell_output_primary(&out);
    queue[0] = e->x < (out.w / 2.0f) ? 1 : 0;
    nqueue = 1;
    popup_redraw();
}

static Rectangle zone_area(int zi)
{
    const Zone *z = &zones[zi];
    ShellOutput out; popup_output_handle() ? shell_output_for(popup_output_handle(), &out) : shell_output_primary(&out);
    float W = (float)out.w, H = (float)(out.h - TASKBAR_ZONE);
    return (Rectangle){ roundf(z->x * W) + 6, roundf(z->y * H) + 6, roundf(z->w * W) - 12, roundf(z->h * H) - 12 };
}

static void card(Ui *u, const Toplevel *t, Rectangle r)
{
    bool hot = ui_hot(u, ID_WINDOW, t->uid);
    gfx_shadow(r, 8, 14, 4, (Color){ 0, 0, 0, 40 });
    gfx_box(r, 8, hot ? T.card_hover : T.window, hot ? 2 : 1, hot ? T.accent : T.stroke_strong);
    apps_draw_icon(apps_match(t->app_id), t->app_id, r.x + 10, r.y + 9, 16);
    gfx_text_fit(FW_REGULAR, 12, r.x + 34, r.y + 11, r.width - 44, T.text, window_title(t));
    window_preview(t, (Rectangle){ r.x + 8, r.y + 34, r.width - 16, r.height - 42 }, 4);
    ui_hit(u, r, ID_WINDOW, t->uid);
}

static void draw_assist(Win *w, Ui *u, float t)
{
    if (probing || at >= nqueue) return; // still invisible
    for (int i = at + 1; i < nqueue; i++)
        gfx_box(zone_area(queue[i]), 8, gfx_fade(T.window, 0.35f), 1, T.stroke_strong);

    Rectangle r = zone_area(queue[at]);
    float grow = 0.97f + 0.03f * t;
    Rectangle p = { r.x + r.width * (1 - grow) / 2, r.y + r.height * (1 - grow) / 2, r.width * grow,
                    r.height * grow };
    gfx_shadow(p, 8, 30, 10, T.shadow);
    gfx_glass(p, 8, 1.0f);
    ui_hit(u, r, ID_PANEL, 0);

    Toplevel *list[24];
    int n = candidates(list, 24);
    float cw = fminf(CARD_W, r.width - 32), ch = CARD_H * cw / CARD_W;
    int cols = (int)((r.width - 32 + CARD_GAP) / (cw + CARD_GAP));
    if (cols < 1) cols = 1;
    if (cols > n) cols = n;
    int rows = (n + cols - 1) / cols;
    float room = (r.height - 32 - (rows - 1) * CARD_GAP) / rows;
    if (room < ch) {
        ch = fmaxf(96, room);
        cw = fminf(cw, ch * CARD_W / CARD_H);
    }
    float top = r.y + (r.height - rows * ch - (rows - 1) * CARD_GAP) / 2;
    if (top < r.y + 16) top = r.y + 16;
    gfx_push_clip(r);
    for (int i = 0; i < n; i++) {
        int row = i / cols, col = i % cols;
        int in_row = row == rows - 1 ? n - row * cols : cols;
        float left = r.x + (r.width - in_row * cw - (in_row - 1) * CARD_GAP) / 2;
        card(u, list[i], (Rectangle){ roundf(left + col * (cw + CARD_GAP)), roundf(top + row * (ch + CARD_GAP)),
                                      roundf(cw), roundf(ch) });
    }
    gfx_pop_clip();
}

static void click_assist(Ui *u, const Hit *h, const Event *e)
{
    if (h->id != ID_WINDOW || at >= nqueue) return;
    int zone = queue[at++], uid = h->arg;
    if (nplaced < (int)(sizeof placed / sizeof *placed)) placed[nplaced++] = uid;
    popup_close();
    snap_apply(zone, uid);
    Toplevel *one[1];
    if (at < nqueue && candidates(one, 1)) start_at = now_s() + 0.5;
}

const PopupClass assist_popup = { .draw = draw_assist, .click = click_assist, .first_focus = ID_WINDOW };
