// Start menu, modelled on Windows 11's: a search box over one scrolling page
// (Pinned, Recommended, then All apps by category, in a grid or in a list), the
// account and power in a footer, and search-as-you-type with a preview pane.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "shell.h"

// Ids from 100 up are reached with the keyboard.
enum {
    ID_APP = 200, ID_SHOWALL, ID_MORE, ID_RECENT, ID_VIEW, ID_CAT, ID_LETTER, ID_ALLAPP, ID_USER, ID_PLACE,
    ID_POWER, ID_FOLDERAPP, ID_JUMP, ID_BACK, ID_RESULT, ID_TAB, ID_ACTION,
};
#define ID_UNDER 89   // page items while the folder or letter index covers them
#define ID_CATICON 90 // apps on a category card (the keyboard opens the card instead)
#define ID_SCRIM 91   // around the category folder and the letter index

#define PAD 28        // margin of the page; section titles are indented by as much again
#define FOOTER_H 64
#define CELL_W 80     // at least this wide per app in the grids
#define CELL_H 84
#define MAX_PINS 64
#define MAX_REC 30
#define MAX_FILES 4000
#define MAX_RESULTS 12
#define NEW_DAYS 7    // how long an app counts as recently added

enum { PAGE_HOME, PAGE_MORE };

typedef struct {
    char *path;
    const char *name; // in path
    long long mtime, size;
    bool dir;
} File;

typedef struct {
    const App *app; // a recently added app, or else
    const File *file;
    long long time;
} Rec;

enum { R_MATH, R_APP, R_COMMAND, R_FILE, R_RUN };
enum { G_BEST, G_APPS, G_SETTINGS, G_FILES, G_RUN, G_COUNT };
static const char *group_names[G_COUNT] = { "Best match", "Apps", "Settings", "Documents", "Commands" };

typedef struct {
    int type, index, group, score;
    char title[200];
} Result;

static const struct {
    const char *name, *glyph, *cmd, *keywords;
} commands[] = {
    { "Display settings", "monitor", "exec winlose-app settings system",
      "screen resolution scale brightness sound volume network wi-fi bluetooth devices" },
    { "Personalization", "palette", "exec winlose-app settings personalization",
      "theme accent color colour background wallpaper picture" },
    { "Icon settings", "grid", "exec winlose-app settings icons", "icon theme change folder trash desktop size symbols" },
    { "Taskbar settings", "taskbar", "exec winlose-app settings taskbar",
      "alignment search task view widgets clock 24-hour" },
    { "Notification settings", "bell", "exec winlose-app settings notifications", "do not disturb focus alerts" },
    { "About your PC", "info", "exec winlose-app settings about", "system information version processor memory" },
    { "Dark mode", "moon", "dark", "light theme night" },
    { "Run", "external", "run", "command execute" },
    { "Clipboard history", "paste", "clipboard", "copy paste" },
    { "Screenshot", "image", "exec winlose-screenshot region", "snipping tool capture print screen" },
    { "Task view", "taskview", "overview", "windows overview switch" },
    { "Snap layouts", "snap", "snap", "arrange windows" },
    { "Show desktop", "monitor", "show-desktop", "minimize hide windows" },
    { "Lock", "lock", "lock", "screen" },
    { "Sleep", "sleep", "sleep", "suspend" },
    { "Restart", "restart", "restart", "reboot" },
    { "Shut down", "power", "shutdown", "turn off poweroff" },
    { "Sign out", "logout", "signout", "log off" },
};
#define NCOMMANDS (int)(sizeof commands / sizeof *commands)

static TextField query;
static bool search_mode;
static int page, tab, selected, folder = -1;
static bool pins_all, index_open;
static float scroll, scroll_max, folder_scroll, folder_max;

static const App *pinned[MAX_PINS];
static int npinned, pin_cols = 8;
static File files[MAX_FILES];
static int nfiles;
static Rec recs[MAX_REC];
static int nrecs;
static Result results[MAX_RESULTS];
static int nresults;
static bool preview; // the results have room for the preview pane

// Dragging a pinned app to another place.
static struct {
    bool down, active;
    int from;
    float x0, y0, x, y, cell;
} drag;

void start_set_search_mode(bool s) { search_mode = s; }

/* ---------------------------------------------------------------- state files */

typedef struct {
    char *key;
    long long value;
} Line;

typedef struct {
    Line *lines;
    int n, cap;
} Lines;

static void state_path(const char *name, char *out, size_t n)
{
    snprintf(out, n, "%s/winlose13/%s", xdg_state_home(), name);
}

static void lines_add(Lines *l, const char *key, long long value)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->lines = realloc(l->lines, l->cap * sizeof *l->lines);
    }
    l->lines[l->n++] = (Line){ strdup(key), value };
}

static const Line *lines_find(const Lines *l, const char *key)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->lines[i].key, key)) return &l->lines[i];
    return NULL;
}

// "key<tab>number" lines. False if the file is not there.
static bool lines_load(Lines *l, const char *name)
{
    for (int i = 0; i < l->n; i++) free(l->lines[i].key);
    l->n = 0;
    char path[700], line[1400];
    state_path(name, path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab_at = strchr(line, '\t');
        if (tab_at) *tab_at = 0;
        if (line[0]) lines_add(l, line, tab_at ? atoll(tab_at + 1) : 0);
    }
    fclose(f);
    return true;
}

static void lines_save(const Lines *l, const char *name)
{
    char dir[600], path[700];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_state_home());
    mkdir_p(dir);
    state_path(name, path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < l->n; i++) fprintf(f, "%s\t%lld\n", l->lines[i].key, l->lines[i].value);
    fclose(f);
}

static Lines known;  // every app id seen, with when (0: there from the start)
static Lines hidden; // removed from Recommended

// Notices newly installed apps, which Recommended shows for a while.
static void update_known(void)
{
    bool first = !lines_load(&known, "apps"), changed = false;
    long long now = (long long)time(NULL);
    for (int i = 0; i < apps_count(); i++) {
        const App *a = apps_get(i);
        if (a->nodisplay || lines_find(&known, a->id)) continue;
        lines_add(&known, a->id, first ? 0 : now);
        changed = true;
    }
    if (changed) lines_save(&known, "apps");
    lines_load(&hidden, "hidden-recommended");
}

/* ---------------------------------------------------------------- data */

static void scan_dir(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while (nfiles < MAX_FILES && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[1400];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(path, &st)) continue;
        bool link = S_ISLNK(st.st_mode);
        if (link && stat(path, &st)) continue;
        if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) continue;
        File *f = &files[nfiles++];
        f->path = strdup(path);
        f->name = strrchr(f->path, '/') + 1;
        f->mtime = st.st_mtime;
        f->size = st.st_size;
        f->dir = S_ISDIR(st.st_mode);
        if (f->dir && !link && depth) scan_dir(path, depth - 1);
    }
    closedir(d);
}

static int newest_first(const void *a, const void *b)
{
    long long x = ((const File *)a)->mtime, y = ((const File *)b)->mtime;
    return x < y ? 1 : x > y ? -1 : 0;
}

// The user's folders, a few levels deep, for Recommended and search.
static void scan_files(void)
{
    for (int i = 0; i < nfiles; i++) free(files[i].path);
    nfiles = 0;
    static const char *keys[] = { "DESKTOP", "DOCUMENTS", "DOWNLOAD", "PICTURES", "MUSIC", "VIDEOS" };
    char seen[6][600];
    for (int k = 0; k < 6; k++) {
        str_copy(seen[k], sizeof seen[k], user_dir(keys[k]));
        bool again = !strcmp(seen[k], home_dir());
        for (int j = 0; j < k; j++) again |= !strcmp(seen[j], seen[k]);
        if (!again) scan_dir(seen[k], 3);
    }
    if (nfiles) qsort(files, nfiles, sizeof *files, newest_first);
}

static void build_recs(void)
{
    long long since = (long long)time(NULL) - NEW_DAYS * 86400;
    nrecs = 0;
    // New apps, newest first, merged with the newest files.
    const App *fresh[MAX_REC];
    long long when[MAX_REC];
    int nfresh = 0;
    for (int i = 0; i < apps_count() && nfresh < MAX_REC; i++) {
        const App *a = apps_get(i);
        const Line *k = a->nodisplay ? NULL : lines_find(&known, a->id);
        if (!k || k->value <= since || lines_find(&hidden, a->id)) continue;
        int j = nfresh++;
        while (j > 0 && when[j - 1] < k->value) fresh[j] = fresh[j - 1], when[j] = when[j - 1], j--;
        fresh[j] = a;
        when[j] = k->value;
    }
    for (int i = 0, f = 0; nrecs < MAX_REC;) {
        while (f < nfiles && (files[f].dir || lines_find(&hidden, files[f].path))) f++;
        if (i < nfresh && (f >= nfiles || when[i] >= files[f].mtime)) {
            recs[nrecs++] = (Rec){ fresh[i], NULL, when[i] };
            i++;
        } else if (f < nfiles) {
            recs[nrecs++] = (Rec){ NULL, &files[f], files[f].mtime };
            f++;
        } else
            break;
    }
}

