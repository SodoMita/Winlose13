#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "shell.h"

enum { TB_START = 10, TB_SEARCH, TB_TASKVIEW, TB_APP, TB_TRAY, TB_CLOCK, TB_WIDGETS, TB_DESKTOP, TB_PANEL, TB_MORE,
       TB_LAYOUT };

#define BTN_W 44
#define SEARCH_W 200
#define MAX_ENTRIES 32
#define MAX_WINS 16

typedef struct {
    char key[128];
    const App *app;
    bool pinned, active, minimized_all;
    char pin[128]; // the id in cfg.pinned, which may differ from key
    int nwin, uids[MAX_WINS];
    float x;
} Entry;

typedef struct Bar {
    Win *win;
    Ui ui;
    Rectangle islands[3];
    int nislands;
    struct wl_output *output;
    bool hidden;
    struct Bar *next;
} Bar;
static Bar *bars, *cur;
#define bar (cur->win)
#define ui (cur->ui)
#define islands (cur->islands)
#define nislands (cur->nislands)
static Entry entries[MAX_ENTRIES];
static int nentries;
static int nshown; // entries on the bar; the rest are behind the overflow button
static int menu_entry = -1;
static char menu_app[128];

static char order[MAX_ENTRIES * 2][128]; // the buttons as the user arranged them
static int norder;
static struct {
    bool armed, active;
    char key[128];
    float start, x;
} drag;
static char clicked[128]; // no preview for this button until the pointer leaves it

static const char *browser_ids[] = { "firefox", "firefox-esr", "org.mozilla.firefox", "chromium",
                                     "chromium-browser", "google-chrome", "brave-browser", "org.gnome.Epiphany" };

static const App *pinned_app(const char *id)
{
    if (strcmp(id, "winlose-browser")) return apps_find(id);
    for (size_t i = 0; i < sizeof browser_ids / sizeof *browser_ids; i++) {
        const App *a = apps_find(browser_ids[i]);
        if (a) return a;
    }
    return NULL;
}

bool taskbar_pinned(const App *a)
{
    return config_is_pinned(a->id) || (config_is_pinned("winlose-browser") && pinned_app("winlose-browser") == a);
}

void taskbar_pin(const App *a, bool pin)
{
    if (pin == taskbar_pinned(a)) return;
    config_set_pinned(a->id, pin);
    if (!pin && pinned_app("winlose-browser") == a) config_set_pinned("winlose-browser", false);
    config_save();
    taskbar_redraw();
}

static Entry *entry_for(const char *key)
{
    for (int i = 0; i < nentries; i++)
        if (!strcmp(entries[i].key, key)) return &entries[i];
    return NULL;
}

static int rank(const char *key)
{
    for (int i = 0; i < norder; i++)
        if (!strcmp(order[i], key)) return i;
    return norder;
}

static void collect(void)
{
    nentries = 0;
    const char *p = cfg.pinned;
    while (*p && nentries < MAX_ENTRIES) {
        const char *e = strchr(p, ',');
        char id[128];
        snprintf(id, sizeof id, "%.*s", (int)(e ? e - p : (long)strlen(p)), p);
        p = e ? e + 1 : p + strlen(p);
        const App *a = pinned_app(id);
        if (!a || entry_for(a->id)) continue;
        Entry *en = &entries[nentries++];
        memset(en, 0, sizeof *en);
        str_copy(en->key, sizeof en->key, a->id);
        str_copy(en->pin, sizeof en->pin, id);
        en->app = a;
        en->pinned = true;
    }
    for (Toplevel *t = toplevels; t; t = t->next) {
        if (!t->ready) continue;
        const App *a = apps_match(t->app_id);
        const char *key = a ? a->id : (t->app_id[0] ? t->app_id : t->title);
        Entry *en = entry_for(key);
        if (!en) {
            if (nentries >= MAX_ENTRIES) continue;
            en = &entries[nentries++];
            memset(en, 0, sizeof *en);
            str_copy(en->key, sizeof en->key, key);
            en->app = a;
            en->minimized_all = true;
        }
        if (!en->nwin) en->minimized_all = true;
        if (en->nwin < MAX_WINS) en->uids[en->nwin++] = t->uid;
        if (t->activated && !t->minimized) en->active = true;
        if (!t->minimized) en->minimized_all = false;
    }
    // The user's order; buttons never moved stay at the end as they came.
    for (int i = 1; norder && i < nentries; i++) {
        Entry e = entries[i];
        int r = rank(e.key), j = i;
        for (; j > 0 && rank(entries[j - 1].key) > r; j--) entries[j] = entries[j - 1];
        entries[j] = e;
    }
}

// Moves the dragged button to the slot under the pointer.
static void drag_to(void)
{
    int at = -1, to = -1;
    float best = 1e9f, slot[MAX_ENTRIES];
    for (int i = 0; i < nentries; i++) slot[i] = entries[i].x;
    for (int i = 0; i < nshown && i < nentries; i++) {
        if (!strcmp(entries[i].key, drag.key)) at = i;
        if (fabsf(slot[i] - drag.x) < best) best = fabsf(slot[i] - drag.x), to = i;
    }
    if (at < 0 || to < 0 || at == to) return;
    Entry moved = entries[at];
    if (to > at) memmove(&entries[at], &entries[at + 1], sizeof *entries * (to - at));
    else memmove(&entries[to + 1], &entries[to], sizeof *entries * (at - to));
    entries[to] = moved;
    norder = 0;
    for (int i = 0; i < nentries; i++) {
        entries[i].x = slot[i];
        str_copy(order[norder++], sizeof order[0], entries[i].key);
    }
}

