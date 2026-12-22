// Start menu: pinned apps, recent files, all-apps list and search-as-you-type
// (apps, system commands, recent files and quick math).
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "shell.h"

enum { ID_SEARCHBOX = 200, ID_ALL, ID_BACK, ID_APP, ID_RECENT, ID_RESULT, ID_USER, ID_POWER, ID_ALLAPP, ID_RAIL };

#define RAIL_W 62

enum { VIEW_HOME, VIEW_ALL };
enum { R_APP, R_COMMAND, R_FILE, R_MATH, R_RUN };

typedef struct {
    int type, index, score;
    char title[200], detail[64];
} Result;

typedef struct {
    char path[1024], name[256];
    long long mtime;
} Recent;

static const struct {
    const char *name, *glyph, *cmd;
} commands[] = {
    { "Personalize", "palette", "exec winlose-app settings personalization" },
    { "Display settings", "monitor", "exec winlose-app settings system" },
    { "Taskbar settings", "taskbar", "exec winlose-app settings taskbar" },
    { "Dark mode", "moon", "dark" },
    { "Overview", "taskview", "overview" },
    { "Window layouts", "snap", "snap" },
    { "Show desktop", "monitor", "show-desktop" },
    { "Lock", "lock", "lock" },
    { "Sleep", "sleep", "sleep" },
    { "Restart", "restart", "restart" },
    { "Shut down", "power", "shutdown" },
    { "Sign out", "logout", "signout" },
};

static TextField query;
static int view, selected;
static float scroll, scroll_max;
static Result results[10];
static int nresults;
static Recent recent[6];
static int nrecent;
static const App *pinned[18];
static int npinned;
static bool search_mode;

void start_set_search_mode(bool s) { search_mode = s; }

/* ---------------------------------------------------------------- data */

static void add_recent(const char *path, const char *name, long long mtime)
{
    int i = nrecent;
    while (i > 0 && recent[i - 1].mtime < mtime) i--;
    if (i >= 6) return;
    if (nrecent < 6) nrecent++;
    memmove(&recent[i + 1], &recent[i], sizeof *recent * (nrecent - 1 - i));
    str_copy(recent[i].path, sizeof recent[i].path, path);
    str_copy(recent[i].name, sizeof recent[i].name, name);
    recent[i].mtime = mtime;
}

static void scan_recent(void)
{
    nrecent = 0;
    const char *keys[] = { "DOCUMENTS", "DOWNLOAD", "DESKTOP", "PICTURES" };
    for (int k = 0; k < 4; k++) {
        const char *dir = user_dir(keys[k]);
        DIR *d = opendir(dir);
        if (!d) continue;
        struct dirent *e;
        int budget = 400;
        while ((e = readdir(d)) && budget--) {
            if (e->d_name[0] == '.') continue;
            char path[1400];
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
            struct stat st;
            if (stat(path, &st) || !S_ISREG(st.st_mode)) continue;
            add_recent(path, e->d_name, st.st_mtime);
        }
        closedir(d);
    }
}

static void add_pinned(const App *a)
{
    if (!a || a->nodisplay || npinned >= 18) return;
    for (int i = 0; i < npinned; i++)
        if (pinned[i] == a) return;
    pinned[npinned++] = a;
}

static void collect_pinned(void)
{
    // Winlose13's own apps plus well-known ones when installed; everything else is in All apps.
    const char *first[] = {
        "winlose-files", "firefox", "firefox-esr", "org.mozilla.firefox", "chromium", "google-chrome",
        "winlose-terminal", "winlose-notepad", "winlose-calc", "winlose-photos", "winlose-monitor", "winlose-settings",
        "thunderbird", "org.mozilla.Thunderbird", "libreoffice-writer", "libreoffice-calc", "code", "codium",
        "vlc", "mpv", "gimp", "org.gimp.GIMP", "inkscape", "org.inkscape.Inkscape", "org.telegram.desktop",
        "discord", "steam", "com.obsproject.Studio",
    };
    npinned = 0;
    for (size_t i = 0; i < sizeof first / sizeof *first; i++) add_pinned(apps_find(first[i]));
}

static void add_result(int type, int index, int score, const char *title, const char *detail)
{
    if (score <= 0) return;
    int i = nresults;
    while (i > 0 && results[i - 1].score < score) i--;
    if (i >= 8) return;
    if (nresults < 8) nresults++;
    memmove(&results[i + 1], &results[i], sizeof *results * (nresults - 1 - i));
    results[i].type = type;
    results[i].index = index;
    results[i].score = score;
    str_copy(results[i].title, sizeof results[i].title, title);
    str_copy(results[i].detail, sizeof results[i].detail, detail);
}