static void add_pinned(const App *a)
{
    if (!a || a->nodisplay || npinned >= MAX_PINS) return;
    for (int i = 0; i < npinned; i++)
        if (pinned[i] == a) return;
    pinned[npinned++] = a;
}

static void collect_pinned(void)
{
    npinned = 0;
    if (strcmp(cfg.start_pinned, "auto")) {
        for (const char *p = cfg.start_pinned; *p;) {
            size_t n = strcspn(p, ",");
            char id[128];
            snprintf(id, sizeof id, "%.*s", (int)n, p);
            add_pinned(apps_find(id));
            p += n + (p[n] == ',');
        }
        return;
    }
    // Winlose13's own apps plus well-known ones when installed; everything else is in All apps.
    static const char *first[] = {
        "winlose-files", "firefox", "firefox-esr", "org.mozilla.firefox", "chromium", "google-chrome",
        "winlose-terminal", "winlose-notepad", "winlose-calc", "winlose-photos", "winlose-monitor", "winlose-settings",
        "thunderbird", "org.mozilla.Thunderbird", "libreoffice-writer", "libreoffice-calc", "code", "codium",
        "vlc", "mpv", "gimp", "org.gimp.GIMP", "inkscape", "org.inkscape.Inkscape", "org.telegram.desktop",
        "discord", "steam", "com.obsproject.Studio",
    };
    for (size_t i = 0; i < sizeof first / sizeof *first; i++) add_pinned(apps_find(first[i]));
}

static void save_pinned(void)
{
    char out[sizeof cfg.start_pinned] = "";
    size_t len = 0;
    for (int i = 0; i < npinned && len < sizeof out - 130; i++)
        len += snprintf(out + len, sizeof out - len, "%s%s", i ? "," : "", pinned[i]->id);
    str_copy(cfg.start_pinned, sizeof cfg.start_pinned, out);
    config_save();
}

static int pin_index(const App *a)
{
    for (int i = 0; i < npinned; i++)
        if (pinned[i] == a) return i;
    return -1;
}

static void unpin(int i)
{
    if (i < 0 || i >= npinned) return;
    memmove(&pinned[i], &pinned[i + 1], sizeof *pinned * (npinned - i - 1));
    npinned--;
    save_pinned();
}

static void move_pin(int from, int to)
{
    if (from < 0 || from >= npinned || to < 0 || to >= npinned || from == to) return;
    const App *a = pinned[from];
    if (from < to) memmove(&pinned[from], &pinned[from + 1], sizeof *pinned * (to - from));
    else memmove(&pinned[to + 1], &pinned[to], sizeof *pinned * (from - to));
    pinned[to] = a;
    save_pinned();
}

/* ---------------------------------------------------------------- categories */

enum { C_ACCESS, C_CREATIVE, C_DEV, C_FUN, C_GAMES, C_INFO, C_WORK, C_SOCIAL, C_TOOLS, C_OTHER, NCAT };

static const char *cat_names[NCAT] = {
    "Accessibility", "Creativity", "Developer tools", "Entertainment", "Games", "Information & reading",
    "Productivity", "Social", "Utilities & tools", "Other",
};

// The first rule with one of the entry's Categories wins.
static const struct {
    int cat;
    const char *names;
} rules[] = {
    { C_ACCESS, "Accessibility" },
    { C_GAMES, "Game" },
    { C_DEV, "Development;IDE;Debugger;WebDevelopment" },
    { C_SOCIAL, "InstantMessaging;Chat;IRCClient;VideoConference;Telephony" },
    { C_WORK, "Office;WebBrowser;Email;TextEditor;Calendar;WordProcessor;Spreadsheet;Presentation" },
    { C_CREATIVE, "Graphics;Photography;AudioVideoEditing" },
    { C_FUN, "AudioVideo;Audio;Video;Player;Music;TV" },
    { C_INFO, "Education;Science;Documentation;News;Literature;Dictionary" },
    { C_TOOLS, "Utility;System;Settings;FileTools;FileManager;TerminalEmulator;Monitor;Calculator;Archiving" },
};

static int *cat_apps[NCAT];
static int cat_n[NCAT], cat_cap[NCAT];

// Whether two ";" separated lists share an entry.
static bool shares(const char *list, const char *with)
{
    for (const char *p = list; *p;) {
        size_t n = strcspn(p, ";");
        for (const char *q = with; n && *q;) {
            size_t m = strcspn(q, ";");
            if (m == n && !strncmp(p, q, n)) return true;
            q += m + (q[m] == ';');
        }
        p += n + (p[n] == ';');
    }
    return false;
}

static void cat_add(int c, int app)
{
    if (cat_n[c] == cat_cap[c]) {
        cat_cap[c] = cat_cap[c] ? cat_cap[c] * 2 : 16;
        cat_apps[c] = realloc(cat_apps[c], cat_cap[c] * sizeof **cat_apps);
    }
    cat_apps[c][cat_n[c]++] = app;
}

static void build_categories(void)
{
    for (int c = 0; c < NCAT; c++) cat_n[c] = 0;
    for (int i = 0; i < apps_count(); i++) {
        const App *a = apps_get(i);
        if (a->nodisplay) continue;
        int c = C_OTHER;
        for (size_t r = 0; r < sizeof rules / sizeof *rules; r++)
            if (shares(a->categories, rules[r].names)) {
                c = rules[r].cat;
                break;
            }
        cat_add(c, i);
    }
    for (int c = 0; c < C_OTHER; c++) // a card of its own needs two apps
        if (cat_n[c] == 1) {
            cat_add(C_OTHER, cat_apps[c][0]);
            cat_n[c] = 0;
        }
}

// The header an app goes under in the grid and list views.
static int letter_of(const char *name)
{
    unsigned char c = (unsigned char)name[0];
    if (c < 0x80) return c >= 'a' && c <= 'z' ? c - 32 : c >= 'A' && c <= 'Z' ? c : '#';
    if ((c == 0xD0 || c == 0xD1) && name[1]) { // Cyrillic
        int cp = (c & 0x1F) << 6 | (name[1] & 0x3F);
        if (cp >= 0x430 && cp <= 0x44F) cp -= 0x20;
        if (cp >= 0x410 && cp <= 0x42F) return cp;
    }
    return '#';
}

static void letter_text(int letter, char *out)
{
    if (letter < 0x80) out[0] = (char)letter, out[1] = 0;
    else out[0] = (char)(0xC0 | letter >> 6), out[1] = (char)(0x80 | (letter & 0x3F)), out[2] = 0;
}

/* ---------------------------------------------------------------- text */

// "Just now", "3h ago", "Yesterday at 14:20", "Tuesday at 02:16", "27 November".
static void when(long long t, char *out, size_t n)
{
    time_t now = time(NULL), then = (time_t)t;
    long long d = (long long)now - t;
    if (d < 60) {
        str_copy(out, n, "Just now");
        return;
    }
    if (d < 3600) {
        snprintf(out, n, "%lldm ago", d / 60);
        return;
    }
    struct tm a = *localtime(&now), b = *localtime(&then);
    char at[16];
    strftime(at, sizeof at, cfg.clock24 ? "%H:%M" : "%I:%M %p", &b);
    struct tm a0 = a, b0 = b;
    a0.tm_hour = b0.tm_hour = 12;
    a0.tm_min = a0.tm_sec = b0.tm_min = b0.tm_sec = 0;
    long days = lround(difftime(mktime(&a0), mktime(&b0)) / 86400);
    if (days <= 0) snprintf(out, n, "%lldh ago", d / 3600);
    else if (days == 1) snprintf(out, n, "Yesterday at %s", at);
    else if (days < 7) {
        char day[32];
        strftime(day, sizeof day, "%A", &b);
        snprintf(out, n, "%s at %s", day, at);
    } else
        strftime(out, n, a.tm_year == b.tm_year ? "%-d %B" : "%-d %B %Y", &b);
}

// A file's folder, relative to home.
static void folder_of(const char *path, char *out, size_t n)
{
    snprintf(out, n, "%.*s", (int)(strrchr(path, '/') - path), path);
    size_t h = strlen(home_dir());
    if (!strncmp(out, home_dir(), h) && out[h] == '/') memmove(out, out + h + 1, strlen(out + h + 1) + 1);
}

/* ---------------------------------------------------------------- search */

static int keyword_score(const char *keywords, const char *q)
{
    for (const char *p = keywords; *p;) {
        size_t n = strcspn(p, "; ");
        char word[64];
        snprintf(word, sizeof word, "%.*s", (int)n, p);
        if (word[0] && str_match_score(word, q) >= 100 && str_icontains(word, q)) return 1;
        p += n + (p[n] != 0);
    }
    return 0;
}

static Result found[256];
static int nfound;

static void consider(int type, int index, int group, int score, const char *title)
{
    static const int tab_of[G_COUNT] = { 0, 1, 3, 2, 0 };
    if (score <= 0 || nfound >= (int)(sizeof found / sizeof *found) || (tab && tab_of[group] != tab)) return;
    Result *r = &found[nfound++];
    *r = (Result){ .type = type, .index = index, .group = group, .score = score };
    str_copy(r->title, sizeof r->title, title);
}

static int by_score(const void *a, const void *b)
{
    const Result *x = a, *y = b;
    if (x->score != y->score) return y->score - x->score;
    return x->index - y->index; // files are newest first, apps and commands in order
}

