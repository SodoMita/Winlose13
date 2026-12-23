#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "shell.h"
#include "../pins.h"
#include "../recent.h"

enum { TB_START = 10, TB_SEARCH, TB_TASKVIEW, TB_APP, TB_TRAY, TB_CLOCK, TB_BELL, TB_WIDGETS, TB_DESKTOP, TB_PANEL, TB_MORE,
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

#define MAX_JUMPS 8
#define MAX_TASKS 8
static char jumps[MAX_JUMPS][1024];
static int njumps;
static AppAction tasks[MAX_TASKS];
static int ntasks;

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

static void hover_preview(float mx)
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
        preview_over(entries[i].key, entries[i].uids, entries[i].nwin, mx, cur ? cur->output : NULL);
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
    if (cfg.floating_taskbar) {
        if (wl_is_x11()) {
            Color fill = T.panel;
            fill.a = 255;
            d = (Decor){ .hit = TB_PANEL, .radius = 8, .fill = fill, .border = 1, .line = T.stroke };
        } else
            d = (Decor){ .hit = TB_PANEL, .radius = 8, .glass = 0.97f };
    }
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
                    lay_label(FW_MEDIUM, 12, T.text, TextFormat(_("CPU %d%%"), (int)lroundf(sys.cpu * 100)));
                    char used[16];
                    fmt_number(used, sizeof used, 1, sys.mem_used_gb);
                    lay_label(FW_REGULAR, 11.5f, T.text2, TextFormat(_("%s GB"), used));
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
            lay_text(FW_REGULAR, 14, T.text2, _("Search"));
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
    char hm[64], date[80] = "";
    fmt_time(hm, sizeof hm, &tm, cfg.clock24, cfg.clock_seconds);

    bool show = show_date && cfg.clock_date;
    if (show) {
        long long year = (long long)tm.tm_year + 1900 + cfg.clock_year_offset;
        struct tm dm = tm;
        bool big = year < -1900 || year > 8000;
        if (!big) dm.tm_year = (int)(year - 1900);
        if (cfg.clock_date_format[0] && !big) fmt_date(date, sizeof date, cfg.clock_date_format, &dm);
        else if (!cfg.clock_date_format[0] && !big) fmt_date(date, sizeof date, tr_c("taskbar date", "%d.%m.%Y"), &dm);
        else snprintf(date, sizeof date, "%02d.%02d.%lld", tm.tm_mday, tm.tm_mon + 1, year);
        if (cfg.clock_show_era && cfg.clock_era[0]) {
            size_t l = strlen(date);
            snprintf(date + l, sizeof date - l, " %s", cfg.clock_era);
        }
    }

    float tw = show ? gfx_text_w(FW_REGULAR, 12, date) : 0;
    float hw = gfx_text_w(FW_REGULAR, 12, hm);
    float width = fmaxf(hw, tw) + 16;
    if (width < 50) width = 50;

    Clay_ElementDeclaration b = button(TB_CLOCK, 0, width, popup_is(POP_CALENDAR));
    b.layout.layoutDirection = TTB;
    b.layout.childAlignment = (Clay_ChildAlignment){ CLAY_ALIGN_X_RIGHT, CENTER_Y };
    b.layout.padding = (Clay_Padding){ 0, 8, 0, 0 };
    b.layout.childGap = 4;
    CLAY_AUTO_ID(b) {
        lay_text(FW_REGULAR, 12, T.text, hm);
        if (show) lay_text(FW_REGULAR, 12, T.text, date);
    }
}

// Notifications are opened from the bell, like the tray in Windows 11.
static void bell_button(void)
{
    if (nnotes <= 0) return;
    Clay_ElementDeclaration b = button(TB_BELL, 0, 40, popup_is(POP_CENTER));
    b.layout.childGap = 0;
    CLAY_AUTO_ID(b) {
        if (cfg.dnd) {
            lay_glyph("bell-off", 16, T.text);
        } else {
            lay_glyph("bell", 16, T.text);
            Clay_FloatingElementConfig at = { .attachTo = CLAY_ATTACH_TO_PARENT,
                                              .offset = { -4, 6 },
                                              .attachPoints = { CLAY_ATTACH_POINT_RIGHT_TOP,
                                                                CLAY_ATTACH_POINT_RIGHT_TOP } };
            const char *n = lay_str(TextFormat("%d", nnotes > 9 ? 9 : nnotes));
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(18), FIXED(18) }, .floating = at,
                           .custom = lay_decor((Decor){ .paint = paint_badge, .data = n }) }) {}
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

