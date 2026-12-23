// Notification center with a month calendar underneath.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "shell.h"

enum { ID_NOTE = 400, ID_NOTE_X, ID_CLEAR, ID_DND, ID_PREV, ID_NEXT, ID_TODAY, ID_DAY, ID_FOCUS, ID_CAL_TOGGLE };

static int cal_year, cal_month, sel_day;
static bool cal_collapsed;
static float scroll, scroll_max;
static Smooth smooth;
static Rectangle cal_rect;

static void today(int *y, int *m, int *d)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    *y = tm.tm_year + 1900;
    *m = tm.tm_mon;
    *d = tm.tm_mday;
}

static void open_notes(void)
{
    scroll = 0;
}

static void open_calendar(void)
{
    today(&cal_year, &cal_month, &sel_day);
}

static int days_in(int year, int month)
{
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return d[month] + (month == 1 && leap);
}

// 0 = Monday
static int weekday_of_first(int year, int month)
{
    struct tm tm = { .tm_year = year - 1900, .tm_mon = month, .tm_mday = 1, .tm_hour = 12 };
    mktime(&tm);
    return (tm.tm_wday + 6) % 7;
}

static void shift_month(int by)
{
    cal_month += by;
    while (cal_month < 0) cal_month += 12, cal_year--;
    while (cal_month > 11) cal_month -= 12, cal_year++;
    sel_day = 0;
}

static float note_height(const Note *n, float width)
{
    int lines = n->body[0] ? gfx_text_wrap(FW_REGULAR, 12.5f, 0, -100, width - 64, 3, BLANK, n->body) : 0;
    return 56 + lines * 17.5f + (lines ? 4 : 0);
}

#define PANEL_W 372

static void note_card(Ui *u, int i, float width)
{
    const Note *n = &notes[i];
    int id = (int)n->id;
    bool hot = ui_hot(u, ID_NOTE, id) || ui_hot(u, ID_NOTE_X, id);
    float height = note_height(n, width);
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(height) }, .padding = { 12, 12, 11, 0 }, .childGap = 12 },
                   .custom = lay_decor((Decor){ .radius = 10, .fill = hot ? T.card_hover : T.card, .border = 1,
                                                .line = T.stroke, .hit = ID_NOTE, .arg = id }) }) {
        CLAY_AUTO_ID({ .layout.padding = { 0, 0, 1, 0 } }) {
            lay_note_icon(n, 28);
        }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT } } }) {
            CLAY_AUTO_ID({ .layout.sizing = { GROW, FIT } }) {
                lay_label(FW_REGULAR, 11.5f, T.text3, n->app[0] ? n->app : "Notification");
                if (hot) {
                    lay_space(FIXED(24), FIXED(0));
                } else {
                    char ago[32];
                    format_ago(n->time, ago, sizeof ago);
                    lay_text(FW_REGULAR, 11.5f, T.text3, ago);
                }
            }
            lay_space(FIXED(0), FIXED(7.5f));
            lay_label(FW_SEMIBOLD, 13, T.text, n->summary);
            if (n->body[0]) {
                float lines = (height - 60) / 17.5f;
                lay_space(FIXED(0), FIXED(7));
                lay_note_body(n, lines * 17.5f);
            }
        }
        if (hot)
            CLAY_AUTO_ID({ .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .offset = { -6, 6 },
                                         .clipTo = CLAY_CLIP_TO_ATTACHED_PARENT,
                                         .attachPoints = { CLAY_ATTACH_POINT_RIGHT_TOP,
                                                           CLAY_ATTACH_POINT_RIGHT_TOP } } }) {
                lay_icon_button(24, 24, ID_NOTE_X, id, "close", 12, true);
            }
    }
}

static void notification_panel(Ui *u, float max_h, float list_h)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(PANEL_W), CLAY_SIZING_FIT(0, max_h) } },
                   .custom = lay_decor(panel_decor(16)) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(52) }, .padding = { 20, 14, 11, 0 }, .childGap = 8 } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 0, 0, 10, 0 } } }) {
                lay_label(FW_SEMIBOLD, 14, T.text, "Notifications");
            }
            CLAY_AUTO_ID({ .custom = lay_decor((Decor){ .radius = 8, .fill = cfg.dnd ? T.accent_soft : BLANK }) }) {
                lay_icon_button(32, 32, ID_DND, 0, cfg.dnd ? "bell-off" : "bell", 16, true);
            }
            if (nnotes)
                CLAY_AUTO_ID({ .layout.padding = { 0, 0, 2, 0 } }) {
                    lay_button(76, 28, ID_CLEAR, 0, "Clear all", NULL, false);
                }
        }
        if (!nnotes) {
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(96) },
                                       .padding = { 1, 1, 18, 18 }, .childGap = 10,
                                       .childAlignment = { .x = CENTER_X, .y = CENTER_Y } } }) {
                lay_glyph("bell", 22, T.text3);
                lay_label_center(FW_REGULAR, 13, T.text3,
                                 cfg.dnd ? "Do not disturb is on" : "No new notifications");
            }
        } else {
            CLAY(CLAY_ID("note-list"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(list_h) },
                                                     .padding = { 12, 12, 2, 12 }, .childGap = 8 },
                                         .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
                for (int i = nnotes - 1; i >= 0; i--) note_card(u, i, PANEL_W - 24);
            }
            lay_space(FIXED(0), FIXED(4));
        }
    }
}