static void append_id(char *list, size_t n, const char *id)
{
    size_t len = strlen(list);
    snprintf(list + len, n - len, "%s%s", len ? "," : "", id);
}

// Pinned buttons keep their new order after a restart.
static void save_order(void)
{
    collect();
    char out[sizeof cfg.pinned] = "";
    for (int i = 0; i < nentries; i++)
        if (entries[i].pinned) append_id(out, sizeof out, entries[i].pin);
    // Ids with nothing installed behind them have no button but stay pinned.
    for (const char *p = cfg.pinned; *p;) {
        const char *e = strchr(p, ',');
        char id[128];
        snprintf(id, sizeof id, "%.*s", (int)(e ? e - p : (long)strlen(p)), p);
        p = e ? e + 1 : p + strlen(p);
        if (id[0] && !pinned_app(id)) append_id(out, sizeof out, id);
    }
    if (strcmp(out, cfg.pinned)) {
        str_copy(cfg.pinned, sizeof cfg.pinned, out);
        config_save();
    }
}

static int last_hover_id, last_hover_arg;
static double hover_since;

static void hover_preview(void)
{
    if (ui.hover_id != last_hover_id || ui.hover_arg != last_hover_arg) {
        last_hover_id = ui.hover_id; last_hover_arg = ui.hover_arg;
        hover_since = now_s();
    }
    int i = ui.hover_id == TB_APP && ui.hover_arg < nentries ? ui.hover_arg : -1;
    if (i >= 0 && strcmp(entries[i].key, clicked)) clicked[0] = 0;
    else if (i < 0) clicked[0] = 0;
    if (drag.active || popup_kind() != POP_NONE || (i >= 0 && clicked[0])) return;
    if (i >= 0 && entries[i].nwin)
        preview_over(entries[i].key, entries[i].uids, entries[i].nwin, entries[i].x);
    else
        preview_off();
}

void taskbar_redraw(void) { for (Bar *b = bars; b; b = b->next) if (b->win) win_redraw(b->win); }

static bool popup_is(PopupKind k) { return popup_kind() == k; }

/* ---------------------------------------------------------------- layout */

// What fits on the taskbar. Narrow screens, such as portrait monitors, get a
// search icon, a small widgets button, slimmer buttons and so on, in that
// order, and finally an overflow button for the apps that still do not fit.
typedef struct {
    int search;  // 0 hidden, 1 icon, 2 box
    int widgets; // 0 hidden, 1 icon, 2 with stats
    float bw;    // width of one button
    bool date, taskview;
    int napps;
} BarLayout;

typedef struct {
    bool hot, held, open;
} ButtonState;

static void paint_button(Rectangle r, const void *data)
{
    const ButtonState *s = data;
    if (s->held) gfx_box(r, 4, T.card_press, 1, T.stroke);
    else if (s->hot || s->open) gfx_box(r, 4, T.card_hover, 1, T.stroke);
}

// A 40px taskbar button with hover, pressed and "flyout open" states.
static Clay_ElementDeclaration button(int id, int arg, float width, bool open)
{
    ButtonState s = { ui_hot(&ui, id, arg), ui_held(&ui, id, arg), open };
    return (Clay_ElementDeclaration){
        .layout = { .sizing = { FIXED(width), FIXED(40) }, .childAlignment = { CENTER_X, CENTER_Y } },
        .custom = lay_decor((Decor){ .hit = id, .arg = arg, .paint = paint_button, .data = lay_copy(&s, sizeof s) }),
    };
}

// An island: a glass pill when the taskbar floats, and the input area then.
static Clay_ElementDeclaration island(float height, Clay_Padding padding, uint16_t gap)
{
    Decor d = { .hit = TB_PANEL };
    if (cfg.floating_taskbar)
        d = (Decor){ .hit = TB_PANEL, .radius = 8, .shadow = 14, .shadow_dy = 5,
                     .shadow_color = gfx_fade(T.shadow, 0.8f), .glass = 0.97f };
    if (nislands < 3) d.out = &islands[nislands++];
    return (Clay_ElementDeclaration){
        .layout = { .sizing = { FIT, FIXED(height) }, .padding = padding, .childGap = gap,
                    .childAlignment.y = CENTER_Y },
        .custom = lay_decor(d),
    };
}