// Layout indicator, tray, clock, bell and the "show desktop" sliver.
static void right_island(const BarLayout *l, float height)
{
    CLAY(CLAY_ID("bar-right"), island(height, (Clay_Padding){ 6, 0, 0, 0 }, 0)) {
        layout_button();
        tray_button();
        lay_space(FIXED(2), FIXED(0));
        clock_button(l->date);
        bell_button();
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
    Decor td = { .radius = 7, .glass = 1 };
    if (wl_is_x11()) { Color fill = T.panel; fill.a = 255; td.glass = 0; td.fill = fill; td.border = 1; td.line = T.stroke; }
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(w), FIXED(28) }, .padding = { 12, 8, 8, 0 } },
                   .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { x, island_y - 38 } },
                   .custom = lay_decor(td) }) {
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
        { "grp:shifts_toggle", N_("both Shift keys") },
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
        snprintf(buf, sizeof buf, tr_n("%s — %d window", "%s — %d windows", en->nwin), name, en->nwin);
        return buf;
    }
    case TB_START: return _("Start");
    case TB_SEARCH: return l->search == 1 ? _("Search") : NULL;
    case TB_MORE: return _("More apps");
    case TB_WIDGETS: return l->widgets == 1 ? _("Widgets") : NULL;
    case TB_LAYOUT: {
        const char *keys = layout_shortcut();
        if (!keys) return wl_layout_name();
        // i18n: a keyboard layout and the keys that change it
        snprintf(buf, sizeof buf, _("%s · switch with %s"), wl_layout_name(), _(keys));
        return buf;
    }
    case TB_TRAY:
        snprintf(buf, sizeof buf, "%s · %s", sys.net ? sys.net_name : _("Offline"),
                 sys.has_volume ? TextFormat(_("Volume %d%%"), (int)lroundf(sys.volume * 100)) : _("No audio device"));
        return buf;
    case TB_CLOCK: {
        time_t now = time(NULL);
        fmt_date(buf, sizeof buf, tr_c("long date", "%A, %d %B %Y"), localtime(&now));
        return buf;
    }
    case TB_DESKTOP: return _("Show desktop");
    default: return NULL;
    }
}

static void bar_draw(Win *w)
{
    cur = w->user;
    struct wl_output *wlout = cur ? cur->output : NULL;
    bool popup_here = popup_kind() != POP_NONE && popup_output_handle() == wlout;
    if (toplevel_fullscreen_on_output(wlout) && !popup_here) {
        Rectangle none = {0,0,0,0};
        win_input_region(w, &none, 0);
        w->shape_age = 0; /* shape once to empty/invisible */
        return;
    }
    bool hard_edges = wl_is_x11();
    if (hard_edges) gfx_set_hard_edges(true);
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
    if (hard_edges) gfx_set_hard_edges(false);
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
    if (active >= 0) {
        t = toplevel_by_uid(en->uids[active]);
        if (t) toplevel_minimize(t);
    } else {
        int best = 0;
        for (int i = 1; i < en->nwin; i++)
            if (by_focus(en->uids[i]) > by_focus(en->uids[best])) best = i;
        t = toplevel_by_uid(en->uids[best]);
        if (t) {
            Toplevel *focused = toplevel_last_focused();
            if (focused && focused == t)
                toplevel_minimize(t);
            else
                toplevel_activate(t);
        }
    }
}