static void search(void)
{
    nresults = nfound = selected = 0;
    const char *q = query.text;
    if (!*q) return;
    double v;
    bool mathy = strpbrk(q, "+-*/^%") || strstr(q, "×") || strstr(q, "÷");
    if (mathy && eval_expr(q, &v)) {
        char num[64], title[96];
        format_number(v, num, sizeof num);
        snprintf(title, sizeof title, "= %s", num);
        consider(R_MATH, 0, G_BEST, 100000, title);
    }
    for (int i = 0; i < apps_count(); i++) {
        const App *a = apps_get(i);
        if (a->nodisplay) continue;
        int s = str_match_score(a->name, q);
        if (!s) s = str_match_score(a->id, q) / 4;
        if (s <= 0 && keyword_score(a->keywords, q)) s = 50;
        consider(R_APP, i, G_APPS, s > 0 ? s + 2000 : 0, a->name);
    }
    for (int i = 0; i < NCOMMANDS; i++) {
        int s = str_match_score(commands[i].name, q);
        if (s <= 0 && keyword_score(commands[i].keywords, q)) s = 40;
        consider(R_COMMAND, i, G_SETTINGS, s > 0 ? s + 1000 : 0, commands[i].name);
    }
    for (int i = 0; i < nfiles; i++) {
        int s = str_match_score(files[i].name, q);
        consider(R_FILE, i, G_FILES, s > 0 ? s / 2 + 500 : 0, files[i].name);
    }
    char first[128];
    snprintf(first, sizeof first, "%.*s", (int)strcspn(q, " "), q);
    if (first[0] && !strchr(first, '/') && have_cmd(first)) consider(R_RUN, 0, G_RUN, 1, q);
    if (!nfound) return;
    qsort(found, nfound, sizeof *found, by_score);

    // The best match on its own, then the rest grouped by kind.
    results[nresults] = found[0];
    results[nresults++].group = G_BEST;
    static const int most[G_COUNT] = { 0, 4, 3, 4, 1 };
    for (int g = G_APPS; g < G_COUNT; g++) {
        int limit = tab ? MAX_RESULTS : most[g], n = 0;
        for (int i = 1; i < nfound && n < limit && nresults < MAX_RESULTS; i++)
            if (found[i].group == g) results[nresults++] = found[i], n++;
    }
}

/* ---------------------------------------------------------------- actions */

static void launch(const App *a)
{
    popup_close();
    apps_launch(a);
}

static void open_file(const char *path)
{
    char copy[1400];
    str_copy(copy, sizeof copy, path);
    popup_close();
    open_path(copy);
}

static void open_location(const char *path)
{
    char dir[1400];
    snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(path, '/') - path), path);
    char q[2900], cmd[3000];
    shell_quote(q, sizeof q, dir);
    snprintf(cmd, sizeof cmd, "exec winlose-app files %s", q);
    popup_close();
    spawn(cmd);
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
    else if (!strcmp(c, "run")) popup_open(POP_RUN);
    else if (!strcmp(c, "clipboard")) popup_open(POP_CLIPBOARD);
    else if (!strcmp(c, "show-desktop")) {
        popup_close();
        toplevel_show_desktop();
    } else if (!strncmp(c, "exec ", 5)) {
        popup_close();
        spawn(c);
    } else
        shell_power(c);
}

static void open_rec(int i)
{
    if (i < 0 || i >= nrecs) return;
    if (recs[i].app) launch(recs[i].app);
    else open_file(recs[i].file->path);
}

static void activate_result(int i)
{
    if (i < 0 || i >= nresults) return;
    Result r = results[i];
    switch (r.type) {
    case R_APP: launch(apps_get(r.index)); break;
    case R_COMMAND: run_command(commands[r.index].cmd); break;
    case R_FILE: open_file(files[r.index].path); break;
    case R_MATH:
        wl_copy(r.title + 2);
        popup_close();
        break;
    case R_RUN:
        popup_close();
        spawn(r.title);
        break;
    }
}

enum {
    A_OPEN = 1, A_PIN, A_UNPIN, A_TASKBAR, A_UNTASKBAR, A_LOCATION, A_COPYPATH, A_HIDE, A_FRONT, A_LEFT, A_RIGHT,
    A_ACCOUNT, A_LOCK, A_SIGNOUT, A_SLEEP, A_SHUTDOWN, A_RESTART, A_CATEGORY, A_GRID, A_LIST, A_ICON,
};

// What the context menu or preview pane acts on.
static const App *target_app;
static char target_path[1400];

typedef struct {
    int id;
    const char *glyph, *label;
} Action;

static int result_actions(const Result *r, Action *out)
{
    int n = 0;
    if (r->type == R_MATH) {
        out[n++] = (Action){ A_OPEN, "copy", "Copy result" };
        return n;
    }
    out[n++] = (Action){ A_OPEN, "external", r->type == R_RUN ? "Run" : "Open" };
    if (r->type == R_APP) {
        const App *a = apps_get(r->index);
        out[n++] = pin_index(a) >= 0 ? (Action){ A_UNPIN, "unpin", "Unpin from Start" }
                                     : (Action){ A_PIN, "pin", "Pin to Start" };
        out[n++] = taskbar_pinned(a) ? (Action){ A_UNTASKBAR, "unpin", "Unpin from taskbar" }
                                     : (Action){ A_TASKBAR, "pin", "Pin to taskbar" };
        out[n++] = (Action){ A_ICON, "image", "Change icon" };
        out[n++] = (Action){ A_LOCATION, "folder", "Open file location" };
    } else if (r->type == R_FILE) {
        out[n++] = (Action){ A_LOCATION, "folder", "Open file location" };
        out[n++] = (Action){ A_COPYPATH, "copy", "Copy path" };
    }
    return n;
}

static void act(int id)
{
    const App *a = target_app;
    switch (id) {
    case A_OPEN:
        if (a) launch(a);
        else if (target_path[0]) open_file(target_path);
        break;
    case A_PIN:
        add_pinned(a);
        save_pinned();
        break;
    case A_UNPIN: unpin(pin_index(a)); break;
    case A_FRONT: move_pin(pin_index(a), 0); break;
    case A_LEFT: move_pin(pin_index(a), pin_index(a) - 1); break;
    case A_RIGHT: move_pin(pin_index(a), pin_index(a) + 1); break;
    case A_TASKBAR:
    case A_UNTASKBAR: taskbar_pin(a, id == A_TASKBAR); break;
    case A_LOCATION: open_location(a ? a->path : target_path); break;
    case A_ICON: {
        char key[160];
        snprintf(key, sizeof key, "app:%s", a->id);
        popup_close();
        icons_choose(key);
        break;
    }
    case A_COPYPATH:
        wl_copy(target_path);
        popup_close();
        break;
    case A_HIDE:
        lines_load(&hidden, "hidden-recommended");
        lines_add(&hidden, a ? a->id : target_path, (long long)time(NULL));
        lines_save(&hidden, "hidden-recommended");
        build_recs();
        break;
    case A_ACCOUNT:
        popup_close();
        spawn("exec winlose-app settings system");
        break;
    case A_LOCK: shell_power("lock"); break;
    case A_SIGNOUT: shell_power("signout"); break;
    case A_SLEEP: shell_power("sleep"); break;
    case A_SHUTDOWN: shell_power("shutdown"); break;
    case A_RESTART: shell_power("restart"); break;
    case A_CATEGORY:
    case A_GRID:
    case A_LIST:
        str_copy(cfg.start_view, sizeof cfg.start_view,
                 id == A_GRID ? "grid" : id == A_LIST ? "list" : "category");
        config_save();
        break;
    }
    popup_redraw();
}

/* ---------------------------------------------------------------- views */

// A section title, with an optional button at the right end.
static void section(Ui *u, const char *title, const char *button, int id, const char *glyph)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(40) }, .padding = { PAD, button ? PAD - 8 : PAD, 0, 0 },
                               .childAlignment.y = CENTER_Y } }) {
        lay_label(FW_SEMIBOLD, 14, T.text, title);
        if (button) {
            Decor d = { .radius = 4, .hit = id, .fill = ui_hot(u, id, 0) ? T.card_hover : BLANK };
            float w = gfx_text_w(FW_REGULAR, 12, button) + 34;
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(w), FIXED(28) }, .padding = { 10, 0, 0, 0 }, .childGap = 6,
                                       .childAlignment.y = CENTER_Y },
                           .custom = lay_decor(d) }) {
                lay_text(FW_REGULAR, 12, T.text, button);
                lay_glyph(glyph, 10, T.text2);
            }
        }
    }
}

static void message(const char *text)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { PAD, PAD, 4, 8 } } }) {
        lay_label(FW_REGULAR, 12, T.text2, text);
    }
}

// A name on up to two centred lines, as under Start's icons.
static void paint_name(Rectangle r, const void *data)
{
    const char *s = *(const char *const *)data;
    char first[128];
    int at = gfx_break_name(FW_REGULAR, 12, s, r.width, first, sizeof first);
    gfx_text_center(FW_REGULAR, 12, (Rectangle){ r.x, r.y, r.width, 14 }, T.text, first);
    if (!s[at]) return;
    float w = fminf(gfx_text_w(FW_REGULAR, 12, s + at), r.width);
    gfx_text_fit(FW_REGULAR, 12, r.x + (r.width - w) / 2, r.y + 15, r.width, T.text, s + at);
}