static void widgets_island(const BarLayout *l, float height)
{
    if (!l->widgets) return;
    CLAY(CLAY_ID("bar-widgets"), island(height, (Clay_Padding){ 5, 5, 0, 0 }, 0)) {
        Clay_ElementDeclaration b = button(TB_WIDGETS, 0, l->widgets == 2 ? 122 : 40, popup_is(POP_WIDGETS));
        if (l->widgets == 2) {
            b.layout.childAlignment.x = CLAY_ALIGN_X_LEFT;
            b.layout.padding.left = 9;
            b.layout.childGap = 9;
        }
        CLAY_AUTO_ID(b) {
            lay_glyph("widgets", 20, T.accent);
            if (l->widgets == 2)
                CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(40) },
                                           .padding = { 0, 0, 6, 0 }, .childGap = 4 } }) {
                    lay_label(FW_MEDIUM, 12, T.text, TextFormat("CPU %d%%", (int)lroundf(sys.cpu * 100)));
                    lay_label(FW_REGULAR, 11.5f, T.text2, TextFormat("%.1f GB", sys.mem_used_gb));
                }
        }
    }
}

static void search_box(void)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(SEARCH_W + 8), FIXED(40) }, .padding = { 4, 0, 0, 0 },
                               .childAlignment.y = CENTER_Y } }) {
        bool hot = ui_hot(&ui, TB_SEARCH, 0) || popup_is(POP_SEARCH);
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(SEARCH_W), FIXED(32) }, .padding = { 12, 0, 0, 0 },
                                   .childGap = 10, .childAlignment.y = CENTER_Y },
                       .custom = lay_decor((Decor){ .radius = 16, .fill = hot ? T.card_hover : T.field,
                                                    .border = 1, .line = T.stroke, .hit = TB_SEARCH }) }) {
            lay_glyph("search", 16, T.text);
            lay_text(FW_REGULAR, 14, T.text2, "Search");
        }
    }
}

static void running_mark(const Entry *en)
{
    Color c = en->active ? T.accent : T.text3;
    int bars = en->nwin > 1 && !en->active ? 2 : 1;
    CLAY_AUTO_ID({ .layout.childGap = 4,
                   .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .offset = { 0, -1 },
                                 .attachPoints = { CLAY_ATTACH_POINT_CENTER_BOTTOM,
                                                   CLAY_ATTACH_POINT_CENTER_BOTTOM } } }) {
        for (int k = 0; k < bars; k++)
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(en->active ? 16 : 6), FIXED(3) },
                           .custom = lay_decor((Decor){ .fill = c, .radius = 1.5f }) }) {}
    }
}

static void center_island(const BarLayout *l, float height)
{
    CLAY(CLAY_ID("bar-center"), island(height, (Clay_Padding){ 4, 4, 0, 0 }, 0)) {
        CLAY_AUTO_ID(button(TB_START, 0, l->bw, popup_is(POP_START))) {
            lay_appicon("start", ui_held(&ui, TB_START, 0) ? 20 : 24);
        }
        if (l->search == 2) search_box();
        else if (l->search == 1)
            CLAY_AUTO_ID(button(TB_SEARCH, 0, l->bw, popup_is(POP_SEARCH))) { lay_glyph("search", 20, T.text); }
        if (l->taskview)
            CLAY_AUTO_ID(button(TB_TASKVIEW, 0, l->bw, popup_is(POP_TASKVIEW))) { lay_glyph("taskview", 20, T.text); }
        for (int i = 0; i < l->napps; i++) {
            const Entry *en = &entries[i];
            Clay_ElementDeclaration b = button(TB_APP, i, l->bw, en->active);
            if (en->nwin) b.layout.padding.bottom = 4; // room for the running mark
            CLAY_AUTO_ID(b) {
                if (!drag.active || strcmp(en->key, drag.key)) // else it is under the pointer
                    lay_app(en->app, en->key, ui_held(&ui, TB_APP, i) && !drag.active ? 20 : 24);
                if (en->nwin) running_mark(en);
            }
        }
        if (l->napps < nentries)
            CLAY_AUTO_ID(button(TB_MORE, 0, l->bw, false)) { lay_glyph("more", 20, T.text); }
    }
}

static const char *net_glyph(void) { return sys.net == 2 ? "wifi" : sys.net == 1 ? "ethernet" : "wifi-off"; }
static const char *vol_glyph(void)
{
    return !sys.has_volume || sys.muted || sys.volume < 0.01f ? "volume-mute" : sys.volume < 0.5f ? "volume-low" : "volume";
}

// Network, volume and battery are one button, as in Windows' system tray.
static void tray_button(void)
{
    bool battery = sys.battery >= 0;
    Clay_ElementDeclaration b = button(TB_TRAY, 0, battery ? 84 : 60, popup_is(POP_QUICK));
    b.layout.childGap = 8;
    CLAY_AUTO_ID(b) {
        lay_glyph(net_glyph(), 16, T.text);
        lay_glyph(vol_glyph(), 16, sys.has_volume ? T.text : T.text2);
        if (battery)
            lay_glyph(lay_str(TextFormat(sys.charging ? "charging-%d" : "battery-%d", (sys.battery + 5) / 10)), 16,
                      !sys.charging && sys.battery <= 20 ? T.danger : T.text);
    }
}

static void paint_badge(Rectangle r, const void *data)
{
    gfx_circle(r.x + r.width / 2, r.y + r.height / 2, 9, T.accent);
    gfx_text_center(FW_SEMIBOLD, 11, r, T.on_accent, data);
}