enum { M_PIN = 1, M_UNPIN, M_NEW, M_CLOSE, M_FILES, M_TERMINAL, M_TASKMGR, M_SETTINGS, M_SLEEP, M_RESTART,
       M_SHUTDOWN, M_SIGNOUT, M_LOCK, M_SHOWDESK, M_SYSTEM, M_SEARCH, M_RUN, M_POWER, M_ICON, M_RESTART_SHELL,
       M_PIN_START, M_UNPIN_START, M_ADMIN, M_LOCATION, M_UNINSTALL, M_CLOCK_COPY, M_CLOCK_COPY_DATE, M_CLOCK_COPY_TIME, M_CLOCK_24H, M_CLOCK_SECONDS, M_CLOCK_DATE, M_CLOCK_ERA, M_CLOCK_ERA_OFF, M_CLOCK_SETTINGS,
    M_NOTIF_DND, M_NOTIF_CLEAR, M_NOTIF_SETTINGS,
       M_OVERFLOW = 100, M_JUMP = 200, M_TASK = 300, M_ERA = 400 };

static void without_field_codes(const char *exec, char *out, size_t n)
{
    size_t j = 0;
    for (const char *p = exec; *p && j + 1 < n; p++) {
        if (*p == '%' && p[1]) { p++; continue; }
        out[j++] = *p;
    }
    out[j] = 0;
}

static void run_as_admin_app(const App *a)
{
    char exec[600], q[800], cmd[1200];
    without_field_codes(a->exec, exec, sizeof exec);
    shell_quote(q, sizeof q, exec);
    const char *sudo =
        "sudo --preserve-env=WAYLAND_DISPLAY,XDG_RUNTIME_DIR,DISPLAY,XAUTHORITY sh -c \"$0\"";
    if (!strcmp(a->id, "winlose-terminal") || strstr(a->categories, "TerminalEmulator")) sudo = "sudo -i";
    else if (a->terminal) sudo = "sudo sh -c \"$0\"";
    char msg[200];
    shell_quote(msg, sizeof msg, _("Press Enter to close."));
    snprintf(cmd, sizeof cmd, "exec winlose-terminal -e sh -c '%s || { printf \"\\n%%s\" \"$1\"; read -r _; }' %s %s",
             sudo, q, msg);
    spawn(cmd);
}

static void open_location_app(const App *a)
{
    char dir[1400];
    const char *slash = strrchr(a->path, '/');
    snprintf(dir, sizeof dir, "%.*s", slash ? (int)(slash - a->path) : 1, slash ? a->path : "/");
    char q[2900], cmd[3000];
    shell_quote(q, sizeof q, dir[0] ? dir : "/");
    snprintf(cmd, sizeof cmd, "exec winlose-app files %s", q);
    spawn(cmd);
}

static bool opened_by(const Recent *r, const App *a)
{
    if (!strcasecmp(r->app, a->id) || !strcasecmp(r->app, a->name)) return true;
    const char *exec = a->exec + strspn(a->exec, "\"'");
    size_t n = strcspn(exec, " \"'");
    const char *base = exec;
    for (const char *p = exec; p < exec + n; p++)
        if (*p == '/') base = p + 1;
    return strlen(r->app) == (size_t)(exec + n - base) && !strncasecmp(r->app, base, exec + n - base);
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s && s[1] ? s + 1 : path;
}

static void build_jumps(const App *a)
{
    njumps = 0;
    ntasks = apps_actions(a, tasks, MAX_TASKS);
    if (!cfg.start_recent_files) return;
    Recent recs[128];
    int n = recent_files(recs, 128);
    for (int i = 0; i < n && njumps < MAX_JUMPS; i++) {
        if (!opened_by(&recs[i], a)) continue;
        bool again = false;
        for (int k = 0; k < njumps; k++) again |= !strcmp(jumps[k], recs[i].path);
        if (!again) str_copy(jumps[njumps++], sizeof jumps[0], recs[i].path);
    }
}

static char hidden_keys[16][128]; // entries listed in the overflow menu

static float quick_x; // where the Win+X menu opens

static void menu_action(int id);