// An app in a grid: a 32px icon with its name underneath.
static void app_cell(Ui *u, int id, int arg, const App *a, float width)
{
    bool held = ui_held(u, id, arg);
    Decor highlight = { .radius = 4, .fill = held ? T.card_press : ui_hot(u, id, arg) ? T.card_hover : BLANK };
    if (drag.active) highlight.fill = BLANK;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(CELL_H) }, .padding = { 2, 2, 2, 2 } },
                   .custom = lay_decor((Decor){ .hit = id, .arg = arg }) }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .padding = { 2, 2, 10, 0 },
                                   .childAlignment.x = CENTER_X },
                       .custom = lay_decor(highlight) }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(32), FIXED(32) }, .childAlignment = { CENTER_X, CENTER_Y } } }) {
                lay_app(a, a->name, held ? 28 : 32);
            }
            lay_space(FIXED(0), FIXED(6));
            const char *name = a->name;
            lay_paint(GROW, FIXED(30), paint_name, &name, sizeof name);
        }
    }
}

static void rec_item(Ui *u, int i, float width)
{
    const Rec *r = &recs[i];
    char detail[64];
    if (r->app) str_copy(detail, sizeof detail, "Recently added");
    else when(r->time, detail, sizeof detail);
    const char *name = r->app ? r->app->name : r->file->name;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(52) }, .padding = { 8, 8, 0, 0 }, .childGap = 12,
                               .childAlignment.y = CENTER_Y },
                   .custom = lay_decor((Decor){ .radius = 4, .hit = ID_RECENT, .arg = i,
                                                .fill = ui_hot(u, ID_RECENT, i) ? T.card_hover : BLANK }) }) {
        if (r->app) lay_app(r->app, name, 32);
        else lay_file(r->file->path, r->file->dir, 32);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .childGap = 5 } }) {
            lay_label(FW_REGULAR, 13, T.text, name);
            lay_label(FW_REGULAR, 12, T.text2, detail);
        }
    }
}

// rows of Recommended, from the start of the list
static void rec_grid(Ui *u, float width, int cols, int count)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { PAD - 8, PAD - 8, 0, 0 }, .childGap = 4 } }) {
        float w = floorf((width - 2 * (PAD - 8)) / cols);
        for (int first = 0; first < count; first += cols)
            CLAY_AUTO_ID({ 0 }) {
                for (int i = first; i < count && i < first + cols; i++) rec_item(u, i, w);
            }
    }
}

// The apps of a category on its card: three, and the next four in miniature.
static void card_slot(Ui *u, int c, int k, float size)
{
    int n = cat_n[c];
    if (k < 3 || n <= 4) {
        if (k >= n) {
            lay_space(FIXED(size), FIXED(size));
            return;
        }
        int app = cat_apps[c][k];
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(size), FIXED(size) }, .childAlignment = { CENTER_X, CENTER_Y } },
                       .custom = lay_decor((Decor){ .radius = 6, .hit = ID_CATICON, .arg = app,
                                                    .fill = ui_hot(u, ID_CATICON, app) ? T.card_hover : BLANK }) }) {
            lay_app(apps_get(app), apps_get(app)->name, 32);
        }
        return;
    }
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(size), FIXED(size) }, .childGap = 4,
                               .childAlignment = { CENTER_X, CENTER_Y } } }) {
        for (int row = 0; row < 2; row++)
            CLAY_AUTO_ID({ .layout.childGap = 4 }) {
                for (int i = 3 + row * 2; i < 5 + row * 2; i++) {
                    if (i < n) lay_app(apps_get(cat_apps[c][i]), apps_get(cat_apps[c][i])->name, 15);
                    else lay_space(FIXED(15), FIXED(15));
                }
            }
    }
}

static void category_view(Ui *u, float width)
{
    int cols = width >= 560 ? 4 : width >= 400 ? 3 : 2;
    float inner = width - 2 * PAD, gap = 24;
    float size = floorf((inner - (cols - 1) * gap) / cols);
    if (size > 148) size = 148;
    gap = floorf((inner - cols * size) / (cols - 1));
    float slot = floorf((size - 3 * 16) / 2);
    int shown[NCAT], nshown = 0;
    for (int c = 0; c < NCAT; c++)
        if (cat_n[c]) shown[nshown++] = c;
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { PAD, PAD, 4, 0 }, .childGap = 12 } }) {
        for (int first = 0; first < nshown; first += cols) {
            CLAY_AUTO_ID({ .layout.childGap = (uint16_t)gap }) {
                for (int k = first; k < nshown && k < first + cols; k++) {
                    int c = shown[k];
                    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(size), FIT }, .childGap = 10,
                                               .childAlignment.x = CENTER_X } }) {
                        bool hot = ui_hot(u, ID_CAT, c);
                        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(size), FIXED(size) },
                                                   .padding = CLAY_PADDING_ALL(16), .childGap = 16 },
                                       .custom = lay_decor((Decor){ .radius = 8, .border = 1, .line = T.stroke,
                                                                    .fill = hot ? T.card_hover : T.card,
                                                                    .hit = ID_CAT, .arg = c }) }) {
                            for (int row = 0; row < 2; row++)
                                CLAY_AUTO_ID({ .layout.childGap = 16 }) {
                                    card_slot(u, c, row * 2, slot);
                                    card_slot(u, c, row * 2 + 1, slot);
                                }
                        }
                        CLAY_AUTO_ID({ .layout.sizing = { FIXED(size), FIT } }) {
                            lay_label_center(FW_REGULAR, 12, T.text, cat_names[c]);
                        }
                    }
                }
            }
        }
    }
}

static void letter_header(Ui *u, int letter, bool with_id)
{
    char text[4];
    letter_text(letter, text);
    Decor d = { .radius = 4, .hit = ID_LETTER, .arg = letter,
                .fill = ui_hot(u, ID_LETTER, letter) ? T.card_hover : BLANK };
    CLAY(with_id ? CLAY_IDI("start-letter", letter) : CLAY_IDI("start-letter-again", letter),
         { .layout = { .sizing = { FIXED(32), FIXED(32) }, .childAlignment = { CENTER_X, CENTER_Y } },
           .custom = lay_decor(d) }) {
        lay_text(FW_SEMIBOLD, 13, T.text, text);
    }
}

// All apps in alphabetical order under letter headers, as a grid or as a list.
static void letter_view(Ui *u, float width, int cols, bool list)
{
    float cell = floorf((width - 2 * (PAD - 8)) / cols);
    int shown[16], n = 0, letter = 0;
    static bool seen[0x500];
    memset(seen, 0, sizeof seen);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT },
                               .padding = { PAD - 8, PAD - 8, 0, 0 } } }) {
        for (int i = 0; i <= apps_count(); i++) {
            const App *a = i < apps_count() ? apps_get(i) : NULL;
            if (a && a->nodisplay) continue;
            int next = a ? letter_of(a->name) : 0;
            if (n && (n == cols || next != letter || !a)) {
                CLAY_AUTO_ID({ 0 }) {
                    for (int k = 0; k < n; k++) app_cell(u, ID_ALLAPP, shown[k], apps_get(shown[k]), cell);
                }
                n = 0;
            }
            if (!a) break;
            if (next != letter) {
                letter = next;
                CLAY_AUTO_ID({ .layout = { .padding = { list ? 0 : 4, 0, 2, 2 } } }) {
                    letter_header(u, letter, !seen[letter]);
                }
                seen[letter] = true;
            }
            if (!list) {
                shown[n++] = i;
                continue;
            }
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(40) }, .padding = { 4, 8, 0, 0 }, .childGap = 14,
                                       .childAlignment.y = CENTER_Y },
                           .custom = lay_decor((Decor){ .radius = 4, .hit = ID_ALLAPP, .arg = i,
                                                        .fill = ui_hot(u, ID_ALLAPP, i) ? T.card_hover : BLANK }) }) {
                lay_app(a, a->name, 24);
                lay_label(FW_REGULAR, 13, T.text, a->name);
            }
        }
    }
}