typedef struct {
    int shown, day;
    bool other, today, weekend, selected, hot;
} DayCell;

static void paint_day(Rectangle c, const void *data)
{
    const DayCell *d = data;
    float cx = c.x + c.width / 2, cy = c.y + c.height / 2;
    if (d->today) gfx_circle(cx, cy, 14, T.accent);
    else if (d->selected) gfx_box((Rectangle){ cx - 14, cy - 14, 28, 28 }, 14, BLANK, 1.4f, T.accent);
    else if (d->hot) gfx_circle(cx, cy, 14, T.card_hover);
    gfx_text_center(d->today ? FW_SEMIBOLD : FW_REGULAR, 12.5f, c,
                    d->today ? T.on_accent : d->other ? T.text3 : d->weekend ? T.text2 : T.text,
                    TextFormat("%d", d->shown));
}

static void month_grid(Ui *u)
{
    static const char *days[] = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };
    int ty, tm, td;
    today(&ty, &tm, &td);
    float cw = (PANEL_W - 24) / 7.0f;
    int first = weekday_of_first(cal_year, cal_month);
    int count = days_in(cal_year, cal_month);
    int prev_count = days_in(cal_month == 0 ? cal_year - 1 : cal_year, cal_month == 0 ? 11 : cal_month - 1);

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { 12, 12, 0, 0 } } }) {
        CLAY_AUTO_ID({ .layout.childAlignment.y = CENTER_Y }) {
            for (int i = 0; i < 7; i++)
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(cw), FIXED(20) }, .childAlignment.y = CENTER_Y } }) {
                    lay_label_center(FW_MEDIUM, 11.5f, T.text3, days[i]);
                }
        }
        lay_space(FIXED(0), FIXED(4));
        for (int week = 0; week < 6; week++)
            CLAY_AUTO_ID({ 0 }) {
                for (int col = 0; col < 7; col++) {
                    int day = week * 7 + col - first + 1;
                    DayCell d = { .day = day, .other = day < 1 || day > count, .weekend = col >= 5 };
                    d.shown = day < 1 ? prev_count + day : day > count ? day - count : day;
                    d.today = !d.other && day == td && cal_month == tm && cal_year == ty;
                    d.selected = !d.other && day == sel_day;
                    d.hot = !d.other && ui_hot(u, ID_DAY, day);
                    Decor deco = { .paint = paint_day, .data = lay_copy(&d, sizeof d),
                                   .hit = d.other ? 0 : ID_DAY, .arg = day };
                    CLAY_AUTO_ID({ .layout.sizing = { FIXED(cw), FIXED(32) }, .custom = lay_decor(deco) }) {}
                }
            }
    }
}

static void calendar_panel(Ui *u, float height, bool collapsed)
{
    static const char *months[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                    "September", "October", "November", "December" };
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    long long year = (long long)tm_now.tm_year + 1900 + cfg.clock_year_offset;
    struct tm dm = tm_now;
    bool big = year < -1900 || year > 8000;
    if (!big) dm.tm_year = (int)(year - 1900);
    char head[96];
    if (cfg.clock_date_format[0] && !big) strftime(head, sizeof head, cfg.clock_date_format, &dm);
    else if (!cfg.clock_date_format[0] && !big) strftime(head, sizeof head, "%A, %B %d", &dm);
    else snprintf(head, sizeof head, "%02d.%02d.%lld", tm_now.tm_mday, tm_now.tm_mon + 1, year);
    if (cfg.clock_show_era && cfg.clock_era[0]) {
        size_t l = strlen(head);
        snprintf(head + l, sizeof head - l, " %s", cfg.clock_era);
    }

    Decor panel = panel_decor(16);
    panel.out = &cal_rect;
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(PANEL_W), FIXED(height) } },
                   .custom = lay_decor(panel) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(52) }, .padding = { 12, 12, 0, 0 },
                                   .childGap = 8, .childAlignment.y = CENTER_Y } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(30) }, .padding = { 8, 8, 8, 0 } },
                           .custom = lay_decor((Decor){ .radius = 7, .hit = ID_TODAY,
                                                        .fill = ui_hot(u, ID_TODAY, 0) ? T.card_hover : BLANK }) }) {
                lay_label(FW_SEMIBOLD, 13.5f, T.text, head);
            }
            lay_icon_button(32, 32, ID_CAL_TOGGLE, 0, collapsed ? "chevron-down" : "chevron-up", 14, true);
        }
        if (!collapsed && height > 60) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 1, 1, 0, 0 } } }) { lay_line(); }
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(41) }, .padding = { 20, 12, 5, 0 }, .childGap = 4 } }) {
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 0, 0, 8, 0 } } }) {
                    lay_label(FW_MEDIUM, 13, T.text, TextFormat("%s %d", months[cal_month], cal_year));
                }
                lay_icon_button(28, 28, ID_PREV, 0, "chevron-up", 14, true);
                lay_icon_button(28, 28, ID_NEXT, 0, "chevron-down", 14, true);
            }
            month_grid(u);
        }
    }
}