static void clock_button(bool show_date)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char hm[16], date[24];
    strftime(hm, sizeof hm, cfg.clock24 ? "%H:%M" : "%I:%M %p", &tm);
    strftime(date, sizeof date, "%d.%m.%Y", &tm);
    bool badge = nnotes || cfg.dnd;
    float width = (show_date ? (cfg.clock24 ? 80 : 84) : (cfg.clock24 ? 50 : 70)) + (badge ? 24 : 0);

    Clay_ElementDeclaration b = button(TB_CLOCK, 0, width, popup_is(POP_CENTER));
    b.layout.layoutDirection = TTB;
    b.layout.childAlignment = (Clay_ChildAlignment){ CLAY_ALIGN_X_RIGHT, CENTER_Y };
    b.layout.padding = (Clay_Padding){ 0, badge ? 32 : 8, 0, 0 };
    b.layout.childGap = 4;
    CLAY_AUTO_ID(b) {
        lay_text(FW_REGULAR, 12, T.text, hm);
        if (show_date) lay_text(FW_REGULAR, 12, T.text, date);
        if (badge) {
            Clay_FloatingElementConfig at = { .attachTo = CLAY_ATTACH_TO_PARENT,
                                              .attachPoints = { CLAY_ATTACH_POINT_RIGHT_CENTER,
                                                                CLAY_ATTACH_POINT_RIGHT_CENTER } };
            if (cfg.dnd) {
                at.offset = (Clay_Vector2){ -8, 0 };
                CLAY_AUTO_ID({ .floating = at }) { lay_glyph("bell-off", 16, T.text); }
            } else {
                at.offset = (Clay_Vector2){ -7, 0 };
                const char *n = lay_str(TextFormat("%d", nnotes > 9 ? 9 : nnotes));
                CLAY_AUTO_ID({ .layout.sizing = { FIXED(18), FIXED(18) }, .floating = at,
                               .custom = lay_decor((Decor){ .paint = paint_badge, .data = n }) }) {}
            }
        }
    }
}

// "EN", "RU", ...: the layout that typing uses now. As on Windows, it shows
// only when there is more than one to choose from.
static void layout_button(void)
{
    if (wl_layout_count() < 2) return;
    CLAY_AUTO_ID(button(TB_LAYOUT, 0, 36, false)) { lay_text(FW_REGULAR, 13, T.text, wl_layout_code()); }
    lay_space(FIXED(2), FIXED(0));
}

static void paint_desktop_strip(Rectangle r, const void *data)
{
    if (ui_hot(&ui, TB_DESKTOP, 0)) gfx_fill((Rectangle){ r.x + 1, r.y + 4, r.width - 1, r.height - 8 }, T.card_hover);
    gfx_fill((Rectangle){ r.x + 1, r.y + 16, 1, r.height - 32 }, T.stroke_strong);
}

// Layout indicator, tray, clock and the "show desktop" sliver.
static void right_island(const BarLayout *l, float height)
{
    CLAY(CLAY_ID("bar-right"), island(height, (Clay_Padding){ 6, 0, 0, 0 }, 0)) {
        layout_button();
        tray_button();
        lay_space(FIXED(2), FIXED(0));
        clock_button(l->date);
        lay_space(FIXED(4), FIXED(0));
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(8), FIXED(height) },
                       .custom = lay_decor((Decor){ .hit = TB_DESKTOP, .paint = paint_desktop_strip }) }) {}
    }
}

// Island widths for a candidate layout, as Clay sizes them.
static void measure(const BarLayout *l, float height, float *widgets, float *center, float *right)
{
    lay_begin(&ui, 8000, 200); // wide enough that nothing is squeezed
    CLAY_AUTO_ID({ .layout.childGap = 8 }) {
        widgets_island(l, height);
        center_island(l, height);
        right_island(l, height);
    }
    lay_compute();
    *widgets = l->widgets ? lay_rect(CLAY_ID("bar-widgets")).width : 0;
    *center = lay_rect(CLAY_ID("bar-center")).width;
    *right = lay_rect(CLAY_ID("bar-right")).width;
}

static BarLayout fit_bar(float width, float height, float *widgets, float *center, float *right)
{
    BarLayout l = { .search = cfg.show_search ? 1 : 0, .widgets = cfg.show_widgets ? 2 : 0, .bw = BTN_W,
                    .date = true, .taskview = cfg.show_taskview, .napps = nentries };
    for (int step = 0;; step++) {
        measure(&l, height, widgets, center, right);
        if (8 + (*widgets ? *widgets + 8 : 0) + *center + 8 + *right + 8 <= width) return l;
        switch (step) {
        case 0: if (l.search == 2) l.search = 1; break;
        case 1: if (l.widgets == 2) l.widgets = 1; break;
        case 2: l.bw = 40; break;
        case 3: l.date = false; break;
        case 4: l.bw = 36; break;
        case 5: l.taskview = false; break;
        default:
            if (l.napps <= 1) return l;
            l.napps--;
        }
    }
}