static void view_home(Ui *u, float width, float height)
{
    int cols = (int)(width / CELL_W);
    cols = cols < 3 ? 3 : cols > 8 ? 8 : cols;
    pin_cols = cols;
    float cell = floorf((width - 2 * (PAD - 8)) / cols);
    drag.cell = cell;

    CLAY(CLAY_ID("start-page"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(height) },
                                              .padding = { 0, 0, 8, 16 } },
                                  .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
        /* Pinned: two rows unless expanded */
        section(u, "Pinned", npinned > 2 * cols ? pins_all ? "Show less" : "Show all" : NULL, ID_SHOWALL,
                pins_all ? "chevron-up" : "chevron-down");
        int count = pins_all || npinned < 2 * cols ? npinned : 2 * cols;
        int order[MAX_PINS];
        for (int i = 0; i < npinned; i++) order[i] = i;
        int gap = -1;
        if (drag.active && drag.from < count) { // make room where it would land
            Rectangle g = lay_rect(CLAY_ID("start-pins"));
            int col = (int)floorf((drag.x - g.x - (PAD - 8)) / cell), row = (int)floorf((drag.y - g.y) / CELL_H);
            gap = (row < 0 ? 0 : row) * cols + (col < 0 ? 0 : col >= cols ? cols - 1 : col);
            gap = gap >= count ? count - 1 : gap;
            int n = 0;
            for (int i = 0; i < npinned; i++) {
                if (i == drag.from) continue;
                if (n == gap) order[n++] = drag.from;
                order[n++] = i;
            }
            if (n == gap) order[n++] = drag.from;
        }
        if (!npinned) message("Pin apps here: right-click one under All and choose \"Pin to Start\".");
        CLAY(CLAY_ID("start-pins"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT },
                                                  .padding = { PAD - 8, PAD - 8, 0, 0 } } }) {
            for (int first = 0; first < count; first += cols)
                CLAY_AUTO_ID({ 0 }) {
                    for (int i = first; i < count && i < first + cols; i++) {
                        if (i == gap) lay_space(FIXED(cell), FIXED(CELL_H));
                        else app_cell(u, ID_APP, order[i], pinned[order[i]], cell);
                    }
                }
        }

        /* Recommended */
        lay_space(FIXED(0), FIXED(12));
        int rcols = width >= 560 ? 3 : width >= 360 ? 2 : 1;
        section(u, "Recommended", nrecs > 2 * rcols ? "More" : NULL, ID_MORE, "chevron-right");
        if (nrecs) rec_grid(u, width, rcols, nrecs < 2 * rcols ? nrecs : 2 * rcols);
        else message("Files you save and apps you install show up here.");

        /* All */
        lay_space(FIXED(0), FIXED(12));
        bool grid = !strcmp(cfg.start_view, "grid"), list = !strcmp(cfg.start_view, "list");
        section(u, "All", grid ? "View: Grid" : list ? "View: List" : "View: Category", ID_VIEW, "chevron-down");
        if (grid || list) letter_view(u, width, list ? 1 : cols, list);
        else category_view(u, width);
    }
}

// Everything in Recommended, after "More".
static void view_more(Ui *u, float width, float height)
{
    CLAY(CLAY_ID("start-page"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(height) },
                                              .padding = { 0, 0, 8, 16 } },
                                  .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
        section(u, "Recommended", "Back", ID_BACK, "chevron-left");
        if (nrecs) rec_grid(u, width, width >= 440 ? 2 : 1, nrecs);
        else message("Nothing here yet.");
    }
}

// Search (Win+S) before anything is typed: top apps and recent files.
static void view_top(Ui *u, float width, float height)
{
    int apps = (int)((height - 40) / 46);
    apps = apps < 1 ? 1 : apps > 6 ? 6 : apps;
    if (apps > npinned) apps = npinned;
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(height) } },
                   .clip = { .vertical = true } }) {
        lay_space(FIXED(0), FIXED(4));
        section(u, "Top apps", NULL, 0, NULL);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .padding = { PAD - 8, PAD - 8, 0, 0 },
                                   .childGap = 2 } }) {
            for (int i = 0; i < apps; i++)
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(44) }, .padding = { 8, 8, 0, 0 }, .childGap = 14,
                                           .childAlignment.y = CENTER_Y },
                               .custom = lay_decor((Decor){ .radius = 6, .hit = ID_APP, .arg = i,
                                                            .fill = ui_hot(u, ID_APP, i) ? T.card_hover : BLANK }) }) {
                    lay_app(pinned[i], pinned[i]->name, 28);
                    lay_label(FW_REGULAR, 13.5f, T.text, pinned[i]->name);
                }
        }
        int rows = (int)((height - 44 - apps * 46 - 14 - 40) / 56), cols = width >= 440 ? 2 : 1;
        if (rows >= 1 && nrecs) {
            lay_space(FIXED(0), FIXED(14));
            section(u, "Recent", NULL, 0, NULL);
            rec_grid(u, width, cols, nrecs < rows * cols ? nrecs : rows * cols);
        }
    }
}

/* ---- search results ---- */

static void paint_marker(Rectangle r, const void *data)
{
    gfx_rect((Rectangle){ r.x, r.y + r.height / 2 - 8, 3, 16 }, 1.5f, T.accent);
}

// The picture for a search result.
static void result_icon(const Result *res, float size)
{
    switch (res->type) {
    case R_APP: lay_app(apps_get(res->index), res->title, size); break;
    case R_FILE: lay_file(files[res->index].path, files[res->index].dir, size); break;
    case R_MATH: lay_appicon("calc", size); break;
    default:
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(size), FIXED(size) }, .childAlignment = { CENTER_X, CENTER_Y } },
                       .custom = lay_decor((Decor){ .radius = size / 6, .fill = T.accent_soft }) }) {
            lay_glyph(res->type == R_COMMAND ? commands[res->index].glyph : "terminal", size * 0.56f, T.text);
        }
    }
}

static const char *result_kind(const Result *r)
{
    switch (r->type) {
    case R_APP: return "App";
    case R_COMMAND: return "System";
    case R_FILE: return files[r->index].dir ? "Folder" : "File";
    case R_MATH: return "Calculator";
    default: return "Command line";
    }
}

static void result_row(Ui *u, int i, float width, float height)
{
    const Result *res = &results[i];
    Decor d = { .radius = 6, .hit = ID_RESULT, .arg = i };
    if (i == selected) d.fill = T.card_hover, d.paint = paint_marker;
    else if (ui_hot(u, ID_RESULT, i)) d.fill = T.card;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(height) }, .padding = { 14, 10, 0, 0 },
                               .childGap = 12, .childAlignment.y = CENTER_Y },
                   .custom = lay_decor(d) }) {
        result_icon(res, i == 0 ? 36 : 24);
        if (i)
            lay_label(FW_REGULAR, 13, T.text, res->title);
        else
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .childGap = 6 } }) {
                lay_label(FW_SEMIBOLD, 14, T.text, res->title);
                lay_label(FW_REGULAR, 12, T.text2, result_kind(res));
            }
    }
}

static void preview_row(const char *label, const char *value)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(26) }, .childGap = 12, .childAlignment.y = CENTER_Y } }) {
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(96), FIT } }) {
            lay_label(FW_REGULAR, 12, T.text2, label);
        }
        lay_label_right(FW_REGULAR, 12, T.text, value);
    }
}

// The selected result, larger, with what can be done with it.
static void preview_pane(Ui *u, float width, float height)
{
    if (selected >= nresults) return;
    const Result *r = &results[selected];
    Action actions[6];
    int n = result_actions(r, actions);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIXED(height) },
                               .padding = { 20, 20, 28, 12 }, .childAlignment.x = CENTER_X },
                   .clip = { .vertical = true },
                   .custom = lay_decor((Decor){ .radius = 8, .fill = T.card, .border = 1, .line = T.stroke }) }) {
        result_icon(r, 56);
        lay_space(FIXED(0), FIXED(14));
        lay_label_center(FW_SEMIBOLD, 18, T.text, r->title);
        lay_space(FIXED(0), FIXED(8));
        lay_label_center(FW_REGULAR, 12, T.text2, result_kind(r));
        lay_space(FIXED(0), FIXED(18));
        lay_line();
        if (r->type == R_FILE) {
            const File *f = &files[r->index];
            char where[1400], at[64], size[32];
            folder_of(f->path, where, sizeof where);
            when(f->mtime, at, sizeof at);
            format_size(f->size, size, sizeof size);
            lay_space(FIXED(0), FIXED(8));
            preview_row("Location", where);
            preview_row("Modified", at);
            if (!f->dir) preview_row("Size", size);
            lay_space(FIXED(0), FIXED(8));
            lay_line();
        }
        lay_space(FIXED(0), FIXED(8));
        for (int i = 0; i < n; i++) {
            Decor d = { .radius = 4, .hit = ID_ACTION, .arg = actions[i].id,
                        .fill = ui_hot(u, ID_ACTION, actions[i].id) ? T.card_hover : BLANK };
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(34) }, .padding = { 10, 10, 0, 0 }, .childGap = 12,
                                       .childAlignment.y = CENTER_Y },
                           .custom = lay_decor(d) }) {
                lay_glyph(actions[i].glyph, 15, T.text);
                lay_label(FW_REGULAR, 13, T.text, actions[i].label);
            }
        }
    }
}

static const char *tab_names[] = { "All", "Apps", "Documents", "Settings" };

static void result_list(Ui *u, float width, float height);

static void view_results(Ui *u, float width, float height)
{
    preview = width >= 560;
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(height) } }, .clip = { .vertical = true } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(48) }, .padding = { PAD, PAD, 0, 0 }, .childGap = 6,
                                   .childAlignment.y = CENTER_Y } }) {
            for (int i = 0; i < 4; i++) {
                bool on = tab == i;
                Decor d = { .radius = 15, .hit = ID_TAB, .arg = i, .border = 1, .line = on ? T.accent : T.stroke,
                            .fill = on ? T.accent : ui_hot(u, ID_TAB, i) ? T.card_hover : T.card };
                CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(30) }, .padding = { 14, 14, 9, 0 } },
                               .custom = lay_decor(d) }) {
                    lay_text(FW_REGULAR, 12, on ? T.on_accent : T.text, tab_names[i]);
                }
            }
        }
        if (nresults) result_list(u, width, height);
        else {
            char text[1100];
            snprintf(text, sizeof text, "No results for \"%s\"", query.text);
            lay_space(FIXED(0), FIXED(16));
            message(text);
        }
    }
}