static void search(void)
{
    nresults = 0;
    selected = 0;
    const char *q = query.text;
    if (!*q) return;
    double v;
    bool mathy = strpbrk(q, "+-*/^%") || strstr(q, "×") || strstr(q, "÷");
    if (mathy && eval_expr(q, &v)) {
        char num[64], title[96];
        format_number(v, num, sizeof num);
        snprintf(title, sizeof title, "= %s", num);
        add_result(R_MATH, 0, 5000, title, "Calculator · Enter copies the result");
    }
    for (int i = 0; i < apps_count(); i++) {
        const App *a = apps_get(i);
        if (a->nodisplay) continue;
        int s = str_match_score(a->name, q);
        if (!s) s = str_match_score(a->id, q) / 4;
        add_result(R_APP, i, s > 0 ? s + 1000 : 0, a->name, "App");
    }
    for (size_t i = 0; i < sizeof commands / sizeof *commands; i++)
        add_result(R_COMMAND, (int)i, str_match_score(commands[i].name, q) + 0, commands[i].name, "Command");
    for (int i = 0; i < nrecent; i++)
        add_result(R_FILE, i, str_match_score(recent[i].name, q) / 2, recent[i].name, "File");
    char first[128];
    snprintf(first, sizeof first, "%.*s", (int)strcspn(q, " "), q);
    if (first[0] && !strchr(first, '/') && have_cmd(first)) {
        char title[200];
        snprintf(title, sizeof title, "Run \"%s\"", q);
        add_result(R_RUN, 0, 1, title, "Command line");
    }
}

static void run_command(const char *c)
{
    if (!strcmp(c, "dark")) {
        cfg.dark = !cfg.dark;
        config_save();
        popup_close();
        shell_reload();
    } else if (!strcmp(c, "overview")) popup_open(POP_TASKVIEW);
    else if (!strcmp(c, "snap")) popup_open(POP_SNAP);
    else if (!strcmp(c, "show-desktop")) {
        popup_close();
        toplevel_show_desktop();
    } else if (!strncmp(c, "exec ", 5)) {
        popup_close();
        spawn(c);
    } else {
        popup_close();
        shell_power(c);
    }
}

static void activate_result(int i)
{
    if (i < 0 || i >= nresults) return;
    Result r = results[i];
    switch (r.type) {
    case R_APP: {
        const App *a = apps_get(r.index);
        popup_close();
        apps_launch(a);
        break;
    }
    case R_COMMAND: run_command(commands[r.index].cmd); break;
    case R_FILE: {
        char path[1024];
        str_copy(path, sizeof path, recent[r.index].path);
        popup_close();
        open_path(path);
        break;
    }
    case R_MATH:
        wl_copy(r.title + 2);
        popup_close();
        break;
    case R_RUN: {
        char cmd[1100];
        snprintf(cmd, sizeof cmd, "%s", query.text);
        popup_close();
        spawn(cmd);
        break;
    }
    }
}

/* ---------------------------------------------------------------- popup */

static void open_start(void)
{
    static double scanned;
    if (now_s() - scanned > 20 || !apps_count()) {
        apps_scan();
        scanned = now_s();
    }
    scan_recent();
    collect_pinned();
    tf_set(&query, "");
    view = VIEW_HOME;
    selected = 0;
    scroll = 0;
    nresults = 0;
}

/* ---------------------------------------------------------------- views */

static void section_title(const char *title, float height)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(height) }, .padding = { 8, 0, 0, 0 } } }) {
        lay_label(FW_SEMIBOLD, 13.5f, T.text, title);
    }
}

// A section title with "All apps" or "Back" at the other end.
static void header(Ui *u, const char *title, int id, float height)
{
    bool all = id == ID_ALL;
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(height) }, .padding = { 8, 6, 0, 0 } } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 0, 0, 6, 0 } } }) {
            lay_label(FW_SEMIBOLD, 13.5f, T.text, title);
        }
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(all ? 90 : 70), FIXED(28) },
                                   .padding = { all ? 14 : 10, 10, 0, 0 }, .childAlignment.y = CENTER_Y },
                       .custom = lay_decor((Decor){ .radius = 6, .border = 1, .line = T.stroke, .hit = id,
                                                    .fill = ui_hot(u, id, 0) ? T.card_hover : T.card }) }) {
            if (all) {
                lay_text(FW_MEDIUM, 12, T.text, "All apps");
                lay_space(GROW, FIXED(0));
                lay_glyph("chevron-right", 14, T.text);
            } else {
                lay_glyph("chevron-left", 14, T.text);
                lay_space(FIXED(4), FIXED(0));
                lay_text(FW_MEDIUM, 12, T.text, "Back");
            }
        }
    }
}