static void tooltip(const char *text, float cx, float island_y)
{
    if (!text || !*text) return;
    float w = fminf(gfx_text_w(FW_REGULAR, 12, text) + 24, 360);
    float x = cx - w / 2;
    if (x < 6) x = 6;
    if (x + w > bar->width - 6) x = bar->width - 6 - w;
    lay_begin(&ui, (float)bar->width, (float)bar->height);
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(w), FIXED(28) }, .padding = { 12, 8, 8, 0 } },
                   .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { x, island_y - 38 } },
                   .custom = lay_decor((Decor){ .radius = 7, .shadow = 8, .shadow_dy = 3,
                                                .shadow_color = gfx_fade(T.shadow, 0.7f), .glass = 1 }) }) {
        lay_label(FW_REGULAR, 12, T.text, text);
    }
    lay_end();
}

// The shortcut that switches layouts, from XKB_DEFAULT_OPTIONS.
static const char *layout_shortcut(void)
{
    static const struct {
        const char *option, *keys;
    } known[] = {
        { "grp:alt_shift_toggle", "Alt+Shift" },   { "grp:ctrl_shift_toggle", "Ctrl+Shift" },
        { "grp:win_space_toggle", "Super+Space" }, { "grp:alt_space_toggle", "Alt+Space" },
        { "grp:ctrl_alt_toggle", "Ctrl+Alt" },     { "grp:caps_toggle", "Caps Lock" },
        { "grp:shifts_toggle", "both Shift keys" },
    };
    const char *o = getenv("XKB_DEFAULT_OPTIONS");
    for (size_t i = 0; o && i < sizeof known / sizeof *known; i++)
        if (strstr(o, known[i].option)) return known[i].keys;
    return NULL;
}

static const char *tooltip_text(const BarLayout *l)
{
    static char buf[300];
    switch (ui.hover_id) {
    case TB_APP: {
        if (ui.hover_arg >= nentries) return NULL;
        Entry *en = &entries[ui.hover_arg];
        Toplevel *t = en->nwin == 1 ? toplevel_by_uid(en->uids[0]) : NULL;
        const char *name = en->app ? en->app->name : en->key;
        if (t && t->title[0]) return t->title;
        if (en->nwin <= 1) return name;
        snprintf(buf, sizeof buf, "%s — %d windows", name, en->nwin);
        return buf;
    }
    case TB_START: return "Start";
    case TB_SEARCH: return l->search == 1 ? "Search" : NULL;
    case TB_MORE: return "More apps";
    case TB_WIDGETS: return l->widgets == 1 ? "Widgets" : NULL;
    case TB_LAYOUT: {
        const char *keys = layout_shortcut();
        if (!keys) return wl_layout_name();
        snprintf(buf, sizeof buf, "%s · switch with %s", wl_layout_name(), keys);
        return buf;
    }
    case TB_TRAY:
        snprintf(buf, sizeof buf, "%s · %s", sys.net ? sys.net_name : "Offline",
                 sys.has_volume ? TextFormat("Volume %d%%", (int)lroundf(sys.volume * 100)) : "No audio device");
        return buf;
    case TB_CLOCK: {
        time_t now = time(NULL);
        strftime(buf, sizeof buf, "%A, %d %B %Y", localtime(&now));
        return buf;
    }
    case TB_DESKTOP: return "Show desktop";
    default: return NULL;
    }
}

static void bar_draw(Win *w)
{
    cur = w->user;
    if (toplevel_fullscreen_on_output(cur ? cur->output : NULL)) {
        Rectangle none = {0,0,0,0};
        win_input_region(w, &none, 0);
        w->shape_age = 0; /* shape once to empty/invisible */
        return;
    }
    collect();
    ui_reset(&ui);
    float W = (float)w->width, H = (float)w->height;
    ShellOutput out;
    float sh = screen_height;
    if (cur && shell_output_for(cur->output, &out)) sh = (float)out.h;
    gfx_set_origin(0, sh - H);
    bool floating = cfg.floating_taskbar;
    float ih = floating ? 50 : TASKBAR_H, iy = H - ih - (floating ? 8 : 0);
    float ww, cw, rw;
    BarLayout l = fit_bar(W, ih, &ww, &cw, &rw);
    nshown = l.napps;
    // The window in front stays on the bar.
    for (int i = nshown; i < nentries && nshown > 0; i++)
        if (entries[i].active) {
            Entry t = entries[i];
            entries[i] = entries[nshown - 1];
            entries[nshown - 1] = t;
        }

    // The apps are centred on the screen, but keep clear of the widgets and clock.
    float cx = roundf((W - cw) / 2);
    cx = fmaxf(ww ? ww + 16 : 8, fminf(cx, W - 8 - rw - 8 - cw));

    lay_begin(&ui, W, H);
    nislands = 0;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(W), FIXED(H) }, .padding = { 0, 0, 0, floating ? 8 : 0 },
                               .childAlignment.y = CLAY_ALIGN_Y_BOTTOM } }) {
        if (!floating) // one strip across the bottom, behind the islands
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(W + 4), FIXED(TASKBAR_H + 2) },
                           .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { -2, H - TASKBAR_H },
                                         .zIndex = -1 },
                           .custom = lay_decor((Decor){ .glass = 0.98f, .hit = TB_PANEL }) }) {}
        if (cfg.center_taskbar) {
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(cx), FIT }, .padding = { 8, 0, 0, 0 } } }) {
                widgets_island(&l, ih);
            }
            center_island(&l, ih);
            lay_space(GROW, FIXED(0));
        } else {
            lay_space(FIXED(8), FIXED(0));
            center_island(&l, ih);
            lay_space(GROW, FIXED(0));
            widgets_island(&l, ih);
            lay_space(FIXED(8), FIXED(0));
        }
        right_island(&l, ih);
        // Lets the screen corner reach "show desktop" when the bar is not floating.
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(8), FIXED(ih) },
                       .custom = lay_decor((Decor){ .hit = TB_DESKTOP }) }) {}
    }
    lay_end();

    for (int i = 0; i < nshown; i++) {
        const Hit *h = ui_hit_of(&ui, TB_APP, i);
        if (h) entries[i].x = h->r.x + h->r.width / 2;
    }
    if (drag.active) {
        Entry *en = entry_for(drag.key);
        if (en) apps_draw_icon(en->app, en->key, fmaxf(0, fminf(drag.x - 12, W - 24)), iy + (ih - 24) / 2 - 3, 24);
    }

    if (floating)
        win_input_region(w, islands, nislands);
    else {
        Rectangle full = { 0, iy, W, ih };
        win_input_region(w, &full, 1);
    }

    bool previews = ui.hover_id == TB_APP && ui.hover_arg < nentries && entries[ui.hover_arg].nwin;
    if (popup_kind() == POP_NONE && !ui.pressing && !previews && !preview_visible()) {
        const Hit *h = ui_hit_of(&ui, ui.hover_id, ui.hover_arg);
        const char *tip = h ? tooltip_text(&l) : NULL;
        double age = now_s() - hover_since;
        if (tip && age < 2.5) {
            float tx = ui.hover_id == TB_WIDGETS ? 0 : ui.hover_id == TB_DESKTOP ? W : h->r.x + h->r.width / 2;
            tooltip(tip, tx, iy);
        }
    }
}