// The matches, and the preview of the selected one when there is room.
static void result_list(Ui *u, float width, float height)
{
    float left = preview ? floorf(width * 0.46f) : width;
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(height - 48) } } }) {
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(left), FIXED(height - 48) },
                                       .padding = { PAD - 14, preview ? 8 : PAD - 14, 4, 8 }, .childGap = 2 },
                           .clip = { .vertical = true } }) {
                float w = left - (PAD - 14) - (preview ? 8 : PAD - 14), y = 0;
                int group = -1;
                for (int i = 0; i < nresults; i++) {
                    float h = i == 0 ? 58 : 38;
                    bool title = results[i].group != group;
                    if (y + h + (title ? 30 : 0) > height - 60) break;
                    if (title) {
                        group = results[i].group;
                        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(28) }, .padding = { 14, 0, 0, 0 },
                                                   .childAlignment.y = CENTER_Y } }) {
                            lay_label(FW_SEMIBOLD, 12, T.text, group_names[group]);
                        }
                        y += 30;
                    }
                    result_row(u, i, w, h);
                    y += h + 2;
                }
            }
        if (preview)
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width - left), FIXED(height - 48) },
                                       .padding = { 0, PAD - 8, 4, 16 } } }) {
                preview_pane(u, width - left - (PAD - 8), height - 68);
            }
    }
}

/* ---------------------------------------------------------------- footer */

static const struct {
    const char *label, *glyph, *dir;
} places[] = {
    { "Documents", "document", "DOCUMENTS" },
    { "Downloads", "download", "DOWNLOAD" },
    { "Pictures", "image", "PICTURES" },
    { "Settings", "gear", "settings" },
};
#define NPLACES (int)(sizeof places / sizeof *places)

static void paint_avatar(Rectangle r, const void *data)
{
    gfx_circle(r.x + r.width / 2, r.y + r.height / 2, r.width / 2, T.accent);
    char initial[8];
    snprintf(initial, sizeof initial, "%.*s", utf8_next(user_name(), 0), user_name());
    gfx_text_center(FW_SEMIBOLD, 14, r, T.on_accent, initial);
}

// A slightly darker band with the panel's rounded corners below.
static void paint_footer(Rectangle r, const void *data)
{
    gfx_push_clip(r);
    gfx_rect((Rectangle){ r.x + 1, r.y - 8, r.width - 2, r.height + 7 }, 7,
             T.dark ? gfx_rgba(0xFFFFFF, 7) : gfx_rgba(0x000000, 9));
    gfx_pop_clip();
}

// Account on the left; folders, settings and power on the right.
static void footer(Ui *u, float width)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(FOOTER_H) } },
                   .custom = lay_decor((Decor){ .paint = paint_footer }) }) {
        lay_line();
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, GROW }, .padding = { PAD + 20, PAD + 16, 0, 0 },
                                   .childGap = 4, .childAlignment.y = CENTER_Y } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(40) }, .padding = { 8, 12, 0, 0 }, .childGap = 12,
                                       .childAlignment.y = CENTER_Y },
                           .custom = lay_decor((Decor){ .radius = 4, .hit = ID_USER,
                                                        .fill = ui_hot(u, ID_USER, 0) ? T.card_hover : BLANK }) }) {
                CLAY_AUTO_ID({ .layout.sizing = { FIXED(32), FIXED(32) },
                               .custom = lay_decor((Decor){ .paint = paint_avatar }) }) {}
                lay_text(FW_REGULAR, 12, T.text, user_name());
            }
            lay_space(GROW, FIXED(0));
            for (int i = 0; width >= 460 && i < NPLACES; i++)
                lay_icon_button(40, 40, ID_PLACE, i, places[i].glyph, 16, true);
            lay_icon_button(40, 40, ID_POWER, 0, "power", 16, true);
        }
    }
}

// The name of the footer button under the pointer, above it.
static void footer_tooltip(Ui *u, float W, float H)
{
    const char *tip = NULL;
    if (u->hover_id == ID_PLACE && u->hover_arg < NPLACES) tip = places[u->hover_arg].label;
    else if (u->hover_id == ID_POWER) tip = "Power";
    const Hit *h = tip ? ui_hit_of(u, u->hover_id, u->hover_arg) : NULL;
    if (!h) return;
    float w = gfx_text_w(FW_REGULAR, 12, tip) + 20;
    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(w), FIXED(28) }, .childAlignment = { CENTER_X, CENTER_Y } },
                   .floating = AT(roundf(h->r.x + h->r.width / 2 - w / 2), h->r.y - 34),
                   .custom = lay_decor((Decor){ .radius = 4, .shadow = 8, .shadow_dy = 3, .glass = 1,
                                                .shadow_color = gfx_fade(T.shadow, 0.7f) }) }) {
        lay_text(FW_REGULAR, 12, T.text, tip);
    }
    lay_end();
}

/* ---------------------------------------------------------------- overlays */

// Dims the menu behind the folder or index; a click there closes it.
static Clay_ElementDeclaration scrim(float x, float y, float w, float h)
{
    return (Clay_ElementDeclaration){
        .layout = { .sizing = { FIXED(w), FIXED(h) }, .childAlignment = { CENTER_X, CENTER_Y } },
        .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { x, y }, .zIndex = 5 },
        .custom = lay_decor((Decor){ .radius = 8, .fill = gfx_rgba(0x000000, T.dark ? 90 : 46), .hit = ID_SCRIM }),
    };
}

static Decor card_decor(void)
{
    return (Decor){ .radius = 8, .shadow = 24, .shadow_dy = 8, .fill = T.dark ? gfx_rgb(0x2C2C2C) : gfx_rgb(0xF9F9F9),
                    .border = 1, .line = T.stroke_strong, .hit = ID_PANEL };
}

// A category opened from its card.
static void folder_overlay(Ui *u, float x, float y, float pw, float ph)
{
    int cols = pw >= 500 ? 5 : pw >= 380 ? 4 : 3, n = cat_n[folder], rows = (n + cols - 1) / cols;
    float cw = 88, w = cols * cw + 32, grid_h = fminf(rows * CELL_H, ph - 140);
    CLAY_AUTO_ID(scrim(x, y, pw, ph)) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(w), FIT },
                                   .padding = CLAY_PADDING_ALL(16), .childGap = 12 },
                       .custom = lay_decor(card_decor()) }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(28) }, .padding = { 8, 0, 0, 0 },
                                       .childAlignment.y = CENTER_Y } }) {
                lay_label(FW_SEMIBOLD, 16, T.text, cat_names[folder]);
            }
            CLAY(CLAY_ID("start-folder"),
                 { .layout = { .layoutDirection = TTB, .sizing = { FIXED(cols * cw), FIXED(grid_h) } },
                   .clip = { .vertical = true, .childOffset = { 0, -folder_scroll } } }) {
                for (int first = 0; first < n; first += cols)
                    CLAY_AUTO_ID({ 0 }) {
                        for (int i = first; i < n && i < first + cols; i++)
                            app_cell(u, ID_FOLDERAPP, cat_apps[folder][i], apps_get(cat_apps[folder][i]), cw);
                    }
            }
        }
    }
    folder_max = fmaxf(0, rows * CELL_H - grid_h);
}

// Jump to a letter: opened from a header in the grid and list views.
static void index_overlay(Ui *u, float x, float y, float pw, float ph)
{
    int letters[64], n = 0;
    bool has[0x500] = { false };
    for (int i = 0; i < apps_count(); i++)
        if (!apps_get(i)->nodisplay) has[letter_of(apps_get(i)->name)] = true;
    letters[n++] = '#';
    for (int c = 'A'; c <= 'Z'; c++) letters[n++] = c;
    for (int c = 0x410; c <= 0x42F && n < 64; c++)
        if (has[c]) letters[n++] = c;

    CLAY_AUTO_ID(scrim(x, y, pw, ph)) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIT, FIT }, .padding = CLAY_PADDING_ALL(16),
                                   .childGap = 4 },
                       .custom = lay_decor(card_decor()) }) {
            for (int first = 0; first < n; first += 7)
                CLAY_AUTO_ID({ .layout.childGap = 4 }) {
                    for (int i = first; i < n && i < first + 7; i++) {
                        int c = letters[i];
                        char text[4];
                        letter_text(c, text);
                        Decor d = { .radius = 4, .hit = has[c] ? ID_JUMP : 0, .arg = c,
                                    .fill = has[c] && ui_hot(u, ID_JUMP, c) ? T.card_hover : BLANK };
                        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(44), FIXED(44) },
                                                   .childAlignment = { CENTER_X, CENTER_Y } },
                                       .custom = lay_decor(d) }) {
                            lay_text(FW_SEMIBOLD, 14, has[c] ? T.text : T.text3, text);
                        }
                    }
                }
        }
    }
}

/* ---------------------------------------------------------------- panel */