static void recent_item(Ui *u, int i, float width)
{
    char ago[32];
    format_ago(recent[i].mtime, ago, sizeof ago);
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(48) }, .padding = { 8, 8, 8, 0 }, .childGap = 8 },
                   .custom = lay_decor((Decor){ .radius = 8, .hit = ID_RECENT, .arg = i,
                                                .fill = ui_hot(u, ID_RECENT, i) ? T.card_hover : BLANK }) }) {
        lay_appicon(file_icon_name(recent[i].name, false), 32);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .padding = { 0, 0, 1, 0 } } }) {
            lay_label(FW_MEDIUM, 12.5f, T.text, recent[i].name);
            lay_space(FIXED(0), FIXED(5.5f));
            lay_text(FW_REGULAR, 11.5f, T.text3, ago);
        }
    }
}

static void recent_files(Ui *u, float width)
{
    section_title("Recent", 28);
    if (!nrecent) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 8, 0, 2, 0 } } }) {
            lay_label(FW_REGULAR, 12.5f, T.text3, "Files you save in Documents, Downloads or Pictures show up here.");
        }
        return;
    }
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .childGap = 4 } }) {
        for (int row = 0; row * 2 < nrecent; row++)
            CLAY_AUTO_ID({ .layout.childGap = 6 }) {
                for (int i = row * 2; i < nrecent && i < row * 2 + 2; i++) recent_item(u, i, width / 2 - 6);
            }
    }
}

static void pinned_cell(Ui *u, int i, float width)
{
    bool held = ui_held(u, ID_APP, i);
    Decor highlight = { .radius = 8 };
    if (held) highlight.fill = T.card_press;
    else if (ui_hot(u, ID_APP, i)) highlight.fill = T.card_hover, highlight.border = 1, highlight.line = T.stroke;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(82) }, .padding = { 3, 3, 0, 0 } },
                   .custom = lay_decor((Decor){ .hit = ID_APP, .arg = i }) }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .padding = { 1, 1, 12, 0 },
                                   .childAlignment.x = CENTER_X },
                       .custom = lay_decor(highlight) }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(38), FIXED(38) }, .childAlignment = { CENTER_X, CENTER_Y } } }) {
                lay_app(pinned[i], pinned[i]->name, held ? 34 : 38);
            }
            lay_space(FIXED(0), FIXED(6));
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(18) }, .childAlignment.y = CENTER_Y } }) {
                lay_label_center(FW_REGULAR, 12, T.text, pinned[i]->name);
            }
        }
    }
}

static void view_home(Ui *u, float width, float height)
{
    header(u, "Pinned", ID_ALL, 38);
    int rows = height > 470 ? 3 : 2;
    int cols = width < 540 ? 5 : 6; // fewer on portrait screens, so names fit
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(rows * 86) }, .childGap = 4 } }) {
        for (int row = 0; row < rows; row++)
            CLAY_AUTO_ID({ 0 }) {
                for (int i = row * cols; i < npinned && i < (row + 1) * cols; i++) pinned_cell(u, i, width / cols);
            }
    }
    lay_space(FIXED(0), FIXED(12));
    recent_files(u, width);
}

static void app_row(Ui *u, int i, const App *a)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(42) }, .padding = { 10, 10, 0, 0 }, .childGap = 12,
                               .childAlignment.y = CENTER_Y },
                   .custom = lay_decor((Decor){ .radius = 7, .hit = ID_ALLAPP, .arg = i,
                                                .fill = ui_hot(u, ID_ALLAPP, i) ? T.card_hover : BLANK }) }) {
        lay_app(a, a->name, 28);
        lay_label(FW_REGULAR, 13, T.text, a->name);
    }
}