/* ---------------------------------------------------------------- actions */

static int by_focus(int uid)
{
    Toplevel *t = toplevel_by_uid(uid);
    return t ? (int)t->focus_seq : 0;
}

static void activate_entry(Entry *en)
{
    if (!en->nwin) {
        if (en->app) { shell_note_launch(); apps_launch(en->app); }
        return;
    }
    int active = -1;
    for (int i = 0; i < en->nwin; i++) {
        Toplevel *t = toplevel_by_uid(en->uids[i]);
        if (t && t->activated && !t->minimized) active = i;
    }
    Toplevel *t;
    if (active >= 0 && en->nwin == 1) {
        t = toplevel_by_uid(en->uids[0]);
        if (t) toplevel_minimize(t);
    } else if (active >= 0) {
        t = toplevel_by_uid(en->uids[(active + 1) % en->nwin]);
        if (t) toplevel_activate(t);
    } else {
        int best = 0;
        for (int i = 1; i < en->nwin; i++)
            if (by_focus(en->uids[i]) > by_focus(en->uids[best])) best = i;
        t = toplevel_by_uid(en->uids[best]);
        if (t) toplevel_activate(t);
    }
}

enum { M_PIN = 1, M_UNPIN, M_NEW, M_CLOSE, M_FILES, M_TERMINAL, M_TASKMGR, M_SETTINGS, M_SLEEP, M_RESTART,
       M_SHUTDOWN, M_SIGNOUT, M_LOCK, M_SHOWDESK, M_SYSTEM, M_SEARCH, M_RUN, M_POWER, M_ICON, M_OVERFLOW = 100 };

static char hidden_keys[16][128]; // entries listed in the overflow menu

static float quick_x; // where the Win+X menu opens

static void menu_action(int id);

// "Shut down or sign out" in the Win+X menu.
static void power_submenu(void)
{
    MenuItem m[] = {
        { "Sign out", "logout", NULL, M_SIGNOUT, 'i', .disabled = !shell_power_available("signout") },
        { "Sleep", "sleep", NULL, M_SLEEP, 's', .disabled = !shell_power_available("sleep") },
        { "Shut down", "power", NULL, M_SHUTDOWN, 'u', .disabled = !shell_power_available("shutdown") },
        { "Restart", "restart", NULL, M_RESTART, 'r', .disabled = !shell_power_available("restart") },
    };
    menu_show(quick_x, 100000, m, sizeof m / sizeof m[0], menu_action);
}

