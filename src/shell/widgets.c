// Widgets board: clock, live performance graphs, storage and session info.
#include <math.h>
#include <stdio.h>
#include <time.h>

#include "shell.h"

enum { ID_PERF = 500, ID_STORAGE, ID_SESSION, ID_CLOCKCARD };

static void graph(Rectangle r, const float *hist, Color c)
{
    float step = r.width / (CPU_HISTORY - 1);
    for (int i = 0; i < 3; i++)
        gfx_fill((Rectangle){ r.x, r.y + r.height * i / 2.0f, r.width, 1 }, T.stroke);
    for (int i = 0; i < CPU_HISTORY - 1; i++) {
        float v0 = hist[i], v1 = hist[i + 1];
        float x0 = r.x + i * step, x1 = x0 + step;
        float y0 = r.y + r.height * (1 - v0), y1 = r.y + r.height * (1 - v1);
        // soft area fill, drawn in thin columns
        for (float x = x0; x < x1 - 0.01f; x += 2) {
            float k = (x - x0) / step;
            float y = y0 + (y1 - y0) * k;
            gfx_fill((Rectangle){ x, y, fminf(2, x1 - x), r.y + r.height - y }, gfx_fade(c, 0.14f));
        }
        gfx_line(x0, y0, x1, y1, 1.8f, c);
    }
}

static void meter(Rectangle r, float v, Color c)
{
    gfx_rect(r, r.height / 2, T.stroke_strong);
    if (v > 0.005f) gfx_rect((Rectangle){ r.x, r.y, fmaxf(r.height, r.width * fminf(v, 1)), r.height }, r.height / 2, c);
}

// A clickable card that lights up under the pointer.
static Clay_CustomElementConfig card(Ui *u, int id)
{
    return lay_decor((Decor){ .radius = 12, .border = 1, .line = T.stroke, .hit = id,
                              .fill = ui_hot(u, id, 0) ? T.card_hover : T.card });
}

static void paint_graph(Rectangle r, const void *data)
{
    const int *which = data; // 0 CPU, 1 memory
    graph(r, *which ? sys.mem_hist : sys.cpu_hist, *which ? gfx_rgb(T.dark ? 0x2DD4BF : 0x0F9D8A) : T.accent);
}

static void paint_meter(Rectangle r, const void *data)
{
    float used = *(const float *)data;
    meter(r, used, used > 0.9f ? T.danger : T.accent);
}

// "CPU ... 12%" over its history.
static void history(const char *title, const char *value, Color c, int which)
{
    CLAY_AUTO_ID({ .layout.sizing = { GROW, FIT } }) {
        lay_label(FW_SEMIBOLD, 13, T.text, title);
        lay_text(FW_SEMIBOLD, 13, c, value);
    }
    lay_space(FIXED(0), FIXED(11));
    lay_paint(GROW, FIXED(56), paint_graph, &which, sizeof which);
}

static void clock_card(const struct tm *tm)
{
    char hm[16], date[96];
    strftime(hm, sizeof hm, cfg.clock24 ? "%H:%M" : "%I:%M", tm);
    strftime(date, sizeof date, "%A, %d %B", tm);
    Color to = gfx_fade(gfx_mix(T.accent, gfx_rgb(0x2DD4BF), 0.65f), 0.92f);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(112) }, .padding = { 18, 0, 14, 0 } },
                   .custom = lay_decor((Decor){ .radius = 12, .fill = gfx_fade(T.accent, 0.92f), .fill2 = to }) }) {
        lay_text(FW_LIGHT, 52, WHITE, hm);
        lay_space(FIXED(0), FIXED(14));
        CLAY_AUTO_ID({ .layout.padding = { 2, 0, 0, 0 } }) {
            lay_text(FW_MEDIUM, 13.5f, gfx_rgba(0xffffff, 225), date);
        }
    }
}

static void performance_card(Ui *u)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(206) }, .padding = { 16, 16, 14, 0 } },
                   .custom = card(u, ID_PERF) }) {
        history("CPU", TextFormat("%d%%", (int)lroundf(sys.cpu * 100)), T.accent, 0);
        lay_space(FIXED(0), FIXED(16));
        history("Memory", TextFormat("%.1f / %.1f GB", sys.mem_used_gb, sys.mem_total_gb),
                gfx_rgb(T.dark ? 0x2DD4BF : 0x0F9D8A), 1);
    }
}

static void storage_card(Ui *u)
{
    float used = sys.disk_total_gb > 0 ? sys.disk_used_gb / sys.disk_total_gb : 0;
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(84) }, .padding = { 14, 16, 16, 0 }, .childGap = 12 },
                   .custom = card(u, ID_STORAGE) }) {
        lay_appicon("drive", 32);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT } } }) {
            lay_label(FW_SEMIBOLD, 13, T.text, "Storage");
            lay_space(FIXED(0), FIXED(7));
            lay_label(FW_REGULAR, 12, T.text2,
                      TextFormat("%.1f GB free of %.0f GB", sys.disk_total_gb - sys.disk_used_gb, sys.disk_total_gb));
            lay_space(FIXED(0), FIXED(12));
            lay_paint(GROW, FIXED(6), paint_meter, &used, sizeof used);
        }
    }
}

static void session_card(Ui *u)
{
    char up[64], power[64];
    long t = sys.uptime;
    if (t >= 86400) snprintf(up, sizeof up, "%ld d %ld h", t / 86400, t % 86400 / 3600);
    else snprintf(up, sizeof up, "%ld h %ld min", t / 3600, t % 3600 / 60);
    if (sys.battery >= 0) snprintf(power, sizeof power, "%d%%%s", sys.battery, sys.charging ? ", charging" : "");
    else snprintf(power, sizeof power, "Plugged in");
    const char *labels[3] = { "Up time", "Network", "Power" };
    const char *glyphs[3] = { "clock", sys.net == 2 ? "wifi" : sys.net == 1 ? "ethernet" : "wifi-off", "power" };
    const char *values[3] = { up, sys.net ? sys.net_name : "Offline", power };

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(122) }, .padding = { 16, 16, 14, 0 },
                               .childGap = 14 },
                   .custom = card(u, ID_SESSION) }) {
        for (int i = 0; i < 3; i++)
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(20) }, .childGap = 12, .childAlignment.y = CENTER_Y } }) {
                lay_glyph(glyphs[i], 16, T.text2);
                lay_label(FW_REGULAR, 12.5f, T.text2, labels[i]);
                lay_text(FW_MEDIUM, 12.5f, T.text, values[i]);
            }
    }
}

static void draw_widgets(Win *w, Ui *u, float t)
{
    float ph = fminf((float)w->height - 12, 612);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);

    lay_begin(u, (float)w->width, (float)w->height);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(372), FIXED(ph) },
                               .padding = CLAY_PADDING_ALL(14), .childGap = 10 },
                   .floating = ANCHOR(LEFT_BOTTOM, 8 - (1 - t) * 40, -6),
                   .clip = { .vertical = true, .horizontal = true },
                   .custom = lay_decor(panel_decor(16)) }) {
        clock_card(&tm);
        performance_card(u);
        storage_card(u);
        session_card(u);
    }
    lay_end();
}

static void click_widgets(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_PERF:
    case ID_SESSION:
        popup_close();
        shell_launch("winlose-monitor");
        break;
    case ID_STORAGE:
        popup_close();
        open_path(home_dir());
        break;
    }
}

static void open_widgets(void) { sys_refresh(); }

const PopupClass widgets_popup = { .open = open_widgets, .draw = draw_widgets, .click = click_widgets };