// Every installed app under its initial letter, scrolling.
static void view_all(Ui *u)
{
    header(u, "All apps", ID_BACK, 36);
    CLAY(CLAY_ID("all-apps"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .padding = { 4, 8, 0, 0 },
                                            .childGap = 2 },
                                .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
        unsigned letter = 0;
        for (int i = 0; i < apps_count(); i++) {
            const App *a = apps_get(i);
            if (a->nodisplay) continue;
            int cs;
            unsigned first = (unsigned)GetCodepointNext(a->name, &cs);
            if (first >= 'a' && first <= 'z') first -= 32;
            if (first != letter) {
                letter = first;
                char l[8];
                snprintf(l, sizeof l, "%.*s", cs, a->name);
                if (l[0] >= 'a' && l[0] <= 'z') l[0] -= 32;
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(28) }, .padding = { 10, 0, 10, 0 } } }) {
                    lay_text(FW_SEMIBOLD, 12.5f, T.accent, l);
                }
            }
            app_row(u, i, a);
        }
    }
}

static void paint_marker(Rectangle r, const void *data)
{
    gfx_rect((Rectangle){ r.x, r.y + r.height / 2 - 9, 3, 18 }, 1.5f, T.accent);
}

// The picture beside a search result.
static void result_icon(const Result *res, float size)
{
    switch (res->type) {
    case R_APP: lay_app(apps_get(res->index), res->title, size); break;
    case R_FILE: lay_appicon(file_icon_name(recent[res->index].name, false), size); break;
    case R_MATH: lay_appicon("calc", size); break;
    default:
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(size), FIXED(size) }, .childAlignment = { CENTER_X, CENTER_Y } },
                       .custom = lay_decor((Decor){ .radius = 8, .fill = T.accent_soft }) }) {
            lay_glyph(res->type == R_COMMAND ? commands[res->index].glyph : "terminal", size * 0.56f, T.text);
        }
    }
}

static void result_row(Ui *u, int i, float width, float height)
{
    const Result *res = &results[i];
    Decor d = { .radius = 8, .hit = ID_RESULT, .arg = i };
    if (i == selected) d.fill = T.card_hover, d.border = 1, d.line = T.stroke, d.paint = paint_marker;
    else if (ui_hot(u, ID_RESULT, i)) d.fill = T.card;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(height) }, .padding = { 14, i ? 14 : 16, 0, 0 },
                               .childGap = 14, .childAlignment.y = CENTER_Y },
                   .custom = lay_decor(d) }) {
        result_icon(res, i == 0 ? 40 : 28);
        if (i == 0) { // the best match is larger, with its kind underneath
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(60) },
                                       .padding = { 0, 0, 13, 0 } } }) {
                lay_label(FW_SEMIBOLD, 15, T.text, res->title);
                lay_space(FIXED(0), FIXED(7));
                lay_label(FW_REGULAR, 12, T.text3, res->detail);
            }
        } else { // text at fixed offsets: centring 13.5px text would round down a pixel
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(44) }, .padding = { 0, 0, 15, 0 } } }) {
                lay_label(FW_REGULAR, 13.5f, T.text, res->title);
            }
            CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(44) }, .padding = { 0, 0, 16, 0 } } }) {
                lay_text(FW_REGULAR, 11.5f, T.text3, res->detail);
            }
        }
    }
}

static void view_results(Ui *u, float width, float height)
{
    lay_space(FIXED(0), FIXED(2));
    if (!nresults) {
        lay_space(FIXED(0), FIXED(80));
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(20) }, .childAlignment.y = CENTER_Y } }) {
            lay_label_center(FW_REGULAR, 14, T.text2, "No results");
        }
        return;
    }
    section_title("Best match", 28);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { 2, 2, 0, 0 }, .childGap = 4 } }) {
        float y = 28;
        for (int i = 0; i < nresults; i++) {
            float h = i == 0 ? 60 : 44;
            if (y + h > height) break;
            result_row(u, i, width - 4, h);
            y += h + 4;
        }
    }
}

// Search mode before anything is typed.
static void view_top(Ui *u, float width)
{
    lay_space(FIXED(0), FIXED(2));
    section_title("Top apps", 28);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(6 * 46) }, .padding = { 2, 2, 0, 0 },
                               .childGap = 2 } }) {
        for (int i = 0; i < npinned && i < 6; i++)
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width - 4), FIXED(44) }, .padding = { 12, 8, 0, 0 },
                                       .childGap = 14, .childAlignment.y = CENTER_Y },
                           .custom = lay_decor((Decor){ .radius = 8, .hit = ID_APP, .arg = i,
                                                        .fill = ui_hot(u, ID_APP, i) ? T.card_hover : BLANK }) }) {
                lay_app(pinned[i], pinned[i]->name, 28);
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(44) }, .padding = { 0, 0, 15, 0 } } }) {
                    lay_label(FW_REGULAR, 13.5f, T.text, pinned[i]->name);
                }
            }
    }
    lay_space(FIXED(0), FIXED(14));
    recent_files(u, width);
}