static void draw_notes(Win *w, Ui *u, float t)
{
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    float max_h = H - TASKBAR_ZONE - 16;

    float content = 0;
    for (int i = nnotes - 1; i >= 0; i--) content += note_height(&notes[i], PANEL_W - 24) + 8;
    float panel_h = fminf(56 + (nnotes ? content : 96) + 6, max_h);
    float list_h = fmaxf(0, panel_h - 56);
    scroll_max = fmaxf(0, content + 6 - list_h);
    if (smooth_step(&smooth, &scroll, scroll_max)) win_redraw(w);
    if (scroll > scroll_max) scroll = scroll_max;

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .floating = ANCHOR(RIGHT_BOTTOM, -8 + (1 - t) * 40, -(float)TASKBAR_ZONE - 8) }) {
        notification_panel(u, max_h, list_h);
    }
    lay_end();
    if (nnotes) ui_scrollbar(lay_rect(CLAY_ID("note-list")), content + 6, scroll);
    popup_fit_rect((Rectangle){ W - 8 - PANEL_W - 20, H - TASKBAR_ZONE - 8 - panel_h - 20, PANEL_W + 60, panel_h + 42 });
}

static void draw_calendar(Win *w, Ui *u, float t)
{
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    float full_cal_h = 52 + 1 + 41 + 24 + 6 * 32 + 10;
    bool collapsed = cal_collapsed;
    if (H < full_cal_h + 140) collapsed = true;
    float cal_h = collapsed ? 52 : full_cal_h;

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .floating = ANCHOR(RIGHT_BOTTOM, -8 + (1 - t) * 40, -(float)TASKBAR_ZONE - 8) }) {
        calendar_panel(u, cal_h, collapsed);
    }
    lay_end();
    popup_fit_rect((Rectangle){ W - 8 - PANEL_W - 20, H - TASKBAR_ZONE - 8 - cal_h - 20, PANEL_W + 60, cal_h + 42 });
}

static void click_notes(Ui *u, const Hit *h, const Event *e)
{
    (void)u; (void)e;
    switch (h->id) {
    case ID_NOTE: {
        uint32_t id = (uint32_t)h->arg;
        for (int i = 0; i < nnotes; i++)
            if (notes[i].id == id) {
                if (notes[i].has_default) notifyd_action(id, "default");
                break;
            }
        note_remove(id, 2);
        break;
    }
    case ID_NOTE_X: note_remove((uint32_t)h->arg, 2); break;
    case ID_CLEAR: note_clear(); break;
    case ID_DND:
        cfg.dnd = !cfg.dnd;
        config_save();
        toasts_update();
        taskbar_redraw();
        break;
    }
}

static void click_calendar(Ui *u, const Hit *h, const Event *e)
{
    (void)u; (void)e;
    switch (h->id) {
    case ID_PREV: shift_month(-1); break;
    case ID_NEXT: shift_month(1); break;
    case ID_TODAY: today(&cal_year, &cal_month, &sel_day); break;
    case ID_DAY: sel_day = h->arg; break;
    case ID_CAL_TOGGLE: cal_collapsed = !cal_collapsed; break;
    }
}

static void scroll_notes(const Event *e)
{
    smooth_event(&smooth, &scroll, e, scroll_max);
}

static void scroll_calendar(const Event *e)
{
    if (cal_rect.height > 60 && CheckCollisionPointRec((Vector2){ e->x, e->y }, cal_rect)) {
        if (e->scroll) shift_month(e->scroll > 0 ? 1 : -1);
    }
}

static bool key_calendar(const Event *e)
{
    if (e->sym == XKB_KEY_Left || e->sym == XKB_KEY_Right) {
        shift_month(e->sym == XKB_KEY_Left ? -1 : 1);
        return true;
    }
    return false;
}

const PopupClass center_popup = {
    .open = open_notes, .draw = draw_notes, .click = click_notes, .scroll = scroll_notes,
};

const PopupClass calendar_popup = {
    .open = open_calendar, .draw = draw_calendar, .click = click_calendar, .scroll = scroll_calendar, .key = key_calendar,
};