// The search box: a pill, with the accent line while it has the keyboard.
static void paint_search(Rectangle r, const void *data)
{
    bool active = !popup_focus(NULL, NULL);
    gfx_box(r, r.height / 2, T.field, 1, T.stroke);
    if (active) gfx_rect((Rectangle){ r.x + 16, r.y + r.height - 2, r.width - 32, 2 }, 1, T.accent);
    gfx_glyph("search", r.x + 15, r.y + (r.height - 16) / 2, 16, T.text2);
    float tx = r.x + 42, ty = r.y + (r.height - 14) / 2, maxw = r.width - 58;
    gfx_push_clip((Rectangle){ tx - 1, r.y, maxw + 2, r.height });
    if (!query.text[0]) {
        gfx_text(FW_REGULAR, 14, tx + 3, ty, T.text3, "Search for apps, settings and documents");
        if (active) gfx_fill((Rectangle){ tx, ty, 1, 15 }, T.text);
    } else {
        char before[1024];
        snprintf(before, sizeof before, "%.*s", query.cursor, query.text);
        float cw = gfx_text_w(FW_REGULAR, 14, before), off = cw > maxw - 2 ? cw - maxw + 2 : 0;
        if (query.select_all)
            gfx_fill((Rectangle){ tx - off, ty - 2, gfx_text_w(FW_REGULAR, 14, query.text), 18 }, T.accent_soft);
        gfx_text(FW_REGULAR, 14, tx - off, ty, T.text, query.text);
        if (active) gfx_fill((Rectangle){ tx - off + cw, ty, 1.2f, 15 }, T.text);
    }
    gfx_pop_clip();
}

static void draw_start(Win *w, Ui *u, float t)
{
    float W = (float)w->width, H = (float)w->height;
    float pw = fminf(760, W - 16), ph = fminf(search_mode ? 700 : 840, H - 24);
    float x = cfg.center_taskbar ? roundf((W - pw) / 2) : 12;
    float y = H - ph - 12 + (1 - t) * 40;
    bool typed = query.text[0] != 0, home = !typed && !search_mode;
    float body_h = ph - 77 - (home ? FOOTER_H : 0);

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) } },
                   .floating = AT(x, y), .custom = lay_decor(panel_decor(8)) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(76) }, .padding = { PAD, PAD, 24, 16 } } }) {
            CLAY_AUTO_ID({ .layout.sizing = { GROW, FIXED(36) }, .custom = lay_decor((Decor){ .paint = paint_search }) }) {}
        }
        lay_line();
        if (typed) view_results(u, pw, body_h);
        else if (search_mode) view_top(u, pw, body_h);
        else if (page == PAGE_MORE) view_more(u, pw, body_h);
        else view_home(u, pw, body_h);
        if (home) footer(u, pw);
    }
    if (folder >= 0 && home) folder_overlay(u, x, y, pw, ph);
    if (index_open && home) index_overlay(u, x, y, pw, ph);
    if (drag.active && drag.from < npinned) // the app being moved
        CLAY_AUTO_ID({ .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { drag.x - 16, drag.y - 20 },
                                     .zIndex = 10 } }) {
            lay_app(pinned[drag.from], pinned[drag.from]->name, 32);
        }
    lay_end();

    if ((folder >= 0 || index_open) && home) { // the keyboard stays in the overlay
        int scrim = -1;
        for (int i = 0; i < u->nhit; i++)
            if (u->hits[i].id == ID_SCRIM) scrim = i;
        for (int i = 0; i < scrim; i++)
            if (u->hits[i].id >= 100) u->hits[i].id = ID_UNDER;
    }
    if (home) {
        Clay_ScrollContainerData list = Clay_GetScrollContainerData(CLAY_ID("start-page"));
        if (list.found) {
            scroll_max = fmaxf(0, list.contentDimensions.height - list.scrollContainerDimensions.height);
            if (scroll > scroll_max) scroll = scroll_max;
            if (folder < 0 && !index_open)
                ui_scrollbar(lay_rect(CLAY_ID("start-page")), list.contentDimensions.height, scroll);
        }
        footer_tooltip(u, W, H);
    }
}

/* ---------------------------------------------------------------- input */

static void open_start(void)
{
    static double scanned;
    if (now_s() - scanned > 20 || !apps_count()) {
        apps_scan();
        scanned = now_s();
    }
    update_known();
    scan_files();
    collect_pinned();
    build_recs();
    build_categories();
    tf_set(&query, "");
    selected = nresults = 0;
    page = PAGE_HOME;
    tab = 0;
    folder = -1;
    index_open = pins_all = false;
    scroll = folder_scroll = 0;
    memset(&drag, 0, sizeof drag);
}

static void close_overlay(void)
{
    bool keyboard = popup_focus(NULL, NULL);
    if (folder >= 0 && keyboard) popup_focus_set(ID_CAT, folder);
    folder = -1;
    index_open = false;
}

static void app_context(const App *a, float x, float y, bool in_pins)
{
    target_app = a;
    target_path[0] = 0;
    MenuItem m[10];
    int n = 0, at = pin_index(a);
    m[n++] = (MenuItem){ "Open", "external", NULL, A_OPEN };
    m[n++] = at >= 0 ? (MenuItem){ "Unpin from Start", "unpin", NULL, A_UNPIN }
                     : (MenuItem){ "Pin to Start", "pin", NULL, A_PIN };
    if (in_pins && at > 0) {
        m[n++] = (MenuItem){ "Move to front", "arrow-up", NULL, A_FRONT };
        m[n++] = (MenuItem){ "Move left", "chevron-left", NULL, A_LEFT };
    }
    if (in_pins && at >= 0 && at < npinned - 1) m[n++] = (MenuItem){ "Move right", "chevron-right", NULL, A_RIGHT };
    m[n++] = (MenuItem){ .separator = true };
    m[n++] = taskbar_pinned(a) ? (MenuItem){ "Unpin from taskbar", "unpin", NULL, A_UNTASKBAR }
                               : (MenuItem){ "Pin to taskbar", "pin", NULL, A_TASKBAR };
    m[n++] = (MenuItem){ "Change icon…", "image", NULL, A_ICON };
    m[n++] = (MenuItem){ "Open file location", "folder", NULL, A_LOCATION };
    menu_show(x, y, m, n, act);
}

static void file_context(const File *f, float x, float y, bool recommended)
{
    target_app = NULL;
    str_copy(target_path, sizeof target_path, f->path);
    MenuItem m[5];
    int n = 0;
    m[n++] = (MenuItem){ "Open", "external", NULL, A_OPEN };
    m[n++] = (MenuItem){ "Open file location", "folder", NULL, A_LOCATION };
    m[n++] = (MenuItem){ "Copy path", "copy", NULL, A_COPYPATH };
    if (recommended) m[n++] = (MenuItem){ "Remove from list", "close", NULL, A_HIDE };
    menu_show(x, y, m, n, act);
}

static void menu_above(Rectangle r, const MenuItem *m, int n)
{
    menu_show(r.x + r.width / 2 - menu_width(m, n) / 2, r.y - menu_height(m, n) - 8, m, n, act);
}

static void click_start(Ui *u, const Hit *h, const Event *e)
{
    if (drag.active) return; // the release drops the app instead
    bool keyboard = popup_focus(NULL, NULL);
    switch (h->id) {
    case ID_APP: launch(pinned[h->arg]); break;
    case ID_ALLAPP:
    case ID_FOLDERAPP:
    case ID_CATICON: launch(apps_get(h->arg)); break;
    case ID_SHOWALL: pins_all = !pins_all; break;
    case ID_MORE:
        page = PAGE_MORE;
        scroll = 0;
        if (keyboard) popup_focus_set(ID_BACK, 0);
        break;
    case ID_BACK:
        page = PAGE_HOME;
        scroll = 0;
        if (keyboard) popup_focus_set(ID_MORE, 0);
        break;
    case ID_RECENT: open_rec(h->arg); break;
    case ID_VIEW: {
        bool grid = !strcmp(cfg.start_view, "grid"), list = !strcmp(cfg.start_view, "list");
        MenuItem m[] = {
            { "Category", !grid && !list ? "check" : NULL, NULL, A_CATEGORY },
            { "Grid", grid ? "check" : NULL, NULL, A_GRID },
            { "List", list ? "check" : NULL, NULL, A_LIST },
        };
        menu_show(h->r.x + h->r.width - 190, h->r.y + h->r.height + 4, m, 3, act);
        break;
    }
    case ID_CAT:
        folder = h->arg;
        folder_scroll = 0;
        if (keyboard && cat_n[folder]) popup_focus_set(ID_FOLDERAPP, cat_apps[folder][0]);
        break;
    case ID_SCRIM: close_overlay(); break;
    case ID_LETTER:
        index_open = true;
        if (keyboard) popup_focus_set(ID_JUMP, h->arg);
        break;
    case ID_JUMP: {
        index_open = false;
        Clay_ElementData at = Clay_GetElementData(CLAY_IDI("start-letter", h->arg));
        if (at.found) {
            scroll += at.boundingBox.y - lay_rect(CLAY_ID("start-page")).y - 4;
            scroll = fmaxf(0, fminf(scroll, scroll_max));
        }
        if (keyboard) popup_focus_set(ID_LETTER, h->arg);
        break;
    }
    case ID_RESULT: activate_result(h->arg); break;
    case ID_TAB:
        tab = h->arg;
        search();
        break;
    case ID_ACTION:
        if (selected >= nresults) break;
        if (h->arg == A_OPEN) {
            activate_result(selected);
            break;
        }
        target_app = results[selected].type == R_APP ? apps_get(results[selected].index) : NULL;
        str_copy(target_path, sizeof target_path, results[selected].type == R_FILE ? files[results[selected].index].path : "");
        act(h->arg);
        break;
    case ID_USER: {
        MenuItem m[] = {
            { "Change account settings", "gear", NULL, A_ACCOUNT },
            { "Lock", "lock", NULL, A_LOCK, .disabled = !shell_power_available("lock") },
            { "Sign out", "logout", NULL, A_SIGNOUT, .disabled = !shell_power_available("signout") },
        };
        menu_above(h->r, m, 3);
        break;
    }
    case ID_PLACE: {
        const char *dir = places[h->arg].dir;
        popup_close();
        if (!strcmp(dir, "settings")) shell_launch("winlose-settings");
        else open_path(user_dir(dir));
        break;
    }
    case ID_POWER: {
        MenuItem m[] = {
            { "Sleep", "sleep", NULL, A_SLEEP, .disabled = !shell_power_available("sleep") },
            { "Shut down", "power", NULL, A_SHUTDOWN, .disabled = !shell_power_available("shutdown") },
            { "Restart", "restart", NULL, A_RESTART, .disabled = !shell_power_available("restart") },
        };
        menu_above(h->r, m, 3);
        break;
    }
    default: break;
    }
}