/* ---------------------------------------------------------------- rail */

static const struct {
    const char *label, *glyph, *dir;
} rail[] = {
    { "Home", "home", NULL },
    { "Documents", "document", "DOCUMENTS" },
    { "Downloads", "download", "DOWNLOAD" },
    { "Pictures", "image", "PICTURES" },
    { "Settings", "gear", "settings" },
};

static void paint_avatar(Rectangle r, const void *data)
{
    float cx = r.x + r.width / 2;
    if (ui_hot(lay_ui(), ID_USER, 0)) gfx_circle(cx, r.y + 20, 22, T.card_hover);
    gfx_gradient((Rectangle){ cx - 17, r.y + 3, 34, 34 }, 17, T.accent, gfx_rgb(0x2DD4BF), true);
    char initial[8];
    snprintf(initial, sizeof initial, "%.*s", utf8_next(user_name(), 0), user_name());
    gfx_text_center(FW_SEMIBOLD, 15, (Rectangle){ cx - 17, r.y + 3, 34, 34 }, WHITE, initial);
}

// Slim left rail: account at the top, places in the middle, power at the bottom.
static void rail_column(Ui *u, float panel_h)
{
    int count = (int)floorf((panel_h - 182) / 46) + 1; // the places that fit
    count = count < 0 ? 0 : count > 5 ? 5 : count;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(RAIL_W), GROW }, .padding = { 8, 0, 8, 8 } } }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .padding = { 0, 0, 10, 10 },
                                   .childAlignment.x = CENTER_X },
                       .custom = lay_decor((Decor){ .radius = 12, .fill = T.card }) }) {
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(40), FIXED(40) },
                           .custom = lay_decor((Decor){ .paint = paint_avatar, .hit = ID_USER }) }) {}
            lay_space(FIXED(0), FIXED(9));
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(28), FIXED(1) },
                           .custom = lay_decor((Decor){ .fill = T.stroke }) }) {}
            lay_space(FIXED(0), FIXED(8));
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .childGap = 6 } }) {
                for (int i = 0; i < count; i++) lay_icon_button(40, 40, ID_RAIL, i, rail[i].glyph, 18, true);
            }
            lay_space(FIXED(0), GROW);
            lay_icon_button(40, 40, ID_POWER, 0, "power", 18, true);
        }
    }
}

static void rail_tooltip(Ui *u, float x, float y, float panel_h)
{
    const char *tip = NULL;
    float ty = 0;
    if (u->hover_id == ID_RAIL && u->hover_arg < 5) tip = rail[u->hover_arg].label, ty = y + 82 + u->hover_arg * 46;
    else if (u->hover_id == ID_USER) tip = user_name(), ty = y + 24;
    else if (u->hover_id == ID_POWER) tip = "Power", ty = y + panel_h - 52;
    if (!tip) return;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(28) }, .padding = { 11, 11, 0, 0 }, .childAlignment.y = CENTER_Y },
                   .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { x + RAIL_W + 4, ty }, .zIndex = 1 },
                   .custom = lay_decor((Decor){ .radius = 7, .shadow = 8, .shadow_dy = 3, .glass = 1,
                                                .shadow_color = gfx_fade(T.shadow, 0.7f) }) }) {
        lay_text(FW_REGULAR, 12, T.text, tip);
    }
}

/* ---------------------------------------------------------------- panel */

static void paint_search(Rectangle r, const void *data)
{
    tf_draw(r, &query, "Search apps, files and commands — try 1920*1080", true, 13.5f, 42);
    gfx_glyph("search", r.x + 14, r.y + 13, 16, T.text2);
}