static const struct { const char *name; long long offset; const char *label; } era_presets[] = {
    { N_("Anno Domini (AD)"), 0, "AD" },
    { N_("Ab urbe condita (Rome)"), 753, "AUC" },
    { N_("Byzantine era"), 5508, "AM" },
    { N_("Reiwa era"), -2018, "R" },
    { N_("Hebrew calendar"), 3760, "HE" },
    { N_("Islamic calendar (Hijri)"), -579, "AH" },
    { N_("Persian calendar (Solar Hijri)"), -622, "SH" },
    { N_("Buddhist calendar (Thai)"), 543, "BE" },
    { N_("Ethiopian calendar"), -8, "EC" },
    { N_("Coptic calendar"), -284, "Coptic" },
    { N_("Bahá'í calendar"), -1844, "B.E." },
    { N_("Vikram Samvat"), 57, "VS" },
    { N_("Saka era"), -78, "Saka" },
    { N_("Kali Yuga"), 3102, "KY" },
    { N_("Nanakshahi calendar"), -1468, "NS" },
    { N_("Seleucid era"), 311, "SE" },
    { N_("Armenian calendar"), -551, "AMT" },
    { N_("French Republican calendar"), -1792, "An" },
    { N_("Masonic era (Anno Lucis)"), 4000, "AL" },
    { N_("Dangi calendar"), 2333, "Dangi" },
    { N_("Minguo calendar"), -1911, "Minguo" },
    { N_("Juche era"), -1911, "Juche" },
    { N_("Bengali calendar"), -594, "BS" },
    { N_("Malayalam calendar (Kollam)"), -825, "KE" },
    { N_("Burmese calendar"), -638, "ME" },
    { N_("Holocene calendar"), 10000, "Holo" },
    { N_("Unix epoch"), -1970, "Unix" },
    { N_("Discordian calendar (YOLD)"), 1166, "YOLD" },
    { N_("Assyrian calendar"), 4750, "AE" },
    { N_("First Olympiad (776 BC)"), 776, "Olympiad" },
    { N_("Roman Republic (509 BC)"), 509, "Republic" },
    { N_("Fall of the Western Roman Empire"), -476, "Rome" },
    { N_("Big Bang"), 13787000000LL, "BB" },
    { N_("Formation of the Solar System"), 4567000000LL, "SS" },
    { N_("Formation of Earth"), 4540000000LL, "Earth" },
    { N_("Formation of the Moon"), 4510000000LL, "Moon" },
    { N_("Cambrian explosion"), 538800000LL, "Cambrian" },
    { N_("Permian–Triassic extinction"), 251900000LL, "P-T" },
    { N_("Chicxulub impact (K-Pg)"), 66043000LL, "K-Pg" },
    { N_("Tunguska event"), -1908, "Tunguska" },
    { N_("Supernova 1054 (Crab Nebula)"), -1054, "SN1054" },
    { N_("Supernova 1572 (Tycho)"), -1572, "SN1572" },
    { N_("Supernova 1604 (Kepler)"), -1604, "SN1604" },
};

static void clock_era_menu(void)
{
    MenuItem m[64];
    int n = 0;
    m[n++] = (MenuItem){ tr_c("era", "None"), !cfg.clock_show_era ? "check" : NULL, NULL, M_CLOCK_ERA_OFF };
    m[n++] = (MenuItem){ .separator = true };
    for (int i = 0; i < (int)(sizeof era_presets / sizeof era_presets[0]) && n < 63; i++) {
        bool on = cfg.clock_show_era && cfg.clock_year_offset == era_presets[i].offset &&
                  !strcmp(cfg.clock_era, era_presets[i].label);
        m[n++] = (MenuItem){ _(era_presets[i].name), on ? "check" : NULL, NULL, M_ERA + i };
    }
    menu_show(quick_x, 100000, m, n, menu_action);
}

// "Shut down or sign out" in the Win+X menu.
static void power_submenu(void)
{
    MenuItem m[] = {
        { _("Sign out"), "logout", NULL, M_SIGNOUT, 'i', .disabled = !shell_power_available("signout") },
        { _("Sleep"), "sleep", NULL, M_SLEEP, 's', .disabled = !shell_power_available("sleep") },
        { _("Shut down"), "power", NULL, M_SHUTDOWN, 'u', .disabled = !shell_power_available("shutdown") },
        { _("Restart"), "restart", NULL, M_RESTART, 'r', .disabled = !shell_power_available("restart") },
        { _("Restart shell"), "refresh", NULL, M_RESTART_SHELL, 'e' },
    };
    menu_show(quick_x, 100000, m, sizeof m / sizeof m[0], menu_action);
}