static void menu_action(int id)
{
    collect();
    if (id >= M_OVERFLOW) {
        Entry *hidden = entry_for(hidden_keys[id - M_OVERFLOW]);
        if (hidden) activate_entry(hidden);
        taskbar_redraw();
        return;
    }
    Entry *en = entry_for(menu_app);
    switch (id) {
    case M_PIN: config_set_pinned(menu_app, true); config_save(); break;
    case M_UNPIN:
        config_set_pinned(menu_app, false);
        for (size_t i = 0; i < sizeof browser_ids / sizeof *browser_ids; i++)
            if (!strcmp(browser_ids[i], menu_app)) config_set_pinned("winlose-browser", false);
        config_save();
        break;
    case M_ICON:
        if (en && en->app) {
            char key[160];
            snprintf(key, sizeof key, "app:%s", en->app->id);
            icons_choose(key);
        }
        break;
    case M_NEW:
        if (en && en->app) { shell_note_launch(); apps_launch(en->app); }
        break;
    case M_CLOSE:
        if (en)
            for (int i = 0; i < en->nwin; i++) {
                Toplevel *t = toplevel_by_uid(en->uids[i]);
                if (t) toplevel_close(t);
            }
        break;
    case M_FILES: shell_launch("winlose-files"); break;
    case M_TERMINAL: shell_launch("winlose-terminal"); break;
    case M_TASKMGR: shell_launch("winlose-monitor"); break;
    case M_SETTINGS: shell_launch("winlose-settings"); break;
    case M_LOCK: shell_power("lock"); break;
    case M_SLEEP: shell_power("sleep"); break;
    case M_RESTART: shell_power("restart"); break;
    case M_SHUTDOWN: shell_power("shutdown"); break;
    case M_SIGNOUT: shell_power("signout"); break;
    case M_SHOWDESK: toplevel_show_desktop(); break;
    case M_SYSTEM: spawn("exec winlose-app settings about"); break;
    case M_SEARCH: popup_open(POP_SEARCH); break;
    case M_RUN: popup_open(POP_RUN); break;
    case M_POWER: power_submenu(); break;
    }
    taskbar_redraw();
}

static void app_menu(int i)
{
    Entry *en = &entries[i];
    menu_entry = i;
    str_copy(menu_app, sizeof menu_app, en->key);
    MenuItem m[8];
    int n = 0;
    m[n++] = (MenuItem){ en->app ? en->app->name : en->key, NULL, NULL, 0, .disabled = true };
    m[n++] = (MenuItem){ .separator = true };
    if (en->app) {
        m[n++] = (MenuItem){ "New window", "plus", NULL, M_NEW };
        bool pinned = en->pinned;
        m[n++] = pinned ? (MenuItem){ "Unpin from taskbar", "unpin", NULL, M_UNPIN }
                        : (MenuItem){ "Pin to taskbar", "pin", NULL, M_PIN };
        m[n++] = (MenuItem){ "Change icon…", "image", NULL, M_ICON };
    }
    if (en->nwin)
        m[n++] = (MenuItem){ en->nwin > 1 ? "Close all windows" : "Close window", "close", NULL, M_CLOSE,
                             .danger = true };
    menu_show(en->x - 110, 100000, m, n, menu_action);
}

static void overflow_icon(int id, float x, float y, float size)
{
    Entry *en = entry_for(hidden_keys[id - M_OVERFLOW]);
    if (en) apps_draw_icon(en->app, en->key, x, y, size);
}

static void overflow_menu(float x)
{
    MenuItem m[16];
    int n = 0;
    for (int i = nshown; i < nentries && n < 16; i++, n++) {
        Entry *en = &entries[i];
        str_copy(hidden_keys[n], sizeof hidden_keys[n], en->key);
        m[n] = (MenuItem){ en->app ? en->app->name : en->key, NULL, en->nwin ? "Open" : NULL, M_OVERFLOW + n, .icon = overflow_icon };
    }
    menu_show(x - 100, 100000, m, n, menu_action);
}

// Win+X, or a right click on Start.
static void quicklink_at(float x)
{
    quick_x = x;
    MenuItem m[] = {
        { "System", "info", NULL, M_SYSTEM, 'y' },
        { "Terminal", "terminal", NULL, M_TERMINAL, 'i' },
        { "Task Manager", "cpu", NULL, M_TASKMGR, 't' },
        { "Settings", "gear", NULL, M_SETTINGS, 'n' },
        { "Files", "folder", NULL, M_FILES, 'e' },
        { "Search", "search", NULL, M_SEARCH, 's' },
        { "Run", "external", NULL, M_RUN, 'r' },
        { .separator = true },
        { "Shut down or sign out", "power", "›", M_POWER, 'u' },
        { "Desktop", "monitor", NULL, M_SHOWDESK, 'd' },
    };
    menu_show(x, 100000, m, sizeof m / sizeof m[0], menu_action);
}

void taskbar_quicklink(void)
{
    popup_close();
    if (!cur) cur = bars;
    const Hit *h = (cur && cur->win) ? ui_hit_of(&ui, TB_START, 0) : NULL;
    quicklink_at(h ? h->r.x : 8);
}

void taskbar_activate(int n)
{
    collect();
    if (n < 1 || n > nentries) return;
    popup_close();
    activate_entry(&entries[n - 1]);
    taskbar_redraw();
}

void taskbar_new_window(int n)
{
    collect();
    if (n < 1 || n > nentries || !entries[n - 1].app) return;
    popup_close();
    shell_note_launch();
    apps_launch(entries[n - 1].app);
}