static void draw_start(Win *w, Ui *u, float t)
{
    float W = (float)w->width, H = (float)w->height;
    float pw = fminf(700, W - 16), ph = fminf(search_mode ? 600 : 660, H - 16);
    float x = cfg.center_taskbar ? roundf((W - pw) / 2) : 8;
    float y = H - ph - 6 + (1 - t) * 24;
    float body_w = pw - RAIL_W - 40, body_h = ph - 94;

    lay_begin(u, W, H);
    Decor panel = panel_decor(18);
    panel.shadow = 32;
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(pw), FIXED(ph) }, .floating = AT(x, y), .custom = lay_decor(panel) }) {
        rail_column(u, ph);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .padding = { 20, 20, 20, 14 } } }) {
            CLAY_AUTO_ID({ .layout.sizing = { GROW, FIXED(42) },
                           .custom = lay_decor((Decor){ .paint = paint_search, .hit = ID_SEARCHBOX }) }) {}
            lay_space(FIXED(0), FIXED(16));
            if (query.text[0]) view_results(u, body_w, body_h);
            else if (view == VIEW_ALL) view_all(u);
            else if (search_mode) view_top(u, body_w);
            else view_home(u, body_w, body_h);
        }
    }
    rail_tooltip(u, x, y, ph);
    lay_end();

    if (query.text[0] || view != VIEW_ALL) return;
    Clay_ScrollContainerData list = Clay_GetScrollContainerData(CLAY_ID("all-apps"));
    if (!list.found) return;
    scroll_max = fmaxf(0, list.contentDimensions.height - list.scrollContainerDimensions.height);
    if (scroll > scroll_max) scroll = scroll_max;
    ui_scrollbar(lay_rect(CLAY_ID("all-apps")), list.contentDimensions.height, scroll);
}

enum { M_LOCK = 1, M_SLEEP, M_RESTART, M_SHUTDOWN, M_SIGNOUT };

static void power_action(int id)
{
    static const char *names[] = { "", "lock", "sleep", "restart", "shutdown", "signout" };
    shell_power(names[id]);
}

static void click_start(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_ALL:
        view = VIEW_ALL;
        scroll = 0;
        break;
    case ID_BACK: view = VIEW_HOME; break;
    case ID_APP: {
        const App *a = pinned[h->arg];
        popup_close();
        apps_launch(a);
        break;
    }
    case ID_ALLAPP: {
        const App *a = apps_get(h->arg);
        popup_close();
        apps_launch(a);
        break;
    }
    case ID_RECENT: {
        char path[1024];
        str_copy(path, sizeof path, recent[h->arg].path);
        popup_close();
        open_path(path);
        break;
    }
    case ID_RESULT: activate_result(h->arg); break;
    case ID_USER:
        popup_close();
        spawn("exec winlose-app settings system");
        break;
    case ID_RAIL: {
        const char *dir = rail[h->arg].dir;
        popup_close();
        if (dir && !strcmp(dir, "settings")) shell_launch("winlose-settings");
        else open_path(dir ? user_dir(dir) : home_dir());
        break;
    }
    case ID_POWER: {
        MenuItem m[] = {
            { "Lock", "lock", NULL, M_LOCK, .disabled = !shell_power_available("lock") },
            { "Sleep", "sleep", NULL, M_SLEEP, .disabled = !shell_power_available("sleep") },
            { "Restart", "restart", NULL, M_RESTART, .disabled = !shell_power_available("restart") },
            { "Shut down", "power", NULL, M_SHUTDOWN, .disabled = !shell_power_available("shutdown") },
            { "Sign out", "logout", NULL, M_SIGNOUT, .disabled = !shell_power_available("signout") },
        };
        Rectangle r = h->r;
        menu_show(r.x + r.width + 8, r.y + r.height - menu_height(m, 5), m, 5, power_action);
        break;
    }
    default: break;
    }
}

static bool key_start(const Event *e)
{
    if (e->sym == XKB_KEY_Escape) {
        if (query.text[0]) {
            tf_set(&query, "");
            nresults = 0;
            return true;
        }
        if (view == VIEW_ALL) {
            view = VIEW_HOME;
            return true;
        }
        return false;
    }
    if (nresults && (e->sym == XKB_KEY_Down || e->sym == XKB_KEY_Tab)) {
        selected = (selected + 1) % nresults;
        return true;
    }
    if (nresults && e->sym == XKB_KEY_Up) {
        selected = (selected + nresults - 1) % nresults;
        return true;
    }
    if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) {
        activate_result(selected);
        return true;
    }
    char before[1024];
    str_copy(before, sizeof before, query.text);
    bool used = tf_key(&query, e);
    if (used && strcmp(before, query.text)) search();
    return used;
}

static void scroll_start(const Event *e)
{
    if (view != VIEW_ALL || query.text[0]) return;
    scroll += e->scroll * 3;
    if (scroll < 0) scroll = 0;
    if (scroll > scroll_max) scroll = scroll_max;
}

const PopupClass start_popup = {
    .open = open_start, .draw = draw_start, .click = click_start, .key = key_start, .scroll = scroll_start,
};