static void menu_action(int id)
{
    collect();
    if (id >= M_ERA && id < M_ERA + (int)(sizeof era_presets / sizeof era_presets[0])) {
        int i = id - M_ERA;
        cfg.clock_show_era = true;
        cfg.clock_year_offset = era_presets[i].offset;
        str_copy(cfg.clock_era, sizeof cfg.clock_era, era_presets[i].label);
        config_save();
        taskbar_redraw();
        return;
    }
    if (id >= M_TASK && id < M_TASK + MAX_TASKS) {
        Entry *en = entry_for(menu_app);
        if (en && en->app && id - M_TASK < ntasks) apps_run(en->app, tasks[id - M_TASK].exec);
        taskbar_redraw();
        return;
    }
    if (id >= M_JUMP && id < M_JUMP + MAX_JUMPS) {
        Entry *en = entry_for(menu_app);
        if (en && en->app && id - M_JUMP < njumps) {
            char path[1024];
            str_copy(path, sizeof path, jumps[id - M_JUMP]);
            apps_open(en->app, path);
        }
        taskbar_redraw();
        return;
    }
    if (id >= M_OVERFLOW && id < M_JUMP) {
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
    case M_PIN_START:
        if (en && en->app) { pins_add('a', en->app->id, NULL); pins_save(); }
        break;
    case M_UNPIN_START: {
        int kid = -1, at = pins_find('a', menu_app, &kid);
        if (at >= 0) { pins_remove(at, kid); pins_save(); }
        break;
    }
    case M_ADMIN:
        if (en && en->app) run_as_admin_app(en->app);
        break;
    case M_LOCATION:
        if (en && en->app) open_location_app(en->app);
        break;
    case M_UNINSTALL:
        if (en && en->app && strncmp(en->app->id, "winlose-", 8) != 0) {
            char f[800], n[300], cmd[1200];
            shell_quote(f, sizeof f, en->app->path);
            shell_quote(n, sizeof n, en->app->name);
            snprintf(cmd, sizeof cmd, "exec winlose-terminal -e winlose-uninstall %s %s", f, n);
            spawn(cmd);
        }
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
    case M_CLOCK_COPY:
    case M_CLOCK_COPY_DATE:
    case M_CLOCK_COPY_TIME: {
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        char hm[64], date[80] = "", out[160];
        fmt_time(hm, sizeof hm, &tm, cfg.clock24, cfg.clock_seconds);
        long long year = (long long)tm.tm_year + 1900 + cfg.clock_year_offset;
        struct tm dm = tm;
        bool big = year < -1900 || year > 8000;
        if (!big) dm.tm_year = (int)(year - 1900);
        if (cfg.clock_date_format[0] && !big) fmt_date(date, sizeof date, cfg.clock_date_format, &dm);
        else if (!cfg.clock_date_format[0] && !big) fmt_date(date, sizeof date, tr_c("short date", "%Y-%m-%d"), &dm);
        else snprintf(date, sizeof date, "%02d.%02d.%lld", tm.tm_mday, tm.tm_mon + 1, year);
        if (cfg.clock_show_era && cfg.clock_era[0]) {
            size_t l = strlen(date);
            snprintf(date + l, sizeof date - l, " %s", cfg.clock_era);
        }
        if (id == M_CLOCK_COPY_DATE) str_copy(out, sizeof out, date);
        else if (id == M_CLOCK_COPY_TIME) str_copy(out, sizeof out, hm);
        else snprintf(out, sizeof out, "%s %s", date, hm);
        wl_copy(out);
        break;
    }
    case M_CLOCK_24H: cfg.clock24 = !cfg.clock24; config_save(); break;
    case M_CLOCK_SECONDS: cfg.clock_seconds = !cfg.clock_seconds; config_save(); break;
    case M_CLOCK_DATE: cfg.clock_date = !cfg.clock_date; config_save(); break;
    case M_CLOCK_ERA: clock_era_menu(); return;
    case M_CLOCK_ERA_OFF: cfg.clock_show_era = false; cfg.clock_year_offset = 0; cfg.clock_era[0] = 0; config_save(); break;
    case M_CLOCK_SETTINGS: spawn("exec winlose-app settings taskbar"); break;
    case M_NOTIF_DND: cfg.dnd = !cfg.dnd; config_save(); toasts_update(); break;
    case M_NOTIF_CLEAR: note_clear(); break;
    case M_NOTIF_SETTINGS: spawn("exec winlose-app settings notifications"); break;
    case M_LOCK: shell_power("lock"); break;
    case M_SLEEP: shell_power("sleep"); break;
    case M_RESTART: shell_power("restart"); break;
    case M_RESTART_SHELL: shell_power("restart-shell"); break;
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

static void app_menu(int i, float x)
{
    Entry *en = &entries[i];
    menu_entry = i;
    str_copy(menu_app, sizeof menu_app, en->key);
    njumps = ntasks = 0;
    if (en->app) build_jumps(en->app);

    MenuItem m[32];
    int n = 0;
    m[n++] = (MenuItem){ en->app ? en->app->name : en->key, NULL, NULL, 0, .disabled = true };
    if (en->app && (njumps || ntasks)) {
        if (njumps) {
            m[n++] = (MenuItem){ .separator = true };
            m[n++] = (MenuItem){ _("Recent"), NULL, NULL, 0, .disabled = true };
            for (int k = 0; k < njumps && n < 30; k++)
                m[n++] = (MenuItem){ base_name(jumps[k]), "document", NULL, M_JUMP + k };
        }
        if (ntasks) {
            m[n++] = (MenuItem){ .separator = true };
            m[n++] = (MenuItem){ _("Tasks"), NULL, NULL, 0, .disabled = true };
            for (int k = 0; k < ntasks && n < 30; k++)
                m[n++] = (MenuItem){ tasks[k].name, "external", NULL, M_TASK + k };
        }
    }
    m[n++] = (MenuItem){ .separator = true };
    if (en->app) {
        m[n++] = (MenuItem){ _("Run as administrator"), "shield", NULL, M_ADMIN };
        bool pinned = en->pinned;
        m[n++] = pinned ? (MenuItem){ _("Unpin from taskbar"), "unpin", NULL, M_UNPIN }
                        : (MenuItem){ _("Pin to taskbar"), "pin", NULL, M_PIN };
        bool start_pinned = pins_find('a', en->app->id, NULL) >= 0;
        m[n++] = start_pinned ? (MenuItem){ _("Unpin from Start"), "unpin", NULL, M_UNPIN_START }
                              : (MenuItem){ _("Pin to Start"), "pin", NULL, M_PIN_START };
        m[n++] = (MenuItem){ _("Change icon…"), "image", NULL, M_ICON };
        m[n++] = (MenuItem){ _("Open file location"), "folder", NULL, M_LOCATION };
        if (strncmp(en->app->id, "winlose-", 8) != 0)
            m[n++] = (MenuItem){ _("Uninstall"), "trash", NULL, M_UNINSTALL, .danger = true };
    }
    if (en->nwin) {
        m[n++] = (MenuItem){ .separator = true };
        m[n++] = (MenuItem){ en->nwin > 1 ? _("Close all windows") : _("Close window"), "close", NULL, M_CLOSE,
                             .danger = true };
    }
    menu_show(x - 110, 100000, m, n, menu_action);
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
        m[n] = (MenuItem){ en->app ? en->app->name : en->key, NULL, en->nwin ? tr_c("state", "Open") : NULL, M_OVERFLOW + n, .icon = overflow_icon };
    }
    menu_show(x - 100, 100000, m, n, menu_action);
}

static void clock_menu(float x)
{
    quick_x = x;
    MenuItem m[] = {
        { _("Adjust date and time"), "clock", NULL, M_CLOCK_SETTINGS },
        { _("Copy date and time"), "copy", NULL, M_CLOCK_COPY },
        { _("Copy date"), "copy", NULL, M_CLOCK_COPY_DATE },
        { _("Copy time"), "copy", NULL, M_CLOCK_COPY_TIME },
        { .separator = true },
        { _("24-hour clock"), cfg.clock24 ? "check" : NULL, NULL, M_CLOCK_24H },
        { _("Show seconds"), cfg.clock_seconds ? "check" : NULL, NULL, M_CLOCK_SECONDS },
        { _("Show date"), cfg.clock_date ? "check" : NULL, NULL, M_CLOCK_DATE },
        { .separator = true },
        { _("Era"), "calendar", "›", M_CLOCK_ERA },
    };
    menu_show(x - 110, 100000, m, (int)(sizeof m / sizeof m[0]), menu_action);
}

static void bell_menu(float x)
{
    MenuItem m[] = {
        { cfg.dnd ? _("Turn off do not disturb") : _("Turn on do not disturb"), cfg.dnd ? "bell" : "bell-off", NULL, M_NOTIF_DND },
        { _("Clear all notifications"), "trash", NULL, M_NOTIF_CLEAR, .disabled = nnotes == 0 },
        { .separator = true },
        { _("Notification settings"), "gear", NULL, M_NOTIF_SETTINGS },
    };
    menu_show(x - 110, 100000, m, (int)(sizeof m / sizeof m[0]), menu_action);
}

// Win+X, or a right click on Start.
static void quicklink_at(float x)
{
    quick_x = x;
    MenuItem m[] = {
        { _("System"), "info", NULL, M_SYSTEM, 'y' },
        { _("Terminal"), "terminal", NULL, M_TERMINAL, 'i' },
        { _("Task Manager"), "cpu", NULL, M_TASKMGR, 't' },
        { _("Settings"), "gear", NULL, M_SETTINGS, 'n' },
        { _("Files"), "folder", NULL, M_FILES, 'e' },
        { _("Search"), "search", NULL, M_SEARCH, 's' },
        { _("Run"), "external", NULL, M_RUN, 'r' },
        { .separator = true },
        { _("Shut down or sign out"), "power", "›", M_POWER, 'u' },
        { _("Desktop"), "monitor", NULL, M_SHOWDESK, 'd' },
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
    if (e->type == EV_ENTER || e->type == EV_MOTION || e->type == EV_LEAVE) hover_preview(e->x);
    if ((e->type == EV_ENTER || e->type == EV_MOTION) && h.id == TB_SEARCH && popup_kind() != POP_SEARCH) {
        if (popup_just_focus_closed(POP_SEARCH)) return;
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
        if (h.id == TB_APP && h.arg < nentries) app_menu(h.arg, e->x);
        else if (h.id == TB_START) quicklink_at(h.r.x);
        else if (h.id == TB_CLOCK) clock_menu(e->x);
        else if (h.id == TB_BELL) bell_menu(e->x);
        else if (h.id == TB_PANEL) {
            MenuItem m[] = {
                { _("Task Manager"), "cpu", NULL, M_TASKMGR },
                { _("Taskbar settings"), "gear", NULL, M_SETTINGS },
                { _("Show desktop"), "monitor", NULL, M_SHOWDESK },
            };
            menu_show(e->x - 100, 100000, m, 3, menu_action);
        }
        return;
    }
    if (r == UI_PRESS && popup_kind() == POP_MENU) popup_close();
    if (r != UI_CLICK) return;
    switch (h.id) {
    case TB_START:
        if (!popup_just_focus_closed(POP_START)) popup_toggle(POP_START);
        break;
    case TB_MORE: overflow_menu(h.r.x); break;
    case TB_SEARCH:
        if (!popup_just_focus_closed(POP_SEARCH)) popup_toggle(POP_SEARCH);
        break;
    case TB_TASKVIEW:
        if (!popup_just_focus_closed(POP_TASKVIEW)) popup_toggle(POP_TASKVIEW);
        break;
    case TB_TRAY:
        if (!popup_just_focus_closed(POP_QUICK)) popup_toggle(POP_QUICK);
        break;
    case TB_BELL:
        if (!popup_just_focus_closed(POP_CENTER)) popup_toggle(POP_CENTER);
        break;
    case TB_CLOCK:
        if (!popup_just_focus_closed(POP_CALENDAR)) popup_toggle(POP_CALENDAR);
        break;
    case TB_WIDGETS:
        if (!popup_just_focus_closed(POP_WIDGETS)) popup_toggle(POP_WIDGETS);
        break;
    case TB_DESKTOP:
        popup_close();
        toplevel_show_desktop();
        break;
    case TB_APP:
        popup_close();
        if (h.arg < nentries) activate_entry(&entries[h.arg]);
        break;
    case TB_PANEL:
        popup_close();
        break;
    case TB_LAYOUT:
        popup_close();
        wl_layout_next();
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