static void context_start(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case 0: popup_close(); break;
    case ID_SCRIM: close_overlay(); break;
    case ID_APP: app_context(pinned[h->arg], e->x, e->y, !search_mode); break;
    case ID_ALLAPP:
    case ID_FOLDERAPP:
    case ID_CATICON: app_context(apps_get(h->arg), e->x, e->y, false); break;
    case ID_RECENT:
        if (h->arg >= nrecs) break;
        if (recs[h->arg].app) {
            target_app = recs[h->arg].app;
            MenuItem m[] = {
                { "Open", "external", NULL, A_OPEN },
                { "Pin to Start", "pin", NULL, A_PIN, .disabled = pin_index(target_app) >= 0 },
                { "Remove from list", "close", NULL, A_HIDE },
            };
            menu_show(e->x, e->y, m, 3, act);
        } else
            file_context(recs[h->arg].file, e->x, e->y, true);
        break;
    case ID_RESULT:
        if (h->arg >= nresults) break;
        selected = h->arg;
        if (results[selected].type == R_APP) app_context(apps_get(results[selected].index), e->x, e->y, false);
        else if (results[selected].type == R_FILE) file_context(&files[results[selected].index], e->x, e->y, false);
        break;
    default: break;
    }
}

static bool key_start(const Event *e)
{
    int focus_id = 0;
    bool focused = popup_focus(&focus_id, NULL);
    bool shift = e->mods & MOD_SHIFT;
    if (e->sym == XKB_KEY_Escape) {
        if (folder >= 0 || index_open) close_overlay();
        else if (query.text[0]) {
            tf_set(&query, "");
            nresults = 0;
            popup_focus_hide();
        } else if (page == PAGE_MORE) {
            page = PAGE_HOME;
            scroll = 0;
        } else
            return false;
        return true;
    }
    if (query.text[0] && (e->mods & MOD_CTRL) && (e->sym == XKB_KEY_Tab || e->sym == XKB_KEY_ISO_Left_Tab)) {
        tab = (tab + (shift ? 3 : 1)) % 4;
        popup_focus_hide();
        search();
        return true;
    }
    if (query.text[0]) {
        if (focused && focus_id == ID_ACTION) { // in the preview pane
            if (e->sym == XKB_KEY_Left) {
                popup_focus_hide();
                return true;
            }
        } else if (nresults) {
            if (e->sym == XKB_KEY_Down || (e->sym == XKB_KEY_Tab && !shift)) {
                selected = (selected + 1) % nresults;
                popup_focus_hide();
                return true;
            }
            if (e->sym == XKB_KEY_Up || e->sym == XKB_KEY_ISO_Left_Tab) {
                selected = (selected + nresults - 1) % nresults;
                popup_focus_hide();
                return true;
            }
            if ((e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) && !focused) {
                activate_result(selected);
                return true;
            }
            if (e->sym == XKB_KEY_Right && preview && !focused && query.cursor >= (int)strlen(query.text)) {
                Action actions[6];
                result_actions(&results[selected], actions);
                popup_focus_set(ID_ACTION, actions[0].id);
                return true;
            }
        }
    }
    // With the focus ring out, these belong to it.
    if (focused && !e->text[0]) {
        switch (e->sym) {
        case XKB_KEY_Up: case XKB_KEY_Down: case XKB_KEY_Left: case XKB_KEY_Right: case XKB_KEY_Tab:
        case XKB_KEY_ISO_Left_Tab: case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_Menu:
        case XKB_KEY_F10: case XKB_KEY_space: return false;
        }
    }
    if (focused && e->sym == XKB_KEY_space) return false;
    if (e->sym == XKB_KEY_Page_Down || e->sym == XKB_KEY_Page_Up) {
        float by = e->sym == XKB_KEY_Page_Down ? 320 : -320;
        scroll = fmaxf(0, fminf(scroll + by, scroll_max));
        return true;
    }
    char before[1024];
    str_copy(before, sizeof before, query.text);
    bool used = tf_key(&query, e);
    if (used && strcmp(before, query.text)) {
        folder = -1;
        index_open = false;
        popup_focus_hide();
        search();
    }
    return used;
}

static void scroll_start(const Event *e)
{
    if (folder >= 0) {
        folder_scroll = fmaxf(0, fminf(folder_scroll + e->scroll * 3, folder_max));
        return;
    }
    if (query.text[0] || search_mode || index_open) return;
    scroll = fmaxf(0, fminf(scroll + e->scroll * 3, scroll_max));
}

// Scrolls the page (or folder) so that the focused item shows.
static void reveal_start(const Hit *h)
{
    bool in_folder = h->id == ID_FOLDERAPP;
    if (!in_folder && h->id != ID_APP && h->id != ID_SHOWALL && h->id != ID_MORE && h->id != ID_BACK &&
        h->id != ID_RECENT && h->id != ID_VIEW && h->id != ID_CAT && h->id != ID_LETTER && h->id != ID_ALLAPP)
        return;
    if (search_mode || query.text[0]) return;
    Rectangle view = lay_rect(in_folder ? CLAY_ID("start-folder") : CLAY_ID("start-page"));
    float *s = in_folder ? &folder_scroll : &scroll, max = in_folder ? folder_max : scroll_max;
    Rectangle r = h->full.height > 0 ? h->full : h->r;
    float margin = h->id == ID_CAT ? 40 : 8; // the label under a card
    if (r.y < view.y + 4) *s -= view.y + 4 - r.y;
    else if (r.y + r.height > view.y + view.height - margin) *s += r.y + r.height - (view.y + view.height - margin);
    if (h->id == ID_APP && h->arg < pin_cols && !in_folder) *s = 0;
    *s = fmaxf(0, fminf(*s, max));
}

static void drag_start(const Hit *h, const Event *e)
{
    if (e->type == EV_PRESS) {
        drag.active = drag.down = false;
        if (h->id != ID_APP || search_mode || query.text[0]) return;
        drag.down = true;
        drag.from = h->arg;
        drag.x0 = drag.x = e->x;
        drag.y0 = drag.y = e->y;
    } else if (drag.down) {
        drag.x = e->x;
        drag.y = e->y;
        if (fabsf(e->x - drag.x0) + fabsf(e->y - drag.y0) > 8) drag.active = true;
    }
}

static void release_start(Ui *u, const Event *e)
{
    if (drag.active && e->button == MOUSE_BTN_LEFT) {
        Rectangle g = lay_rect(CLAY_ID("start-pins"));
        int col = (int)floorf((e->x - g.x - (PAD - 8)) / drag.cell), row = (int)floorf((e->y - g.y) / CELL_H);
        int to = (row < 0 ? 0 : row) * pin_cols + (col < 0 ? 0 : col >= pin_cols ? pin_cols - 1 : col);
        int count = pins_all || npinned < 2 * pin_cols ? npinned : 2 * pin_cols;
        move_pin(drag.from, to >= count ? count - 1 : to);
    }
    memset(&drag, 0, sizeof drag);
}

// Tab treats the letter headers and their apps as one group; the footer sits
// outside the page, so arrows leave for it only from the last row.
static int group_start(int id)
{
    switch (id) {
    case ID_USER: return -1;
    case ID_PLACE: return -2;
    case ID_POWER: return -3;
    case ID_LETTER: return ID_ALLAPP;
    default: return id;
    }
}

const PopupClass start_popup = {
    .open = open_start,
    .draw = draw_start,
    .click = click_start,
    .key = key_start,
    .scroll = scroll_start,
    .context = context_start,
    .drag = drag_start,
    .release = release_start,
    .reveal = reveal_start,
    .group = group_start,
    .field_above = true,
    .first_focus = ID_APP,
};