static void bar_event(Win *w, const Event *e)
{
    cur = w->user;
    shell_set_active_output(cur ? cur->output : NULL);
    if (e->type == EV_CONFIGURE) return;
    if (e->type == EV_KEY && (e->sym == 0xffeb || e->sym == 0xffec)) {
        popup_toggle(POP_START);
        win_redraw(w);
        return;
    }
    if (e->type == EV_CLOSE) {
        for (Bar **pp = &bars; *pp; pp = &(*pp)->next)
            if (*pp == cur) { *pp = cur->next; break; }
        win_destroy(w);
        free(cur);
        cur = bars;
        return;
    }
    if (e->type == EV_SCROLL && e->scroll && ui.hover_id == TB_TRAY && sys.has_volume) {
        float v = sys.volume + (e->scroll < 0 ? 0.05f : -0.05f);
        sys_set_volume(v < 0 ? 0 : v > 1 ? 1 : v);
        win_redraw(w);
        return;
    }
    Hit h;
    UiResult r = ui_input(&ui, e, &h);
    // Dragging a button along the bar moves it, as on Windows 11.
    if (e->type == EV_MOTION && drag.armed && !drag.active && fabsf(e->x - drag.start) > 6) {
        drag.active = true;
        preview_hide();
    }
    if (e->type == EV_MOTION && drag.active) {
        drag.x = e->x;
        drag_to();
        win_redraw(w);
        return;
    }
    if (e->type == EV_RELEASE && e->button == MOUSE_BTN_LEFT) {
        bool moved = drag.active;
        drag.armed = drag.active = false;
        if (moved) {
            save_order();
            win_redraw(w);
            return;
        }
    }
    if (e->type == EV_ENTER || e->type == EV_MOTION || e->type == EV_LEAVE) hover_preview();
    if ((e->type == EV_ENTER || e->type == EV_MOTION) && h.id == TB_SEARCH && popup_kind() != POP_SEARCH) {
        preview_hide();
        popup_open(POP_SEARCH);
        win_redraw(w);
        return;
    }
    if (r == UI_NONE) return;
    win_redraw(w);
    if (r == UI_PRESS || r == UI_CONTEXT) {
        preview_hide();
        if (h.id == TB_APP && h.arg < nentries) {
            str_copy(clicked, sizeof clicked, entries[h.arg].key);
            if (r == UI_PRESS) {
                drag.armed = true;
                drag.start = e->x;
                str_copy(drag.key, sizeof drag.key, entries[h.arg].key);
            }
        }
    }
    if (r == UI_CONTEXT) {
        popup_close();
        if (h.id == TB_APP && h.arg < nentries) app_menu(h.arg);
        else if (h.id == TB_START) quicklink_at(h.r.x);
        else if (h.id == TB_PANEL) {
            MenuItem m[] = {
                { "Task Manager", "cpu", NULL, M_TASKMGR },
                { "Taskbar settings", "gear", NULL, M_SETTINGS },
                { "Show desktop", "monitor", NULL, M_SHOWDESK },
            };
            menu_show(e->x - 100, 100000, m, 3, menu_action);
        }
        return;
    }
    if (r == UI_PRESS && popup_kind() == POP_MENU) popup_close();
    if (r != UI_CLICK) return;
    switch (h.id) {
    case TB_START: popup_toggle(POP_START); break;
    case TB_MORE: overflow_menu(h.r.x); break;
    case TB_SEARCH: popup_toggle(POP_SEARCH); break;
    case TB_TASKVIEW: popup_toggle(POP_TASKVIEW); break;
    case TB_TRAY: popup_toggle(POP_QUICK); break;
    case TB_CLOCK: popup_toggle(POP_CENTER); break;
    case TB_WIDGETS: popup_toggle(POP_WIDGETS); break;
    case TB_DESKTOP:
        popup_close();
        toplevel_show_desktop();
        break;
    case TB_APP:
        popup_close();
        if (h.arg < nentries) activate_entry(&entries[h.arg]);
        break;
    case TB_PANEL:
    case TB_LAYOUT:
        popup_close();
        break;
    }
}

static void taskbar_create_for(struct wl_output *output)
{
    Bar *b = calloc(1, sizeof *b);
    b->output = output;
    b->next = bars;
    bars = b;
    cur = b;
    LayerDesc d = {
        .ns = "winlose-taskbar",
        .layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        .anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                  ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
        .height = TASKBAR_SURFACE_H,
        .exclusive_zone = TASKBAR_ZONE,
        .output = output,
    };
    b->win = win_layer(&d);
    if (!b->win) { bars = b->next; free(b); cur = bars; return; }
    b->win->user = b;
    b->win->draw = bar_draw;
    b->win->event = bar_event;
}

void taskbar_init(void)
{
    ShellOutput outs[16];
    int n = shell_outputs(outs, 16);
    if (n <= 0) {
        taskbar_create_for(NULL);
    } else {
        for (int i = n - 1; i >= 0; i--) taskbar_create_for(outs[i].handle);
    }
    wl_layout_hook = taskbar_redraw;
}

void taskbar_recreate(void)
{
    while (bars) {
        Bar *next = bars->next;
        if (bars->win) win_destroy(bars->win);
        free(bars);
        bars = next;
    }
    cur = NULL;
    taskbar_init();
}

void taskbar_add_output(struct wl_output *output)
{
    for (Bar *b = bars; b; b = b->next) if (b->output == output) return;
    taskbar_create_for(output);
}

void taskbar_remove_output(struct wl_output *output)
{
    for (Bar **pp = &bars; *pp; pp = &(*pp)->next) {
        if ((*pp)->output == output) {
            Bar *b = *pp;
            *pp = b->next;
            if (b->win) win_destroy(b->win);
            if (cur == b) cur = bars;
            free(b);
            return;
        }
    }
}
