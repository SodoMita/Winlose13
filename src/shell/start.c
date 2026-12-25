// Start menu, modelled on Windows 11's: a search box over one page that
// scrolls smoothly (Pinned, Recent, then All apps by category, in a grid or in
// a list), the account, folders and power in a footer, a linked phone beside
// it, and search-as-you-type with a preview pane.
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "shell.h"
#include "../match.h"
#include "../pins.h"
#include "../recent.h"

// Ids from 100 up are reached with the keyboard.
enum {
    ID_PIN = 200, ID_SHOWALL, ID_MORE, ID_RECENT, ID_VIEW, ID_CAT, ID_LETTER, ID_ALLAPP, ID_MOST, ID_TOP, ID_HISTORY, ID_USER,
    ID_PLACE, ID_POWER, ID_FOLDERAPP, ID_KID, ID_NAME, ID_JUMP, ID_BACK, ID_RESULT, ID_TAB, ID_ACTION, ID_PHONE,
    ID_PHONEACT, ID_LINK,
};
#define ID_UNDER 89     // page items while a folder or the letter index covers them
#define ID_CATICON 90   // apps on a category card (the keyboard opens the card instead)
#define ID_SCRIM 91     // around the folder, category and letter index overlays
#define ID_SCROLLBAR 92
#define ID_QUERY 93     // the search box

#define PAD 28          // margin of the page; section titles are indented by as much again
#define FOOTER_H 64
#define CELL_W 80       // at least this wide per app in the grids
#define CELL_H 84
#define PHONE_W 268
#define MAX_REC 30
#define MAX_RECENT 200
#define MAX_FILES 20000
#define MAX_RESULTS 12
#define MAX_JUMPS 5     // recent files in a jump list
#define MAX_TASKS 4
#define NEW_DAYS 7      // how long an app counts as recently added

enum { PAGE_HOME, PAGE_MORE };

typedef struct {
    char *path;
    const char *name; // in path
    long long mtime, size;
    bool dir, link;
    bool extra;      // elsewhere in the home folder: found by search, not in Recent
    uint64_t chars;  // match_mask(name), to search thousands of them quickly
} File;

typedef struct {
    char app[128]; // a recently added app's id, or else
    char *path;    // a file
    long long time;
} Rec;

enum { R_MATH, R_APP, R_COMMAND, R_FILE, R_RUN, R_URL, R_WEB };
enum { G_BEST, G_APPS, G_SETTINGS, G_FILES, G_RUN, G_WEB, G_COUNT };
static const char *group_names[G_COUNT] = { N_("Best match"), N_("Apps"), N_("Settings"), N_("Documents"),
                                            N_("Commands"), N_("Web") };

enum { TAB_ALL, TAB_APPS, TAB_DOCS, TAB_WEB, TAB_SETTINGS, TAB_MORE, NTABS };
static const char *tab_names[NTABS] = { N_("All"), N_("Apps"), N_("Documents"), N_("Web"), N_("Settings"),
                                        N_("More") };
enum { MORE_FOLDERS, MORE_PHOTOS, MORE_MUSIC, MORE_VIDEOS, NMORE };
static const char *more_names[NMORE] = { N_("Folders"), N_("Photos"), N_("Music"), N_("Videos") };

typedef struct {
    int type, index, group, score;
    char title[200];
} Result;

static const struct {
    const char *name, *glyph, *cmd, *keywords;
} commands[] = {
    { N_("Display settings"), "monitor", "exec winlose-app settings system",
      N_("screen resolution scale brightness sound volume network wi-fi bluetooth devices") },
    { N_("Personalization"), "palette", "exec winlose-app settings personalization",
      N_("theme accent color colour background wallpaper picture") },
    { N_("Icon settings"), "grid", "exec winlose-app settings icons", N_("icon theme change folder trash desktop size symbols") },
    { N_("Taskbar settings"), "taskbar", "exec winlose-app settings taskbar",
      N_("alignment search task view widgets clock 24-hour") },
    { N_("Start settings"), "list", "exec winlose-app settings start",
      N_("menu pinned recent recommended all apps size folders phone power") },
    { N_("Notification settings"), "bell", "exec winlose-app settings notifications", N_("do not disturb focus alerts") },
    { N_("About your PC"), "info", "exec winlose-app settings about", N_("system information version processor memory") },
    { N_("Dark mode"), "moon", "dark", N_("light theme night") },
    { N_("Run"), "external", "run", N_("command execute") },
    { N_("Clipboard history"), "paste", "clipboard", N_("copy paste") },
    { N_("Screenshot"), "image", "exec winlose-screenshot region", N_("snipping tool capture print screen") },
    { N_("Task view"), "taskview", "overview", N_("windows overview switch") },
    { N_("Snap layouts"), "snap", "snap", N_("arrange windows") },
    { N_("Show desktop"), "monitor", "show-desktop", N_("minimize hide windows") },
    { N_("Lock"), "lock", "lock", N_("screen") },
    { N_("Sleep"), "sleep", "sleep", N_("suspend") },
    { N_("Restart"), "restart", "restart", N_("reboot") },
    { N_("Restart shell"), "refresh", "restart-shell", N_("shell panel") },
    { N_("Shut down"), "power", "shutdown", N_("turn off poweroff") },
    { N_("Sign out"), "logout", "signout", N_("log off") },
};
#define NCOMMANDS (int)(sizeof commands / sizeof *commands)

static TextField query, name_field;
static bool search_mode, naming, index_open, large, phone_open, phone_here;
static int page, tab, more_kind, selected;
static int category = -1, group = -1; // the category or pinned folder that is open
static Scroll page_scroll, over_scroll; // the page, and the folder or category over it
static float scroll_max, over_max;

static int shown[MAX_PINS], nshown; // the pins that exist (indices into pins[])
static int pin_cols = 8;
static float pin_cell = 90;
static File *files; // newest first, from the last scan
static int nfiles;
static Recent opened[MAX_RECENT];
static int nopened;
static Rec recs[MAX_REC];
static int nrecs;
static Result results[MAX_RESULTS];
static int nresults;
static bool preview; // the results have room for the preview pane
static Rectangle panel; // Start and the phone beside it
static float surface_h;

// What a context menu or the preview pane acts on.
static struct {
    PinItem item;  // as it would be pinned
    int pin, kid;  // where it is pinned, when the menu was opened on a pin
} target;
static float menu_x, menu_y;

// The jump list of the last app asked about.
static char jumps_for[128];
static char jumps[MAX_JUMPS][1024];
static int njumps;
static AppAction tasks[MAX_TASKS];
static int ntasks;

// Dragging a pin, an app from All, or the scrollbar.
enum { D_NONE, D_PIN, D_KID, D_NEW, D_BAR };
static struct {
    int kind;
    bool active;
    int from;     // the shown pin, or the pin in the folder
    int out_of;   // the folder it was dragged out of, or -1
    PinItem item; // what is dragged
    float x0, y0, x, y, grab;
    int gap, merge; // where it would land among the shown pins, or which it would join
    double scrolled; // the last step of scrolling at an edge, or 0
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
    char target[2048];
    FILE *f = file_replace_begin(path, target, sizeof target);
    if (!f) return;
    for (int i = 0; i < l->n; i++) fprintf(f, "%s\t%lld\n", l->lines[i].key, l->lines[i].value);
    file_replace_end(f, target);
}

static Lines known;  // every app id seen, with when (0: there from the start)
static Lines hidden; // removed from Recent

// Whether the app belongs in Start's lists and search.
static bool listed(const App *a) { return !a->nodisplay && !apps_hidden(a->id); }

// Notices newly installed apps, which Recent shows for a while.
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

static bool is_new(const App *a)
{
    const Line *k = lines_find(&known, a->id);
    return k && k->value > (long long)time(NULL) - NEW_DAYS * 86400;
}

/* ---------------------------------------------------------------- data */

// The user's files are listed on a thread, so that a big or slow folder (a
// network share, say) never holds up the shell: Start shows the last list
// meanwhile.
static struct {
    pthread_t thread;
    bool running, again;
    int wake[2];        // a byte arrives when the list is ready
    char roots[7][600]; // the user's folders, then the home folder
    File *files;
    int n;
} scan = { .wake = { -1, -1 } };

// Build output, caches and partial downloads: what KDE's indexer skips too.
static bool junk(const char *name, bool dir)
{
    static const char *const dirs[] = { "node_modules", "node_packages", "__pycache__", "CMakeFiles", "venv",
                                        "lost+found", "core-dumps" };
    static const char *const ends[] = { "~", ".part", ".crdownload", ".tmp", ".swp", ".o", ".pyc", ".class" };
    if (dir) {
        for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++)
            if (!strcmp(name, dirs[i])) return true;
        return false;
    }
    size_t l = strlen(name);
    for (size_t i = 0; i < sizeof ends / sizeof *ends; i++) {
        size_t n = strlen(ends[i]);
        if (l > n && !strcmp(name + l - n, ends[i])) return true;
    }
    return false;
}

typedef struct {
    char *path;
    int depth; // folders below it still to be listed
    bool extra;
} Folder;

typedef struct {
    Folder *v;
    int n, cap;
} Folders;

static void push_folder(Folders *q, const char *path, int depth, bool extra)
{
    if (q->n == q->cap) {
        q->cap = q->cap ? q->cap * 2 : 64;
        q->v = realloc(q->v, q->cap * sizeof *q->v);
    }
    q->v[q->n++] = (Folder){ strdup(path), depth, extra };
}

static int newest_first(const void *a, const void *b)
{
    long long x = ((const File *)a)->mtime, y = ((const File *)b)->mtime;
    return x < y ? 1 : x > y ? -1 : 0;
}

// A few levels of each folder, level by level, so that one deep tree cannot
// crowd out the rest.
static void *scan_thread(void *unused)
{
    (void)unused;
    Folders q = { 0 };
    File *v = NULL;
    int n = 0, cap = 0;
    for (int k = 0; k < 7; k++)
        if (scan.roots[k][0]) push_folder(&q, scan.roots[k], k < 6 ? 3 : 2, k == 6);
    for (int head = 0; head < q.n && n < MAX_FILES; head++) {
        Folder at = q.v[head];
        DIR *d = opendir(at.path);
        struct dirent *e;
        while (d && n < MAX_FILES && (e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char path[1400];
            snprintf(path, sizeof path, "%s/%s", at.path, e->d_name);
            struct stat st;
            if (lstat(path, &st)) continue;
            bool link = S_ISLNK(st.st_mode);
            if (link && stat(path, &st)) continue;
            bool dir = S_ISDIR(st.st_mode);
            if ((!dir && !S_ISREG(st.st_mode)) || junk(e->d_name, dir)) continue;
            if (!dir && is_shortcut(path)) continue; // a shortcut is not a document
            if (n == cap) {
                cap = cap ? cap * 2 : 1024;
                v = realloc(v, cap * sizeof *v);
            }
            File *f = &v[n++];
            f->path = strdup(path);
            f->name = strrchr(f->path, '/') + 1;
            f->mtime = st.st_mtime;
            f->size = st.st_size;
            f->dir = dir;
            f->link = link;
            f->extra = at.extra;
            f->chars = match_mask(f->name);
            bool root = false; // listed on its own
            for (int k = 0; k < 6; k++) root |= !strcmp(path, scan.roots[k]);
            if (dir && !link && at.depth && !root) push_folder(&q, path, at.depth - 1, at.extra);
        }
        if (d) closedir(d);
    }
    for (int i = 0; i < q.n; i++) free(q.v[i].path);
    free(q.v);
    if (n) qsort(v, n, sizeof *v, newest_first);
    scan.files = v;
    scan.n = n;
    ssize_t woke = write(scan.wake[1], "", 1);
    (void)woke;
    return NULL;
}

static void scan_files(void)
{
    if (scan.wake[0] < 0) {
        if (pipe(scan.wake)) return;
        for (int i = 0; i < 2; i++) fcntl(scan.wake[i], F_SETFD, FD_CLOEXEC);
        fcntl(scan.wake[0], F_SETFL, O_NONBLOCK);
    }
    if (scan.running) {
        scan.again = true;
        return;
    }
    static const char *keys[] = { "DESKTOP", "DOCUMENTS", "DOWNLOAD", "PICTURES", "MUSIC", "VIDEOS" };
    for (int k = 0; k < 7; k++) {
        const char *dir = k < 6 ? user_dir(keys[k]) : home_dir();
        bool again = k < 6 && !strcmp(dir, home_dir());
        for (int j = 0; j < k; j++) again |= !strcmp(scan.roots[j], dir);
        str_copy(scan.roots[k], sizeof scan.roots[k], again ? "" : dir);
    }
    scan.running = !pthread_create(&scan.thread, NULL, scan_thread, NULL);
}

static void refresh_shown(void)
{
    nshown = 0;
    for (int i = 0; i < npins; i++)
        if (pins_shown(&pins[i].item) || (pins[i].item.kind == 'f' && pins[i].nkids)) shown[nshown++] = i;
}

static void pins_changed(void)
{
    pins_save();
    refresh_shown();
    jumps_for[0] = 0;
}

static void add_rec(const char *app, const char *path, long long when)
{
    int at = nrecs;
    while (at > 0 && recs[at - 1].time < when) at--;
    if (at >= MAX_REC) return;
    if (nrecs == MAX_REC) free(recs[--nrecs].path);
    memmove(&recs[at + 1], &recs[at], sizeof *recs * (nrecs - at));
    recs[at] = (Rec){ .path = path ? strdup(path) : NULL, .time = when };
    if (app) str_copy(recs[at].app, sizeof recs[at].app, app);
    nrecs++;
}

// Recent: new apps and the files last saved or opened, newest first.
static void build_recs(void)
{
    for (int i = 0; i < nrecs; i++) free(recs[i].path);
    nrecs = 0;
    if (cfg.start_recent_apps)
        for (int i = 0; i < apps_count(); i++) {
            const App *a = apps_get(i);
            if (listed(a) && is_new(a) && !lines_find(&hidden, a->id))
                add_rec(a->id, NULL, lines_find(&known, a->id)->value);
        }
    if (!cfg.start_recent_files) return;
    static Lines when; // path -> the latest time it was saved or opened
    for (int i = 0; i < when.n; i++) free(when.lines[i].key);
    when.n = 0;
    for (int i = 0; i < nopened; i++)
        if (!lines_find(&when, opened[i].path)) lines_add(&when, opened[i].path, opened[i].time);
    for (int i = 0, added = 0; i < nfiles && added < MAX_REC; i++) {
        if (files[i].dir || files[i].link || files[i].extra) continue; // a link is not a new file
        if (lines_find(&hidden, files[i].path) || lines_find(&when, files[i].path)) continue;
        add_rec(NULL, files[i].path, files[i].mtime);
        added++;
    }
    for (int i = 0; i < when.n; i++) {
        const char *path = when.lines[i].key;
        if (lines_find(&hidden, path)) continue;
        struct stat st;
        long long t = when.lines[i].value;
        if (!stat(path, &st) && st.st_mtime > t) t = st.st_mtime;
        add_rec(NULL, path, t);
    }
}

/* ---------------------------------------------------------------- jump lists */

// Whether `app` noted that it opened the file: by id, name or command name.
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

static void build_jumps(const App *a)
{
    if (!strcmp(jumps_for, a->id)) return;
    str_copy(jumps_for, sizeof jumps_for, a->id);
    njumps = 0;
    for (int i = 0; cfg.start_recent_files && i < nopened && njumps < MAX_JUMPS; i++) {
        if (!opened_by(&opened[i], a)) continue;
        bool again = false;
        for (int k = 0; k < njumps; k++) again |= !strcmp(jumps[k], opened[i].path);
        if (!again) str_copy(jumps[njumps++], sizeof jumps[0], opened[i].path);
    }
    ntasks = apps_actions(a, tasks, MAX_TASKS);
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s && s[1] ? s + 1 : path;
}

/* ---------------------------------------------------------------- categories */

enum { C_ACCESS, C_CREATIVE, C_DEV, C_FUN, C_GAMES, C_INFO, C_WORK, C_SOCIAL, C_TOOLS, C_OTHER, NCAT };

static const char *cat_names[NCAT] = {
    N_("Accessibility"), N_("Creativity"), N_("Developer tools"), N_("Entertainment"), N_("Games"),
    N_("Information & reading"), N_("Productivity"), N_("Social"), N_("Utilities & tools"), N_("Other"),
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

static int cat_order[NCAT], ncats; // the most used first, "Other" last

// Apps in the order of use; equally used ones stay in alphabetical order.
static void by_use(int *list, int n)
{
    for (int i = 1; i < n; i++) {
        int app = list[i], uses = apps_uses(apps_get(app)->id), j = i;
        for (; j > 0 && apps_uses(apps_get(list[j - 1])->id) < uses; j--) list[j] = list[j - 1];
        list[j] = app;
    }
}

static void build_categories(void)
{
    for (int c = 0; c < NCAT; c++) cat_n[c] = 0;
    for (int i = 0; i < apps_count(); i++) {
        const App *a = apps_get(i);
        if (!listed(a)) continue;
        int c = C_OTHER;
        for (size_t r = 0; r < sizeof rules / sizeof *rules; r++)
            if (shares(a->categories, rules[r].names)) {
                c = rules[r].cat;
                break;
            }
        cat_add(c, i);
    }
    for (int c = 0; c < C_OTHER; c++) // as on Windows, a category needs three apps
        if (cat_n[c] > 0 && cat_n[c] < 3) {
            for (int i = 0; i < cat_n[c]; i++) cat_add(C_OTHER, cat_apps[c][i]);
            cat_n[c] = 0;
        }
    int total[NCAT] = { 0 };
    ncats = 0;
    for (int c = 0; c < NCAT; c++) {
        if (!cat_n[c]) continue;
        by_use(cat_apps[c], cat_n[c]);
        for (int i = 0; i < cat_n[c]; i++) total[c] += apps_uses(apps_get(cat_apps[c][i])->id);
        int j = ncats++;
        for (; c != C_OTHER && j > 0 && (total[cat_order[j - 1]] < total[c]); j--) cat_order[j] = cat_order[j - 1];
        cat_order[j] = c;
    }
}

// The apps opened most often, for "Most used" and the search home page.
static int most_used(int *out, int max)
{
    int n = 0;
    for (int i = 0; i < apps_count(); i++) {
        const App *a = apps_get(i);
        int uses = listed(a) ? apps_uses(a->id) : 0, j = n;
        if (!uses) continue;
        while (j > 0 && apps_uses(apps_get(out[j - 1])->id) < uses) j--;
        if (j == max) continue;
        if (n < max) n++;
        memmove(&out[j + 1], &out[j], (n - 1 - j) * sizeof *out);
        out[j] = i;
    }
    return n;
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
        str_copy(out, n, _("Just now"));
        return;
    }
    if (d < 3600) {
        snprintf(out, n, _("%lldm ago"), d / 60);
        return;
    }
    struct tm a = *localtime(&now), b = *localtime(&then);
    char at[64];
    fmt_time(at, sizeof at, &b, cfg.clock24, false);
    struct tm a0 = a, b0 = b;
    a0.tm_hour = b0.tm_hour = 12;
    a0.tm_min = a0.tm_sec = b0.tm_min = b0.tm_sec = 0;
    long days = lround(difftime(mktime(&a0), mktime(&b0)) / 86400);
    if (days <= 0) snprintf(out, n, _("%lldh ago"), d / 3600);
    else if (days == 1) snprintf(out, n, _("Yesterday at %s"), at);
    else if (days < 7) {
        char day[64];
        fmt_date(day, sizeof day, "%A", &b);
        // i18n: a weekday and a time, such as "Tuesday at 02:16"
        snprintf(out, n, _("%s at %s"), day, at);
    } else
        fmt_date(out, n, a.tm_year == b.tm_year ? tr_c("date", "%-d %B") : tr_c("date", "%-d %B %Y"), &b);
}

// A file's folder, relative to home.
static void folder_of(const char *path, char *out, size_t n)
{
    snprintf(out, n, "%.*s", (int)(strrchr(path, '/') - path), path);
    size_t h = strlen(home_dir());
    if (!strncmp(out, home_dir(), h) && out[h] == '/') memmove(out, out + h + 1, strlen(out + h + 1) + 1);
}

// Whether a name needs more than the two lines under an icon.
static bool cut_off(const char *s, float width)
{
    char first[128];
    int at = gfx_break_name(FW_REGULAR, 12, s, width, first, sizeof first);
    return s[at] && gfx_text_w(FW_REGULAR, 12, s + at) > width;
}

/* ---------------------------------------------------------------- web */

// Something like "example.com/page", "www.x.org" or "https://…".
static bool looks_url(const char *q)
{
    if (strchr(q, ' ')) return false;
    if (!strncasecmp(q, "http://", 7) || !strncasecmp(q, "https://", 8)) return q[8] != 0;
    size_t host = strcspn(q, "/?#");
    const char *dot = NULL;
    for (size_t i = 0; i < host; i++) {
        unsigned char c = (unsigned char)q[i];
        if (c == '.') dot = q + i;
        else if (!isalnum(c) && c != '-' && c != ':' && c < 0x80) return false;
    }
    if (!dot || dot == q) return false;
    if (!strncasecmp(q, "www.", 4)) return dot > q + 3 && dot + 1 < q + host;
    static const char *tld[] = { "com", "org", "net", "edu", "gov", "io", "dev", "app", "info", "me", "xyz", "co", "ai",
                                 "tv", "ru", "su", "рф", "by", "kz", "ua", "de", "uk", "fr", "es", "it", "nl", "pl",
                                 "se", "ch", "us", "eu", "cn", "jp", "in", "br", "ca", "au" };
    size_t l = (size_t)(q + host - dot - 1);
    for (size_t i = 0; i < sizeof tld / sizeof *tld; i++)
        if (strlen(tld[i]) == l && !strncasecmp(dot + 1, tld[i], l)) return true;
    return false;
}

static void full_url(const char *q, char *out, size_t n)
{
    snprintf(out, n, "%s%s", strstr(q, "://") ? "" : "https://", q);
}

// The name a pinned website gets: its host, without "www.".
static void host_name(const char *url, char *out, size_t n)
{
    const char *h = strstr(url, "://");
    h = h ? h + 3 : url;
    if (!strncasecmp(h, "www.", 4)) h += 4;
    snprintf(out, n, "%.*s", (int)strcspn(h, "/?#"), h);
}

static void search_url(const char *q, char *out, size_t n)
{
    char enc[1500];
    size_t j = 0;
    for (const unsigned char *s = (const unsigned char *)q; *s && j + 4 < sizeof enc; s++) {
        if (isalnum(*s) || strchr("-_.~", *s)) enc[j++] = (char)*s;
        else j += (size_t)snprintf(enc + j, 4, "%%%02X", *s);
    }
    enc[j] = 0;
    const char *at = strstr(cfg.search_url, "%s");
    if (at) snprintf(out, n, "%.*s%s%s", (int)(at - cfg.search_url), cfg.search_url, enc, at + 2);
    else snprintf(out, n, "%s%s", cfg.search_url, enc);
}

static void open_url(const char *url)
{
    popup_close();
    if (!have_cmd("xdg-open")) {
        note_add(0, _("Start"), "info", _("No web browser"), _("Install xdg-utils and a browser to open links."), 6000, false,
                 false);
        return;
    }
    char q[2400], cmd[2500];
    shell_quote(q, sizeof q, url);
    snprintf(cmd, sizeof cmd, "exec xdg-open %s", q);
    spawn(cmd);
}

/* ---------------------------------------------------------------- search */

// Results are ranked: what was opened last time for the same words, then apps
// and settings by how well their names match (and how much they are used), then
// files and near misses.
#define RANK_APP 100000
#define RANK_PICK 1000000
#define MAX_PICKS 200

static struct {
    char *query, *key; // the words typed, and what was opened for them
} picks[MAX_PICKS];
static int npicks;
static const char *pick; // for the words being searched

static void picks_load(void)
{
    for (int i = 0; i < npicks; i++) free(picks[i].query), free(picks[i].key);
    npicks = 0;
    char path[700], line[1700];
    state_path("search-picks", path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (npicks < MAX_PICKS && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab_at = strchr(line, '\t');
        if (!tab_at) continue;
        *tab_at = 0;
        picks[npicks].query = strdup(line);
        picks[npicks++].key = strdup(tab_at + 1);
    }
    fclose(f);
}

// The kinds under "More".
static bool of_kind(const File *f, int kind)
{
    if (kind == MORE_FOLDERS) return f->dir;
    static const char *ext[NMORE] = { "", "jpg jpeg png webp gif bmp avif heic svg", "mp3 flac ogg opus wav m4a aac wma",
                                      "mp4 mkv webm mov avi m4v wmv" };
    const char *dot = strrchr(f->name, '.');
    if (f->dir || !dot || !dot[1]) return false;
    size_t l = strlen(dot + 1);
    for (const char *p = ext[kind]; *p;) {
        size_t n = strcspn(p, " ");
        if (n == l && !strncasecmp(p, dot + 1, n)) return true;
        p += n + (p[n] == ' ');
    }
    return false;
}

static void result_key(int type, int index, char *out, size_t n)
{
    if (type == R_APP) snprintf(out, n, "app:%s", apps_get(index)->id);
    else if (type == R_COMMAND) snprintf(out, n, "set:%s", commands[index].name);
    else if (type == R_FILE) snprintf(out, n, "file:%s", files[index].path);
    else out[0] = 0;
}

// Remembers what was opened for the words typed, to put it first next time.
static void learn(const Result *r)
{
    char q[256], key[1500];
    match_fold(query.text, q, sizeof q);
    result_key(r->type, r->index, key, sizeof key);
    if (!q[0] || !key[0] || strchr(q, '\t') || strchr(key, '\t')) return;
    picks_load();
    int at = 0;
    while (at < npicks && strcmp(picks[at].query, q)) at++;
    if (at == npicks) {
        if (npicks < MAX_PICKS) picks[npicks].query = picks[npicks].key = NULL, npicks++;
        else at = MAX_PICKS - 1; // the oldest goes
    }
    free(picks[at].query), free(picks[at].key);
    memmove(&picks[1], &picks[0], at * sizeof *picks);
    picks[0].query = strdup(q);
    picks[0].key = strdup(key);
    char dir[600], path[700], target[2048];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_state_home());
    mkdir_p(dir);
    state_path("search-picks", path, sizeof path);
    FILE *f = file_replace_begin(path, target, sizeof target);
    if (!f) return;
    for (int i = 0; i < npicks; i++) fprintf(f, "%s\t%s\n", picks[i].query, picks[i].key);
    file_replace_end(f, target);
}

// The best few of each group, in order.
static Result top[G_COUNT][MAX_RESULTS + 1];
static int ntop[G_COUNT];

static bool ranks_before(const Result *a, const Result *b)
{
    if (a->score != b->score) return a->score > b->score;
    if (a->type != b->type) return a->type < b->type;
    return a->index < b->index; // files are newest first, apps and commands in order
}

static void consider(int type, int index, int grp, int score, const char *title)
{
    static const int tab_of[G_COUNT] = { TAB_ALL, TAB_APPS, TAB_SETTINGS, TAB_DOCS, TAB_ALL, TAB_WEB };
    if (score <= 0) return;
    if (tab == TAB_MORE && !(type == R_FILE && of_kind(&files[index], more_kind))) return;
    if (tab != TAB_ALL && tab != TAB_MORE && tab_of[grp] != tab) return;
    if (pick) {
        char key[1500];
        result_key(type, index, key, sizeof key);
        if (!strcmp(key, pick)) score += RANK_PICK;
    }
    Result r = { .type = type, .index = index, .group = grp, .score = score };
    str_copy(r.title, sizeof r.title, title);
    Result *v = top[grp];
    int n = ntop[grp], i;
    if (n == MAX_RESULTS + 1 && !ranks_before(&r, &v[n - 1])) return;
    if (n <= MAX_RESULTS) ntop[grp] = ++n;
    for (i = n - 1; i > 0 && ranks_before(&r, &v[i - 1]); i--) v[i] = v[i - 1];
    v[i] = r;
}

static int app_tier(const App *a, const char *q)
{
    int t = match_name(a->name, q), other = match_names(a->names, q);
    if (other > t) t = other;
    if (!t && (match_keywords(a->keywords, q) || match_name(a->id, q) >= M_WORD)) t = M_KEYWORD;
    return t;
}

static int command_tier(int i, const char *q)
{
    // Its translated name, or its English one.
    int t = match_name(_(commands[i].name), q), english = match_name(commands[i].name, q);
    if (english > t) t = english;
    if (t) return t;
    return match_keywords(_(commands[i].keywords), q) ? match_keywords(_(commands[i].keywords), q)
                                                      : match_keywords(commands[i].keywords, q);
}

// `need` is match_mask(q).
static int file_tier(const File *f, const char *q, uint64_t need)
{
    if (need & ~f->chars) return 0;
    int t = match_name(f->name, q);
    // Initials would match half of all the long file names.
    return t == M_INITIALS ? str_icontains(f->name, q) ? M_INSIDE : 0 : t;
}

// Apps rise with use, past the next tier up but not past an exact name.
static int app_score(const App *a, int tier)
{
    if (tier < M_KEYWORD) return tier * 10;
    double w = a ? apps_weight(a->id) : 0;
    int bonus = w > 0 ? (int)(40 * log2(1 + w)) : 0;
    bonus = bonus > 150 ? 150 : bonus;
    return RANK_APP + (tier == M_EXACT ? 12000 + bonus : (tier + bonus) * 10);
}

// How good the best name match of these words is. Files count only from a
// prefix if `strict`.
static int name_strength(const char *q, bool strict)
{
    int best = 0;
    for (int i = 0; i < apps_count() && best < M_INSIDE; i++) {
        const App *a = apps_get(i);
        if (!listed(a)) continue;
        int t = app_tier(a, q);
        best = t > best ? t : best;
    }
    for (int i = 0; i < NCOMMANDS && best < M_INSIDE; i++) {
        int t = command_tier(i, q);
        best = t > best ? t : best;
    }
    uint64_t need = match_mask(q);
    for (int i = 0; i < nfiles && best < M_INSIDE; i++) {
        int t = file_tier(&files[i], q, need);
        if (t > best && (!strict || t >= M_PREFIX)) best = t;
    }
    return best;
}

// What to search for: the words as typed, unless they only make sense on
// another keyboard layout ("ыеуфь" for "steam").
static const char *meant(const char *q, char *alt, size_t n)
{
    int chars = 0, layouts = wl_layout_count();
    for (const char *s = q; *s; s++) chars += (*s & 0xC0) != 0x80;
    if (chars < 2 || name_strength(q, false) >= M_INSIDE) return q;
    for (int v = 0; v < 2 + layouts * layouts; v++) {
        bool typed = v < 2 ? match_ru_us(q, v == 1, alt, n) : wl_relayout(q, (v - 2) / layouts, (v - 2) % layouts, alt, n);
        if (typed && name_strength(alt, true) >= M_INSIDE) return alt;
    }
    return q;
}

static bool recently_opened(const char *path)
{
    for (int i = 0; i < nopened; i++)
        if (!strcmp(opened[i].path, path)) return true;
    return false;
}

static void search(void)
{
    nresults = selected = 0;
    memset(ntop, 0, sizeof ntop);
    const char *q = query.text;
    if (!*q) return;
    char typed[256];
    match_fold(q, typed, sizeof typed);
    pick = NULL;
    for (int i = 0; i < npicks; i++)
        if (!strcmp(picks[i].query, typed)) pick = picks[i].key;
    double v;
    bool mathy = strpbrk(q, "+-*/^%") || strstr(q, "×") || strstr(q, "÷");
    if (mathy && eval_expr(q, &v)) {
        char num[64], title[96];
        format_number(v, num, sizeof num);
        snprintf(title, sizeof title, "= %s", num);
        consider(R_MATH, 0, G_BEST, RANK_APP + 100000, title);
    }

    char alt[256];
    const char *words = meant(q, alt, sizeof alt);
    bool found = false; // an app or a setting
    for (int i = 0; i < apps_count(); i++) {
        const App *a = apps_get(i);
        int t = listed(a) ? app_tier(a, words) : 0;
        found |= t > 0;
        consider(R_APP, i, G_APPS, t ? app_score(a, t) + 1 : 0, a->name);
    }
    for (int i = 0; i < NCOMMANDS; i++) {
        int t = command_tier(i, words);
        found |= t > 0;
        consider(R_COMMAND, i, G_SETTINGS, t ? app_score(NULL, t) : 0, _(commands[i].name));
    }
    if (!found) { // forgive a typo or two, only when nothing else answers
        for (int i = 0; i < apps_count(); i++) {
            const App *a = apps_get(i);
            if (listed(a) && (match_typo(a->name, words) || match_typo(a->names, words)))
                consider(R_APP, i, G_APPS, app_score(a, M_TYPO) + 1, a->name);
        }
        for (int i = 0; i < NCOMMANDS; i++)
            if (match_typo(_(commands[i].name), words) || match_typo(commands[i].name, words))
                consider(R_COMMAND, i, G_SETTINGS, app_score(NULL, M_TYPO), _(commands[i].name));
    }
    uint64_t need = match_mask(words);
    for (int i = 0; i < nfiles; i++) {
        int t = file_tier(&files[i], words, need);
        if (t) consider(R_FILE, i, G_FILES, t * 10 + (recently_opened(files[i].path) ? 5 : 0), files[i].name);
    }

    char first[128];
    snprintf(first, sizeof first, "%.*s", (int)strcspn(q, " "), q);
    if (first[0] && !strchr(first, '/') && have_cmd(first)) consider(R_RUN, 0, G_RUN, 2, q);
    if (looks_url(q)) consider(R_URL, 0, G_WEB, RANK_APP + 50000, q);
    consider(R_WEB, 0, G_WEB, 1, q);

    // The best match on its own, then the rest grouped by kind.
    int best = -1;
    for (int g = 0; g < G_COUNT; g++)
        if (ntop[g] && (best < 0 || ranks_before(&top[g][0], &top[best][0]))) best = g;
    if (best < 0) return;
    results[nresults] = top[best][0];
    results[nresults++].group = G_BEST;
    static const int most[G_COUNT] = { 1, 4, 3, 4, 1, 1 };
    for (int g = G_BEST; g < G_COUNT; g++) { // a sum that a remembered pick outranked stays
        int limit = tab ? MAX_RESULTS : most[g];
        for (int i = g == best, n = 0; i < ntop[g] && n < limit && nresults < MAX_RESULTS; i++, n++)
            results[nresults++] = top[g][i];
    }
}

// The scan has finished: everything that shows files is rebuilt.
static void files_changed(void)
{
    if (popup_kind() != POP_START && popup_kind() != POP_SEARCH) {
        nresults = 0; // they pointed into the old list
        return;
    }
    build_recs();
    if (query.text[0]) {
        int type = -1;
        char title[200] = "";
        if (selected < nresults) type = results[selected].type, str_copy(title, sizeof title, results[selected].title);
        search();
        for (int i = 0; i < nresults; i++)
            if (results[i].type == type && !strcmp(results[i].title, title)) {
                selected = i;
                break;
            }
    }
    popup_redraw();
}

int start_fd(void) { return scan.running ? scan.wake[0] : -1; }

void start_pump(void)
{
    char c;
    if (!scan.running || read(scan.wake[0], &c, 1) != 1) return;
    pthread_join(scan.thread, NULL);
    scan.running = false;
    for (int i = 0; i < nfiles; i++) free(files[i].path);
    free(files);
    files = scan.files;
    nfiles = scan.n;
    files_changed();
    if (scan.again) {
        scan.again = false;
        scan_files();
    }
}

void start_init(void) { scan_files(); } // so that the first opening has them

/* ---------------------------------------------------------------- actions */

static void launch(const App *a)
{
    popup_close();
    shell_note_launch();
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
    shell_quote(q, sizeof q, dir[0] ? dir : "/");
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

static int command_of(const char *name)
{
    for (int i = 0; i < NCOMMANDS; i++)
        if (!strcmp(commands[i].name, name)) return i;
    return -1;
}

static void open_item(const PinItem *it)
{
    PinItem copy = *it; // closing Start must not pull it away
    switch (copy.kind) {
    case 'a': {
        const App *a = apps_find(copy.value);
        if (a) launch(a);
        break;
    }
    case 'p': open_file(copy.value); break;
    case 'u': open_url(copy.value); break;
    case 's': {
        int c = command_of(copy.value);
        if (c >= 0) run_command(commands[c].cmd);
        break;
    }
    }
}

static void open_rec(int i)
{
    if (i < 0 || i >= nrecs) return;
    if (recs[i].path) open_file(recs[i].path);
    else {
        const App *a = apps_find(recs[i].app);
        if (a) launch(a);
    }
}

static void open_group(int at, bool keyboard)
{
    group = at;
    naming = false;
    scroll_jump(&over_scroll, 0);
    if (keyboard && at >= 0 && pins[at].nkids) popup_focus_set(ID_KID, 0);
}

static void start_naming(void)
{
    if (group < 0) return;
    naming = true;
    tf_set(&name_field, pins[group].item.value);
    name_field.select_all = true;
    popup_focus_hide();
}

static void commit_name(void)
{
    if (!naming || group < 0) return;
    naming = false;
    pins_rename(group, name_field.text);
    pins_changed();
}

static void close_overlay(void)
{
    bool keyboard = popup_focus(NULL, NULL);
    commit_name();
    if (category >= 0 && keyboard) popup_focus_set(ID_CAT, category);
    if (group >= 0 && keyboard)
        for (int i = 0; i < nshown; i++)
            if (shown[i] == group) popup_focus_set(ID_PIN, i);
    category = group = -1;
    index_open = naming = false;
}

static bool result_item(const Result *r, PinItem *it)
{
    *it = (PinItem){ 0 };
    switch (r->type) {
    case R_APP: it->kind = 'a'; str_copy(it->value, sizeof it->value, apps_get(r->index)->id); return true;
    case R_FILE: it->kind = 'p'; str_copy(it->value, sizeof it->value, files[r->index].path); return true;
    case R_COMMAND: it->kind = 's'; str_copy(it->value, sizeof it->value, commands[r->index].name); return true;
    case R_URL:
        it->kind = 'u';
        full_url(r->title, it->value, sizeof it->value);
        host_name(it->value, it->label, sizeof it->label);
        return true;
    default: return false;
    }
}

static void activate_result(int i)
{
    if (i < 0 || i >= nresults) return;
    Result r = results[i];
    learn(&r);
    char url[2100];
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
    case R_URL:
        full_url(r.title, url, sizeof url);
        open_url(url);
        break;
    case R_WEB:
        search_url(r.title, url, sizeof url);
        open_url(url);
        break;
    }
}

// The command line without its %f, %U and so on.
static void without_codes(const char *exec, char *out, size_t n)
{
    size_t j = 0;
    for (const char *s = exec; *s && j + 1 < n; s++) {
        if (*s == '%') {
            if (s[1] == '%') out[j++] = '%';
            if (s[1]) s++;
            continue;
        }
        out[j++] = *s;
    }
    out[j] = 0;
}

// In a terminal, where sudo asks for the password; the app keeps the session.
// The terminal stays open if sudo refuses, so the reason can be read.
static void run_as_admin(const App *a)
{
    char exec[600], q[800], cmd[1200];
    without_codes(a->exec, exec, sizeof exec);
    shell_quote(q, sizeof q, exec);
    popup_close();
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

static bool can_uninstall(const App *a) { return strncmp(a->id, "winlose-", 8) != 0; }

static void uninstall(const App *a)
{
    char f[800], n[300], cmd[1200];
    shell_quote(f, sizeof f, a->path);
    shell_quote(n, sizeof n, a->name);
    popup_close();
    snprintf(cmd, sizeof cmd, "exec winlose-terminal -e winlose-uninstall %s %s", f, n);
    spawn(cmd);
}

enum {
    A_OPEN = 1, A_PIN, A_UNPIN, A_TASKBAR, A_UNTASKBAR, A_LOCATION, A_COPYPATH, A_COPYLINK, A_HIDE, A_FRONT, A_LEFT,
    A_RIGHT, A_RENAME, A_UNGROUP, A_OUT, A_ADMIN, A_UNINSTALL, A_UNINSTALL_YES, A_CANCEL, A_HIDEAPP, A_ACCOUNT, A_LOCK,
    A_SIGNOUT, A_SWITCH, A_SLEEP, A_SHUTDOWN, A_RESTART, A_RESTART_SHELL, A_CATEGORY, A_GRID, A_LIST, A_ICON, A_SETTINGS,
    A_MORE_KIND = 40, // + MORE_*
    A_JUMP = 50,      // + the recent file
    A_TASK = 60,      // + the task
};

static void act(int id);

// The pin the target is at, preferring the one the menu was opened on.
static int target_at(int *kid)
{
    if (target.pin >= 0) {
        *kid = target.kid;
        return target.pin;
    }
    return pins_find(target.item.kind, target.item.value, kid);
}

// Moves a pin among the shown ones: to the front (to = -1000) or by one.
static void move_shown(int at, int by)
{
    for (int s = 0; s < nshown; s++)
        if (shown[s] == at) {
            int t = by < -nshown ? 0 : s + by;
            if (t >= 0 && t < nshown) pins_move(at, shown[t]);
            break;
        }
}

static void act(int id)
{
    const App *a = target.item.kind == 'a' ? apps_find(target.item.value) : NULL;
    int kid = -1, at;
    if (id >= A_JUMP && id < A_JUMP + MAX_JUMPS) {
        if (a && id - A_JUMP < njumps) {
            char path[1024];
            str_copy(path, sizeof path, jumps[id - A_JUMP]);
            popup_close();
            apps_open(a, path);
        }
        return;
    }
    if (id >= A_TASK && id < A_TASK + MAX_TASKS) {
        if (a && id - A_TASK < ntasks) {
            popup_close();
            apps_run(a, tasks[id - A_TASK].exec);
        }
        return;
    }
    if (id >= A_MORE_KIND && id < A_MORE_KIND + NMORE) {
        tab = TAB_MORE;
        more_kind = id - A_MORE_KIND;
        popup_focus_hide();
        search();
        popup_redraw();
        return;
    }
    switch (id) {
    case A_OPEN:
        if (target.item.kind == 'f') {
            if ((at = target_at(&kid)) >= 0) open_group(at, popup_focus(NULL, NULL));
        } else
            open_item(&target.item);
        break;
    case A_PIN:
        pins_add(target.item.kind, target.item.value, target.item.label);
        pins_changed();
        break;
    case A_UNPIN:
        at = target_at(&kid);
        pins_remove(at, kid);
        if (group >= 0 && (group >= npins || pins[group].item.kind != 'f')) group = -1;
        pins_changed();
        break;
    case A_FRONT:
    case A_LEFT:
    case A_RIGHT:
        at = target_at(&kid);
        move_shown(at, id == A_FRONT ? -100000 : id == A_LEFT ? -1 : 1);
        pins_changed();
        break;
    case A_RENAME:
        if ((at = target_at(&kid)) >= 0) {
            open_group(at, false);
            start_naming();
        }
        break;
    case A_UNGROUP:
        at = target_at(&kid);
        pins_ungroup(at);
        group = -1;
        pins_changed();
        break;
    case A_OUT:
        if (target.pin >= 0 && target.kid >= 0) {
            pins_take_out(target.pin, target.kid, target.pin + 1);
            group = -1;
            pins_changed();
        }
        break;
    case A_TASKBAR:
    case A_UNTASKBAR:
        if (a) taskbar_pin(a, id == A_TASKBAR);
        break;
    case A_LOCATION:
        if (a) open_location(a->path);
        else open_location(target.item.value);
        break;
    case A_ADMIN:
        if (a) run_as_admin(a);
        break;
    case A_HIDEAPP:
        if (a) {
            char body[200];
            snprintf(body, sizeof body, _("%s is no longer listed. Show it again in Settings > Start."), a->name);
            apps_set_hidden(a->id, true);
            note_add(0, _("Start"), "eye-off", _("Hidden from Start"), body, 6000, false, false);
            build_recs();
            build_categories();
            search();
        }
        break;
    case A_UNINSTALL: // ask first, as Windows does
        if (a) {
            char title[200];
            snprintf(title, sizeof title, _("Uninstall %s?"), a->name);
            MenuItem m[] = {
                { title, NULL, NULL, 0, .disabled = true },
                { .separator = true },
                { _("Uninstall"), "trash", NULL, A_UNINSTALL_YES, .danger = true },
                { _("Cancel"), "close", NULL, A_CANCEL },
            };
            menu_show(menu_x, menu_y, m, 4, act);
        }
        break;
    case A_UNINSTALL_YES:
        if (a) uninstall(a);
        break;
    case A_ICON: {
        if (!a) break;
        char key[160];
        snprintf(key, sizeof key, "app:%s", a->id);
        popup_close();
        icons_choose(key);
        break;
    }
    case A_COPYPATH:
    case A_COPYLINK:
        wl_copy(target.item.value);
        popup_close();
        break;
    case A_HIDE:
        lines_load(&hidden, "hidden-recommended");
        lines_add(&hidden, target.item.value, (long long)time(NULL));
        lines_save(&hidden, "hidden-recommended");
        build_recs();
        break;
    case A_ACCOUNT:
        popup_close();
        spawn("exec winlose-app settings system");
        break;
    case A_SETTINGS:
        popup_close();
        spawn("exec winlose-app settings start");
        break;
    case A_LOCK: shell_power("lock"); break;
    case A_SIGNOUT: shell_power("signout"); break;
    case A_SWITCH: shell_power("switch"); break;
    case A_SLEEP: shell_power("sleep"); break;
    case A_SHUTDOWN: shell_power("shutdown"); break;
    case A_RESTART: shell_power("restart"); break;
    case A_RESTART_SHELL: shell_power("restart-shell"); break;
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

/* ---------------------------------------------------------------- menus */

static void show_menu(float x, float y, const MenuItem *m, int n)
{
    menu_x = x;
    menu_y = y;
    menu_show(x, y, m, n, act);
}

static void menu_above(Rectangle r, const MenuItem *m, int n)
{
    show_menu(r.x + r.width / 2 - menu_width(m, n) / 2, r.y - menu_height(m, n) - 8, m, n);
}

enum { AT_PIN, AT_KID, AT_APP, AT_RECENT, AT_RESULT };

// The menu of an app, file, website or setting, with the app's jump list.
static void item_menu(const PinItem *it, int where, float x, float y)
{
    target.item = *it;
    if (where != AT_PIN && where != AT_KID) target.pin = target.kid = -1;
    const App *a = it->kind == 'a' ? apps_find(it->value) : NULL;
    int kid, at = target.pin >= 0 ? target.pin : pins_find(it->kind, it->value, &kid);
    int pos = -1; // among the shown pins
    for (int s = 0; s < nshown; s++)
        if (shown[s] == at) pos = s;

    MenuItem m[32];
    int n = 0;
    if (it->kind == 'f') {
        m[n++] = (MenuItem){ _("Open"), "external", NULL, A_OPEN };
        m[n++] = (MenuItem){ _("Rename"), "rename", "F2", A_RENAME };
    } else {
        if (a) {
            build_jumps(a);
            if (njumps) m[n++] = (MenuItem){ _("Recent"), NULL, NULL, 0, .disabled = true };
            for (int k = 0; k < njumps; k++) m[n++] = (MenuItem){ base_name(jumps[k]), "document", NULL, A_JUMP + k };
            if (ntasks) m[n++] = (MenuItem){ _("Tasks"), NULL, NULL, 0, .disabled = true };
            for (int k = 0; k < ntasks; k++) m[n++] = (MenuItem){ tasks[k].name, "external", NULL, A_TASK + k };
            if (njumps || ntasks) m[n++] = (MenuItem){ .separator = true };
        }
        m[n++] = (MenuItem){ _("Open"), "external", NULL, A_OPEN };
        if (a) m[n++] = (MenuItem){ _("Run as administrator"), "shield", NULL, A_ADMIN };
    }
    if (where != AT_PIN && where != AT_KID)
        m[n++] = at >= 0 ? (MenuItem){ _("Unpin from Start"), "unpin", NULL, A_UNPIN }
                         : (MenuItem){ _("Pin to Start"), "pin", NULL, A_PIN };
    else if (it->kind == 'f') {
        m[n++] = (MenuItem){ _("Ungroup"), "grid", NULL, A_UNGROUP };
        m[n++] = (MenuItem){ _("Unpin from Start"), "unpin", NULL, A_UNPIN };
    } else
        m[n++] = (MenuItem){ _("Unpin from Start"), "unpin", NULL, A_UNPIN };
    if (where == AT_PIN && pos > 0) {
        m[n++] = (MenuItem){ _("Move to front"), "arrow-up", NULL, A_FRONT };
        m[n++] = (MenuItem){ _("Move left"), "chevron-left", NULL, A_LEFT };
    }
    if (where == AT_PIN && pos >= 0 && pos < nshown - 1)
        m[n++] = (MenuItem){ _("Move right"), "chevron-right", NULL, A_RIGHT };
    if (where == AT_KID) m[n++] = (MenuItem){ _("Remove from folder"), "external", NULL, A_OUT };
    if (a) {
        m[n++] = (MenuItem){ .separator = true };
        m[n++] = taskbar_pinned(a) ? (MenuItem){ _("Unpin from taskbar"), "unpin", NULL, A_UNTASKBAR }
                                   : (MenuItem){ _("Pin to taskbar"), "pin", NULL, A_TASKBAR };
        m[n++] = (MenuItem){ _("Change icon…"), "image", NULL, A_ICON };
        m[n++] = (MenuItem){ _("Open file location"), "folder", NULL, A_LOCATION };
        if (where != AT_PIN && where != AT_KID)
            m[n++] = (MenuItem){ _("Hide from Start"), "eye-off", NULL, A_HIDEAPP };
        if (can_uninstall(a)) m[n++] = (MenuItem){ _("Uninstall"), "trash", NULL, A_UNINSTALL };
    } else if (it->kind == 'p') {
        m[n++] = (MenuItem){ .separator = true };
        m[n++] = (MenuItem){ _("Open file location"), "folder", NULL, A_LOCATION };
        m[n++] = (MenuItem){ _("Copy path"), "copy", NULL, A_COPYPATH };
    } else if (it->kind == 'u')
        m[n++] = (MenuItem){ _("Copy link"), "copy", NULL, A_COPYLINK };
    if (where == AT_RECENT) m[n++] = (MenuItem){ _("Remove from list"), "close", NULL, A_HIDE };
    show_menu(x, y, m, n);
}

static PinItem app_item(const char *id)
{
    PinItem it = { .kind = 'a' };
    str_copy(it.value, sizeof it.value, id);
    return it;
}

static PinItem file_item(const char *path)
{
    PinItem it = { .kind = 'p' };
    str_copy(it.value, sizeof it.value, path);
    return it;
}

typedef struct {
    int id;
    const char *glyph, *label;
} Action;

#define MAX_ACTIONS 16

static int result_actions(const Result *r, Action *out)
{
    int n = 0;
    if (r->type == R_MATH) {
        out[n++] = (Action){ A_OPEN, "copy", _("Copy result") };
        return n;
    }
    out[n++] = (Action){ A_OPEN, "external",
                         r->type == R_RUN ? tr_c("action", "Run") : r->type == R_WEB ? _("Search in the browser") : _("Open") };
    PinItem it;
    if (!result_item(r, &it)) return n;
    const App *a = it.kind == 'a' ? apps_find(it.value) : NULL;
    if (a) out[n++] = (Action){ A_ADMIN, "shield", _("Run as administrator") };
    if (it.kind == 'a' || it.kind == 'p') out[n++] = (Action){ A_LOCATION, "folder", _("Open file location") };
    out[n++] = pins_find(it.kind, it.value, NULL) >= 0 ? (Action){ A_UNPIN, "unpin", _("Unpin from Start") }
                                                       : (Action){ A_PIN, "pin", _("Pin to Start") };
    if (it.kind == 'p') out[n++] = (Action){ A_COPYPATH, "copy", _("Copy path") };
    if (it.kind == 'u') out[n++] = (Action){ A_COPYLINK, "copy", _("Copy link") };
    if (!a) return n;
    out[n++] = taskbar_pinned(a) ? (Action){ A_UNTASKBAR, "unpin", _("Unpin from taskbar") }
                                 : (Action){ A_TASKBAR, "pin", _("Pin to taskbar") };
    out[n++] = (Action){ A_ICON, "image", _("Change icon") };
    if (can_uninstall(a)) out[n++] = (Action){ A_UNINSTALL, "trash", _("Uninstall") };
    build_jumps(a);
    for (int k = 0; k < ntasks && n < MAX_ACTIONS; k++) out[n++] = (Action){ A_TASK + k, "external", tasks[k].name };
    for (int k = 0; k < njumps && n < MAX_ACTIONS; k++)
        out[n++] = (Action){ A_JUMP + k, "document", base_name(jumps[k]) };
    return n;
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

// A rounded tile with a glyph, for websites and settings pages.
static void glyph_tile(const char *glyph, float size)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(size), FIXED(size) }, .childAlignment = { CENTER_X, CENTER_Y } },
                   .custom = lay_decor((Decor){ .radius = size / 5, .fill = T.accent_soft }) }) {
        lay_glyph(glyph, size * 0.56f, T.text);
    }
}

static void item_icon(const PinItem *it, const Pin *folder, float size);

// A pinned folder: a tile with its first four pins in miniature.
static void folder_tile(const Pin *p, float size)
{
    float pad = roundf(size / 10), gap = 2, mini = floorf((size - 2 * pad - gap) / 2);
    Color fill = T.dark ? gfx_rgba(0xFFFFFF, 26) : gfx_rgba(0x000000, 16);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(size), FIXED(size) },
                               .padding = CLAY_PADDING_ALL((uint16_t)pad), .childGap = (uint16_t)gap },
                   .custom = lay_decor((Decor){ .radius = size / 4, .fill = fill }) }) {
        int k = 0;
        for (int row = 0; row < 2; row++)
            CLAY_AUTO_ID({ .layout.childGap = (uint16_t)gap }) {
                for (int col = 0; col < 2; col++) {
                    while (k < p->nkids && !pins_shown(&p->kids[k])) k++;
                    if (k < p->nkids) item_icon(&p->kids[k++], NULL, mini);
                }
            }
    }
}

static void item_icon(const PinItem *it, const Pin *folder, float size)
{
    switch (it->kind) {
    case 'a': {
        const App *a = apps_find(it->value);
        lay_app(a, a ? a->name : it->value, size);
        break;
    }
    case 'p': lay_file(it->value, dir_exists(it->value), size); break;
    case 'u': glyph_tile("globe", size); break;
    case 's': {
        int c = command_of(it->value);
        glyph_tile(c >= 0 ? commands[c].glyph : "gear", size);
        break;
    }
    case 'f':
        if (folder) folder_tile(folder, size);
        break;
    }
}

// An icon in a grid with its name underneath: an app, or a pin.
static void grid_cell(Ui *u, int id, int arg, const PinItem *it, const Pin *folder, const App *a, float width,
                      bool joining)
{
    bool held = ui_held(u, id, arg);
    Decor highlight = { .radius = 4, .fill = held ? T.card_press : ui_hot(u, id, arg) ? T.card_hover : BLANK };
    if (drag.active) highlight.fill = BLANK;
    if (joining) highlight.fill = T.card_press, highlight.border = 1, highlight.line = T.accent;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(CELL_H) }, .padding = { 2, 2, 2, 2 } },
                   .custom = lay_decor((Decor){ .hit = id, .arg = arg }) }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .padding = { 2, 2, 10, 0 },
                                   .childAlignment.x = CENTER_X },
                       .custom = lay_decor(highlight) }) {
            float size = held && !drag.active ? 28 : 32;
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(32), FIXED(32) }, .childAlignment = { CENTER_X, CENTER_Y } } }) {
                if (a) lay_app(a, a->name, size);
                else item_icon(it, folder, size);
            }
            lay_space(FIXED(0), FIXED(6));
            const char *name = a ? a->name : pins_name(it);
            lay_paint(GROW, FIXED(30), paint_name, &name, sizeof name);
        }
    }
}

static void app_cell(Ui *u, int id, int arg, const App *a, float width)
{
    grid_cell(u, id, arg, NULL, NULL, a, width, false);
}

static void rec_item(Ui *u, int i, float width)
{
    const Rec *r = &recs[i];
    const App *a = r->path ? NULL : apps_find(r->app);
    char detail[128];
    if (!r->path) str_copy(detail, sizeof detail, _("Recently added"));
    else when(r->time, detail, sizeof detail);
    const char *name = r->path ? base_name(r->path) : a ? a->name : r->app;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(52) }, .padding = { 8, 8, 0, 0 }, .childGap = 12,
                               .childAlignment.y = CENTER_Y },
                   .custom = lay_decor((Decor){ .radius = 4, .hit = ID_RECENT, .arg = i,
                                                .fill = ui_hot(u, ID_RECENT, i) ? T.card_hover : BLANK }) }) {
        if (r->path) lay_file(r->path, false, 32);
        else lay_app(a, name, 32);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .childGap = 5 } }) {
            lay_label(FW_REGULAR, 13, T.text, name);
            lay_label(FW_REGULAR, 12, T.text2, detail);
        }
    }
}

// Rows of Recent, from the start of the list.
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
    int cols = large && width >= 560 ? 4 : width >= 400 ? 3 : 2;
    float inner = width - 2 * PAD, gap = 24;
    float size = floorf((inner - (cols - 1) * gap) / cols);
    if (size > 160) size = 160;
    gap = floorf((inner - cols * size) / (cols - 1));
    float slot = floorf((size - 3 * 16) / 2);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { PAD, PAD, 4, 0 }, .childGap = 12 } }) {
        for (int first = 0; first < ncats; first += cols) {
            CLAY_AUTO_ID({ .layout.childGap = (uint16_t)gap }) {
                for (int k = first; k < ncats && k < first + cols; k++) {
                    int c = cat_order[k];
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
                            lay_label_center(FW_REGULAR, 12, T.text, _(cat_names[c]));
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

// A row of the list view; new apps say so.
static void app_row(Ui *u, int id, int i)
{
    const App *a = apps_get(i);
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(40) }, .padding = { 4, 12, 0, 0 }, .childGap = 14,
                               .childAlignment.y = CENTER_Y },
                   .custom = lay_decor((Decor){ .radius = 4, .hit = id, .arg = i,
                                                .fill = ui_hot(u, id, i) ? T.card_hover : BLANK }) }) {
        lay_app(a, a->name, 24);
        lay_label(FW_REGULAR, 13, T.text, a->name);
        if (is_new(a)) lay_text(FW_REGULAR, 12, T.accent, tr_c("badge", "New"));
    }
}

// Above the alphabet, when "Show most used apps" is on.
static void most_view(Ui *u, float width, int cols, bool list)
{
    int top[8];
    int n = most_used(top, cols > 6 || list ? 6 : cols);
    if (!n) return;
    float cell = floorf((width - 2 * (PAD - 8)) / cols);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT },
                               .padding = { PAD - 8, PAD - 8, 0, 8 } } }) {
        CLAY_AUTO_ID({ .layout = { .padding = { 8, 0, 6, 6 } } }) {
            lay_text(FW_SEMIBOLD, 12, T.text2, _("Most used"));
        }
        if (list)
            for (int i = 0; i < n; i++) app_row(u, ID_MOST, top[i]);
        else
            CLAY_AUTO_ID({ 0 }) {
                for (int i = 0; i < n; i++) app_cell(u, ID_MOST, top[i], apps_get(top[i]), cell);
            }
    }
}

// All apps in alphabetical order under letter headers, as a grid or as a list.
static void letter_view(Ui *u, float width, int cols, bool list)
{
    float cell = floorf((width - 2 * (PAD - 8)) / cols);
    int in_row[16], n = 0, letter = 0;
    static bool seen[0x500];
    memset(seen, 0, sizeof seen);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT },
                               .padding = { PAD - 8, PAD - 8, 0, 0 } } }) {
        for (int i = 0; i <= apps_count(); i++) {
            const App *a = i < apps_count() ? apps_get(i) : NULL;
            if (a && !listed(a)) continue;
            int next = a ? match_letter(a->name) : 0;
            if (n && (n == cols || next != letter || !a)) {
                CLAY_AUTO_ID({ 0 }) {
                    for (int k = 0; k < n; k++) app_cell(u, ID_ALLAPP, in_row[k], apps_get(in_row[k]), cell);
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
            if (list) app_row(u, ID_ALLAPP, i);
            else in_row[n++] = i;
        }
    }
}

/* ---- pinned ---- */

// The pins as they are drawn while one is dragged: -1 is where it would land.
static int pin_order(int *order)
{
    int n = 0;
    bool moving = drag.active && (drag.kind == D_PIN || drag.kind == D_NEW);
    for (int i = 0; i < nshown; i++) {
        if (moving && drag.kind == D_PIN && i == drag.from) continue;
        if (moving && n == drag.gap) order[n++] = -1;
        order[n++] = i;
    }
    if (moving && drag.gap >= n) order[n++] = -1;
    return n;
}

static void pinned_view(Ui *u, float width, int cols, float cell)
{
    bool expanded = cfg.start_pins_all;
    section(u, _("Pinned"), nshown > 2 * cols ? expanded ? _("Show less") : _("Show all") : NULL, ID_SHOWALL,
            expanded ? "chevron-up" : "chevron-down");
    int order[MAX_PINS + 1], n = pin_order(order);
    int count = expanded || n < 2 * cols ? n : 2 * cols;
    CLAY(CLAY_ID("start-pins"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT },
                                              .padding = { PAD - 8, PAD - 8, 0, 0 } } }) {
        if (!count) message(_("Drop here to pin."));
        for (int first = 0; first < count; first += cols)
            CLAY_AUTO_ID({ 0 }) {
                for (int i = first; i < count && i < first + cols; i++) {
                    if (order[i] < 0) {
                        lay_space(FIXED(cell), FIXED(CELL_H));
                        continue;
                    }
                    const Pin *p = &pins[shown[order[i]]];
                    grid_cell(u, ID_PIN, order[i], &p->item, p, NULL, cell, drag.active && drag.merge == order[i]);
                }
            }
    }
}

/* ---- pages ---- */

static void view_home(Ui *u, float width, float height)
{
    int most = large ? 8 : 6, cols = (int)(width / CELL_W);
    cols = cols < 3 ? 3 : cols > most ? most : cols;
    pin_cols = cols;
    float cell = floorf((width - 2 * (PAD - 8)) / cols);
    pin_cell = cell;

    CLAY(CLAY_ID("start-page"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(height) },
                                              .padding = { 0, 0, 8, 16 } },
                                  .clip = { .vertical = true, .childOffset = { 0, -roundf(page_scroll.pos) } } }) {
        // Sections with nothing to show collapse.
        bool any = false;
        if (cfg.start_show_pinned && (nshown || (drag.active && drag.kind == D_NEW))) {
            pinned_view(u, width, cols, cell);
            any = true;
        }
        if (cfg.start_show_recent && nrecs) {
            if (any) lay_space(FIXED(0), FIXED(12));
            int rcols = large && width >= 560 ? 3 : width >= 360 ? 2 : 1;
            section(u, _("Recent"), nrecs > 2 * rcols ? _("More") : NULL, ID_MORE, "chevron-right");
            rec_grid(u, width, rcols, nrecs < 2 * rcols ? nrecs : 2 * rcols);
            any = true;
        }
        if (cfg.start_show_all) {
            if (any) lay_space(FIXED(0), FIXED(12));
            bool grid = !strcmp(cfg.start_view, "grid"), list = !strcmp(cfg.start_view, "list");
            section(u, _("All"), grid ? _("View: Grid") : list ? _("View: List") : _("View: Category"), ID_VIEW,
                    "chevron-down");
            if (cfg.start_most_used && (grid || list)) most_view(u, width, list ? 1 : cols, list);
            if (grid || list) letter_view(u, width, list ? 1 : cols, list);
            else category_view(u, width);
            any = true;
        }
        if (!any) {
            lay_space(FIXED(0), FIXED(24));
            message(cfg.start_show_pinned || cfg.start_show_recent || cfg.start_show_all
                        ? _("Nothing to show yet: pin apps from search, or turn on All.")
                        : _("All of Start's sections are turned off."));
            CLAY_AUTO_ID({ .layout.padding = { PAD, 0, 4, 0 } }) {
                lay_button(170, 32, ID_LINK, 0, _("Start settings"), "gear", false);
            }
        }
    }
}

// Everything in Recent, after "More".
static void view_more(Ui *u, float width, float height)
{
    CLAY(CLAY_ID("start-page"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(height) },
                                              .padding = { 0, 0, 8, 16 } },
                                  .clip = { .vertical = true, .childOffset = { 0, -roundf(page_scroll.pos) } } }) {
        section(u, _("Recent"), _("Back"), ID_BACK, "chevron-left");
        if (nrecs) rec_grid(u, width, width >= 440 ? 2 : 1, nrecs);
        else message(_("Nothing here yet."));
    }
}

// Search (Win+S) before anything is typed: top apps and recent files.
static void view_top(Ui *u, float width, float height)
{
    int rows = (int)((height - 40) / 46);
    rows = rows < 1 ? 1 : rows > 6 ? 6 : rows;
    int top[6], n = most_used(top, rows);
    for (int i = 0; i < npins && n < rows; i++) { // then the pinned ones
        const App *a = pins[i].item.kind == 'a' ? apps_find(pins[i].item.value) : NULL;
        if (!a || !listed(a)) continue;
        int index = (int)(a - apps_get(0));
        bool again = false;
        for (int k = 0; k < n; k++) again |= top[k] == index;
        if (!again) top[n++] = index;
    }
    CLAY(CLAY_ID("start-page"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(height) } },
                                    .clip = { .vertical = true, .childOffset = { 0, -roundf(page_scroll.pos) } } }) {
        if (search_mode && npicks > 0) {
            lay_space(FIXED(0), FIXED(4));
            section(u, _("Recent searches"), NULL, 0, NULL);
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .padding = { PAD - 8, PAD - 8, 0, 0 },
                                       .childGap = 2 } }) {
                int shown = npicks < 4 ? npicks : 4;
                for (int i = 0; i < shown; i++) {
                    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(38) }, .padding = { 8, 8, 0, 0 }, .childGap = 12,
                                               .childAlignment.y = CENTER_Y },
                                   .custom = lay_decor((Decor){ .radius = 6, .hit = ID_HISTORY, .arg = i,
                                                                .fill = ui_hot(u, ID_HISTORY, i) ? T.card_hover : BLANK }) }) {
                        lay_glyph("search", 16, T.text2);
                        lay_label(FW_REGULAR, 13.5f, T.text, picks[i].query);
                    }
                }
            }
            lay_space(FIXED(0), FIXED(10));
        }
        lay_space(FIXED(0), FIXED(4));
        section(u, _("Top apps"), NULL, 0, NULL);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .padding = { PAD - 8, PAD - 8, 0, 0 },
                                   .childGap = 2 } }) {
            for (int i = 0; i < n; i++) {
                const App *a = apps_get(top[i]);
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(44) }, .padding = { 8, 8, 0, 0 }, .childGap = 14,
                                           .childAlignment.y = CENTER_Y },
                               .custom = lay_decor((Decor){ .radius = 6, .hit = ID_TOP, .arg = top[i],
                                                            .fill = ui_hot(u, ID_TOP, top[i]) ? T.card_hover
                                                                                              : BLANK }) }) {
                    lay_app(a, a->name, 28);
                    lay_label(FW_REGULAR, 13.5f, T.text, a->name);
                }
            }
        }
        int left = (int)((height - 44 - n * 46 - 14 - 40) / 56), cols = width >= 440 ? 2 : 1;
        if (left >= 1 && nrecs) {
            lay_space(FIXED(0), FIXED(14));
            section(u, _("Recent"), NULL, 0, NULL);
            rec_grid(u, width, cols, nrecs < left * cols ? nrecs : left * cols);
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
    case R_URL: glyph_tile("globe", size); break;
    case R_WEB: glyph_tile("search", size); break;
    default: glyph_tile(res->type == R_COMMAND ? commands[res->index].glyph : "terminal", size);
    }
}

static const char *result_kind(const Result *r)
{
    switch (r->type) {
    case R_APP: return tr_c("kind", "App");
    case R_COMMAND: return tr_c("kind", "System");
    case R_FILE: return files[r->index].dir ? tr_c("kind", "Folder") : tr_c("kind", "File");
    case R_MATH: return _("Calculator");
    case R_URL: return _("Website");
    case R_WEB: return _("Search the web");
    default: return _("Command line");
    }
}

static bool name_twice(int i)
{
    for (int k = 0; k < nresults; k++)
        if (k != i && results[k].type == R_FILE && !strcmp(results[k].title, results[i].title)) return true;
    return false;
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
        if (i) {
            lay_label(FW_REGULAR, 13, T.text, res->title);
            if (res->type == R_FILE && name_twice(i)) { // say which folder each is in
                char where[1400];
                folder_of(files[res->index].path, where, sizeof where);
                lay_text(FW_REGULAR, 12, T.text2, base_name(where));
            }
        } else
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
    Action actions[MAX_ACTIONS];
    int n = result_actions(r, actions);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIXED(height) },
                               .padding = { 20, 20, 24, 12 }, .childAlignment.x = CENTER_X },
                   .clip = { .vertical = true },
                   .custom = lay_decor((Decor){ .radius = 8, .fill = T.card, .border = 1, .line = T.stroke }) }) {
        result_icon(r, 56);
        lay_space(FIXED(0), FIXED(14));
        lay_label_center(FW_SEMIBOLD, 18, T.text, r->title);
        lay_space(FIXED(0), FIXED(8));
        lay_label_center(FW_REGULAR, 12, T.text2, result_kind(r));
        lay_space(FIXED(0), FIXED(14));
        lay_line();
        if (r->type == R_FILE) {
            const File *f = &files[r->index];
            char where[1400], at[64], size[32];
            folder_of(f->path, where, sizeof where);
            when(f->mtime, at, sizeof at);
            format_size(f->size, size, sizeof size);
            lay_space(FIXED(0), FIXED(8));
            preview_row(_("Location"), where);
            preview_row(_("Modified"), at);
            if (!f->dir) preview_row(_("Size"), size);
            lay_space(FIXED(0), FIXED(8));
            lay_line();
        }
        lay_space(FIXED(0), FIXED(6));
        for (int i = 0; i < n; i++) {
            if (actions[i].id == A_JUMP) { // the app's recent files, under their own heading
                lay_space(FIXED(0), FIXED(6));
                lay_line();
                lay_space(FIXED(0), FIXED(8));
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 10, 10, 0, 4 } } }) {
                    lay_label(FW_SEMIBOLD, 12, T.text2, _("Recent"));
                }
            }
            Decor d = { .radius = 4, .hit = ID_ACTION, .arg = actions[i].id,
                        .fill = ui_hot(u, ID_ACTION, actions[i].id) ? T.card_hover : BLANK };
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(32) }, .padding = { 10, 10, 0, 0 }, .childGap = 12,
                                       .childAlignment.y = CENTER_Y },
                           .custom = lay_decor(d) }) {
                lay_glyph(actions[i].glyph, 15, T.text);
                lay_label(FW_REGULAR, 13, T.text, actions[i].label);
            }
        }
    }
}

static void result_list(Ui *u, float width, float height);

static void view_results(Ui *u, float width, float height)
{
    preview = width >= 560;
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(height) } }, .clip = { .vertical = true } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(48) }, .padding = { PAD, PAD, 0, 0 }, .childGap = 6,
                                   .childAlignment.y = CENTER_Y } }) {
            for (int i = 0; i < NTABS; i++) {
                bool on = tab == i;
                Decor d = { .radius = 15, .hit = ID_TAB, .arg = i, .border = 1, .line = on ? T.accent : T.stroke,
                            .fill = on ? T.accent : ui_hot(u, ID_TAB, i) ? T.card_hover : T.card };
                CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(30) }, .padding = { 14, 14, 9, 0 }, .childGap = 6 },
                               .custom = lay_decor(d) }) {
                    lay_text(FW_REGULAR, 12, on ? T.on_accent : T.text,
                             _(i == TAB_MORE && on ? more_names[more_kind] : tab_names[i]));
                    if (i == TAB_MORE) lay_glyph("chevron-down", 10, on ? T.on_accent : T.text2);
                }
            }
        }
        if (nresults) result_list(u, width, height);
        else {
            char text[1100];
            snprintf(text, sizeof text, _("No results for \"%s\""), query.text);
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
        CLAY(CLAY_ID("start-page"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(left), FIXED(height - 48) },
                                       .padding = { PAD - 14, preview ? 8 : PAD - 14, 4, 8 }, .childGap = 2 },
                           .clip = { .vertical = true, .childOffset = { 0, -roundf(page_scroll.pos) } } }) {
            float w = left - (PAD - 14) - (preview ? 8 : PAD - 14), y = 0;
            int grp = -1;
            for (int i = 0; i < nresults; i++) {
                float h = i == 0 ? 58 : 38;
                bool title = results[i].group != grp;
                if (title) {
                    grp = results[i].group;
                    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(28) }, .padding = { 14, 0, 0, 0 },
                                               .childAlignment.y = CENTER_Y } }) {
                        lay_label(FW_SEMIBOLD, 12, T.text,
                                  _(grp == G_FILES && tab == TAB_MORE ? more_names[more_kind] : group_names[grp]));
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

// Account on the left; the chosen folders and power on the right.
static void footer(Ui *u, float width)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(FOOTER_H) } },
                   .custom = lay_decor((Decor){ .paint = paint_footer }) }) {
        lay_line();
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, GROW }, .padding = { PAD + 20, PAD + 16, 0, 0 },
                                   .childGap = 4, .childAlignment.y = CENTER_Y } }) {
            float account = 40;
            if (cfg.start_hide_account) lay_icon_button(40, 40, ID_USER, 0, "user", 16, true);
            else {
                account = 8 + 32 + 12 + gfx_text_w(FW_REGULAR, 12, user_name()) + 12;
                CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(40) }, .padding = { 8, 12, 0, 0 }, .childGap = 12,
                                           .childAlignment.y = CENTER_Y },
                               .custom = lay_decor((Decor){ .radius = 4, .hit = ID_USER,
                                                            .fill = ui_hot(u, ID_USER, 0) ? T.card_hover : BLANK }) }) {
                    CLAY_AUTO_ID({ .layout.sizing = { FIXED(32), FIXED(32) },
                                   .custom = lay_decor((Decor){ .paint = paint_avatar }) }) {}
                    lay_text(FW_REGULAR, 12, T.text, user_name());
                }
            }
            lay_space(GROW, FIXED(0));
            int fit = (int)((width - 2 * PAD - 36 - account - 52) / 44), count = 0;
            for (int i = 0; i < NPLACES && count < fit; i++)
                if (config_has_place(start_places[i].key)) {
                    lay_icon_button(40, 40, ID_PLACE, i, start_places[i].glyph, 16, true);
                    count++;
                }
            lay_icon_button(40, 40, ID_POWER, 0, "power", 16, true);
        }
    }
}

// The name of a button, or of an icon whose label is cut off, above it.
static void tooltip(Ui *u, float W, float H)
{
    int id = u->hover_id, arg = u->hover_arg;
    const char *tip = NULL;
    if (drag.active) return;
    if (id == ID_PLACE && arg < NPLACES) tip = _(start_places[arg].label);
    else if (id == ID_POWER) tip = _("Power");
    else if (id == ID_PHONE) tip = _("Mobile device");
    else if (id == ID_USER && cfg.start_hide_account) tip = _("Account");
    const Hit *h = ui_hit_of(u, id, arg);
    if (!h) return;
    if (id == ID_PIN && arg < nshown) tip = pins_name(&pins[shown[arg]].item);
    else if (id == ID_KID && group >= 0 && arg < pins[group].nkids) tip = pins_name(&pins[group].kids[arg]);
    else if (id == ID_ALLAPP || id == ID_MOST || id == ID_FOLDERAPP) {
        if (arg < apps_count()) tip = apps_get(arg)->name;
    }
    bool named = id == ID_PIN || id == ID_KID || id == ID_ALLAPP || id == ID_MOST || id == ID_FOLDERAPP;
    if (!tip || (named && (h->full.height > 0 ? h->full.height : h->r.height) < CELL_H - 4)) return; // list rows
    if (named && !cut_off(tip, h->r.width - 8)) return;
    float w = fminf(ceilf(gfx_text_w(FW_REGULAR, 12, tip)) + 22, W - 16); // room, or it is cut
    float x = fmaxf(8, fminf(W - w - 8, roundf(h->r.x + h->r.width / 2 - w / 2)));
    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(w), FIXED(28) }, .padding = { 10, 10, 0, 0 },
                               .childAlignment = { CENTER_X, CENTER_Y } },
                   .floating = AT(x, h->r.y - 34),
                   .custom = lay_decor((Decor){ .radius = 4, .shadow = 8, .shadow_dy = 3, .glass = 1,
                                                .shadow_color = gfx_fade(T.shadow, 0.7f) }) }) {
        lay_label_center(FW_REGULAR, 12, T.text, tip);
    }
    lay_end();
}

/* ---------------------------------------------------------------- phone */

static void paint_wrap(Rectangle r, const void *data)
{
    gfx_text_wrap(FW_REGULAR, 12, r.x, r.y, r.width, 3, T.text2, data);
}

static void wrapped(const char *text, float width)
{
    int lines = gfx_text_wrap(FW_REGULAR, 12, 0, 0, width, 3, BLANK, text);
    lay_paint(FIXED(width), FIXED(lines * 16 + 2), paint_wrap, text, strlen(text) + 1);
}

static void phone_action(Ui *u, int id, const char *glyph, const char *label)
{
    Decor d = { .radius = 4, .hit = ID_PHONEACT, .arg = id,
                .fill = ui_hot(u, ID_PHONEACT, id) ? T.card_hover : BLANK };
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(34) }, .padding = { 10, 10, 0, 0 }, .childGap = 12,
                               .childAlignment.y = CENTER_Y },
                   .custom = lay_decor(d) }) {
        lay_glyph(glyph, 15, T.text);
        lay_label(FW_REGULAR, 13, T.text, label);
    }
}

// The linked phone, as Phone Link shows it beside Start.
static void phone_panel(Ui *u, float x, float y, float ph)
{
    float inner = PHONE_W - 32;
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(PHONE_W), FIXED(ph) },
                               .padding = { 16, 16, 20, 12 }, .childGap = 4 },
                   .floating = AT(x, y), .clip = { .vertical = true }, .custom = lay_decor(panel_decor(8)) }) {
        const char *name = phone.id[0] ? phone.name : _("Mobile device");
        char status[160] = "";
        if (!phone.known) str_copy(status, sizeof status, _("Looking for your phone…"));
        else if (phone.id[0] && !phone.reachable) str_copy(status, sizeof status, _("Not reachable"));
        else if (phone.id[0] && phone.battery < 0) str_copy(status, sizeof status, _("Connected"));
        else if (phone.id[0])
            snprintf(status, sizeof status, phone.charging ? _("Connected · %d%%, charging") : _("Connected · %d%%"),
                     phone.battery);
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .childGap = 12, .childAlignment.y = CENTER_Y } }) {
            glyph_tile("phone", 40);
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .childGap = 6 } }) {
                lay_label(FW_SEMIBOLD, 14, T.text, name);
                if (status[0]) lay_label(FW_REGULAR, 12, T.text2, status);
            }
        }
        lay_space(FIXED(0), FIXED(8));
        if (phone.known && !phone.id[0]) {
            wrapped(_("No phone is paired yet. Install KDE Connect on your phone and pair it with this PC."), inner);
            lay_space(FIXED(0), FIXED(6));
        }
        if (phone.known && phone.reachable) {
            phone_action(u, PHONE_RING, "bell", _("Ring phone"));
            phone_action(u, PHONE_MESSAGES, "message", _("Messages"));
            phone_action(u, PHONE_CLIPBOARD, "send", _("Send clipboard"));
        }
        phone_action(u, PHONE_APP, "external", _("Open KDE Connect"));
        if (phone.nnotes) {
            lay_space(FIXED(0), FIXED(10));
            CLAY_AUTO_ID({ .layout = { .padding = { 2, 0, 0, 4 } } }) {
                lay_text(FW_SEMIBOLD, 13, T.text, _("Notifications"));
            }
        }
        for (int i = 0; i < phone.nnotes; i++) {
            const PhoneNote *n = &phone.notes[i];
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(inner), FIT }, .padding = { 10, 10, 8, 8 },
                                       .childGap = 5 },
                           .custom = lay_decor((Decor){ .radius = 6, .fill = T.card, .border = 1, .line = T.stroke }) }) {
                lay_label(FW_REGULAR, 11.5f, T.text2, n->app);
                if (n->title[0]) lay_label(FW_SEMIBOLD, 13, T.text, n->title);
                if (n->text[0]) wrapped(n->text, inner - 20);
            }
            lay_space(FIXED(0), FIXED(2));
        }
    }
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

// A category opened from its card, or a pinned folder.
static void folder_overlay(Ui *u, float x, float y, float pw, float ph)
{
    const Pin *p = group >= 0 ? &pins[group] : NULL;
    int kids[MAX_KIDS], n = 0;
    if (p)
        for (int i = 0; i < p->nkids; i++)
            if (pins_shown(&p->kids[i])) kids[n++] = i;
    if (!p) n = cat_n[category];
    int cols = pw >= 500 ? 5 : pw >= 380 ? 4 : 3;
    if (p) cols = n < 3 ? 3 : n < cols ? n : 4;
    int rows = (n + cols - 1) / cols;
    float cw = 88, w = cols * cw + 32, grid_h = fminf(rows * CELL_H, ph - 140);
    CLAY_AUTO_ID(scrim(x, y, pw, ph)) {
        CLAY(CLAY_ID("start-card"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(w), FIT },
                                                  .padding = CLAY_PADDING_ALL(16), .childGap = 12 },
                                      .custom = lay_decor(card_decor()) }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(32) }, .childAlignment.y = CENTER_Y } }) {
                if (p && naming) {
                    LayField f = { .field = &name_field, .focused = true, .size = 15, .pad = 10 };
                    lay_field(w - 32, 32, ID_NAME, f);
                } else {
                    const char *title = p ? _(p->item.value) : _(cat_names[category]);
                    Decor d = { .radius = 4, .hit = p ? ID_NAME : 0,
                                .fill = p && ui_hot(u, ID_NAME, 0) ? T.card_hover : BLANK };
                    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(30) }, .padding = { 8, 8, 0, 0 },
                                               .childAlignment.y = CENTER_Y },
                                   .custom = lay_decor(d) }) {
                        lay_label(FW_SEMIBOLD, 16, T.text, title);
                    }
                }
            }
            CLAY(CLAY_ID("start-folder"),
                 { .layout = { .layoutDirection = TTB, .sizing = { FIXED(cols * cw), FIXED(grid_h) } },
                   .clip = { .vertical = true, .childOffset = { 0, -roundf(over_scroll.pos) } } }) {
                int order[MAX_KIDS + 1], shown_n = 0;
                if (p && drag.active && drag.kind == D_KID) {
                    for (int i = 0; i < n; i++) {
                        if (kids[i] == drag.from) continue;
                        if (shown_n == drag.gap) order[shown_n++] = -1;
                        order[shown_n++] = kids[i];
                    }
                    if (drag.gap >= shown_n) order[shown_n++] = -1;
                } else
                    for (int i = 0; i < n; i++) order[shown_n++] = p ? kids[i] : cat_apps[category][i];
                for (int first = 0; first < n; first += cols)
                    CLAY_AUTO_ID({ 0 }) {
                        for (int i = first; i < n && i < first + cols; i++) {
                            if (!p) app_cell(u, ID_FOLDERAPP, order[i], apps_get(order[i]), cw);
                            else if (order[i] < 0) lay_space(FIXED(cw), FIXED(CELL_H));
                            else grid_cell(u, ID_KID, order[i], &p->kids[order[i]], NULL, NULL, cw, false);
                        }
                    }
            }
        }
    }
    over_max = fmaxf(0, rows * CELL_H - grid_h);
}

// Jump to a letter: opened from a header in the grid and list views.
static void index_overlay(Ui *u, float x, float y, float pw, float ph)
{
    int letters[64], n = 0;
    bool has[0x500] = { false };
    for (int i = 0; i < apps_count(); i++)
        if (listed(apps_get(i))) has[match_letter(apps_get(i)->name)] = true;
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
    bool active = !popup_focus(NULL, NULL) && !naming;
    gfx_box(r, r.height / 2, T.field, 1, T.stroke);
    if (active) gfx_rect((Rectangle){ r.x + 16, r.y + r.height - 2, r.width - 32, 2 }, 1, T.accent);
    gfx_glyph("search", r.x + 15, r.y + (r.height - 16) / 2, 16, T.text2);
    float tx = r.x + 42, ty = r.y + (r.height - 14) / 2, maxw = r.width - 58;
    gfx_push_clip((Rectangle){ tx - 1, r.y, maxw + 2, r.height });
    char shown[1600];
    int cursor = query.cursor, from = 0, to = 0;
    const char *text = active ? tf_composed(&query, shown, sizeof shown, &cursor, &from, &to) : query.text;
    float caret = tx;
    if (!text[0]) {
        gfx_text(FW_REGULAR, 14, tx + 3, ty, T.text3, _("Search for apps, settings and documents"));
        if (active) gfx_fill((Rectangle){ tx, ty, 1, 15 }, T.text);
    } else {
        char before[1600];
        snprintf(before, sizeof before, "%.*s", cursor, text);
        float cw = gfx_text_w(FW_REGULAR, 14, before), off = cw > maxw - 2 ? cw - maxw + 2 : 0;
        if (query.select_all && text == query.text)
            gfx_fill((Rectangle){ tx - off, ty - 2, gfx_text_w(FW_REGULAR, 14, query.text), 18 }, T.accent_soft);
        gfx_text(FW_REGULAR, 14, tx - off, ty, T.text, text);
        tf_underline(tx - off, ty, 14, text, from, to);
        caret = tx - off + cw;
        if (active) gfx_fill((Rectangle){ caret, ty, 1.2f, 15 }, T.text);
    }
    if (active) ime_field(caret, ty, 15);
    gfx_pop_clip();
}

// The page's scrollbar: a thin thumb that widens under the pointer and drags.
static void thumb(Rectangle view, float *y, float *h)
{
    float content = view.height + scroll_max;
    *h = fmaxf(30, view.height * view.height / content);
    *y = view.y + (view.height - *h) * (scroll_max ? page_scroll.pos / scroll_max : 0);
}

static void scrollbar(Ui *u)
{
    if (scroll_max < 1) return;
    Rectangle v = lay_rect(CLAY_ID("start-page"));
    float y, h;
    thumb(v, &y, &h);
    bool hot = ui_hot(u, ID_SCROLLBAR, 0) || drag.kind == D_BAR;
    gfx_rect((Rectangle){ v.x + v.width - (hot ? 8 : 5), y, hot ? 6 : 3, h }, hot ? 3 : 1.5f, T.stroke_strong);
    ui_hit(u, (Rectangle){ v.x + v.width - 12, v.y, 12, v.height }, ID_SCROLLBAR, 0);
}

static void drag_over(float x, float y);

// Scrolls while something is dragged near the top or bottom of the page.
static bool drag_scroll(void)
{
    if (!drag.active || (drag.kind != D_PIN && drag.kind != D_NEW) || page != PAGE_HOME) return false;
    Rectangle v = lay_rect(CLAY_ID("start-page"));
    if (drag.x < v.x || drag.x > v.x + v.width) return false;
    float dir = drag.y > v.y - 56 && drag.y < v.y + 24 ? -1 : drag.y > v.y + v.height - 32 && drag.y < v.y + v.height ? 1 : 0;
    if (!dir) {
        drag.scrolled = 0;
        return false;
    }
    double now = now_s(); // the same speed at any refresh rate
    float dt = drag.scrolled ? fminf((float)(now - drag.scrolled), 0.05f) : 1 / 60.f;
    drag.scrolled = now;
    float to = fmaxf(0, fminf(page_scroll.pos + dir * 720 * dt, scroll_max));
    if (to == page_scroll.pos) return false;
    scroll_jump(&page_scroll, to);
    drag_over(drag.x, drag.y);
    return true;
}

static void draw_start(Win *w, Ui *u, float t)
{
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    surface_h = H;
    large = !strcmp(cfg.start_size, "large") ||
            (strcmp(cfg.start_size, "small") && screen_width >= 1440 && screen_height >= 900);
    float pw = fminf(search_mode ? 460 : (large ? 850 : 660), W - 16),
          ph = fminf(search_mode ? 420 : 840, H - 24);
    bool typed = query.text[0] != 0, home = !typed && !search_mode;
    bool linked = !search_mode && phone_here && cfg.start_phone, side = linked && phone_open && home;
    float sw = side ? PHONE_W + 8 : 0;
    if (side && pw + sw > W - 16) pw = fmaxf(420, W - 16 - sw);
    float x = cfg.center_taskbar ? roundf((W - pw - sw) / 2) : 8;
    float y = H - TASKBAR_ZONE - ph - 8 + (1 - t) * 40;
    float body_h = ph - 77 - (home ? FOOTER_H : 0);
    panel = (Rectangle){ x, y, pw + sw, ph };

    bool moving = scroll_step(&page_scroll, scroll_max);
    moving |= scroll_step(&over_scroll, over_max);
    if (home) moving |= drag_scroll();

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) } },
                   .floating = AT(x, y), .custom = lay_decor(panel_decor(8)) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(76) }, .padding = { PAD, PAD, 24, 16 }, .childGap = 8 } }) {
            Decor box = { .hit = ID_QUERY, .text = true, .paint = paint_search };
            CLAY_AUTO_ID({ .layout.sizing = { GROW, FIXED(36) }, .custom = lay_decor(box) }) {}
            if (linked) {
                Decor d = { .radius = 18, .border = 1, .line = T.stroke, .hit = ID_PHONE,
                            .fill = phone_open ? T.accent_soft : ui_hot(u, ID_PHONE, 0) ? T.card_hover : T.field };
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(36), FIXED(36) }, .childAlignment = { CENTER_X, CENTER_Y } },
                               .custom = lay_decor(d) }) {
                    lay_glyph("phone", 16, T.text);
                }
            }
        }
        lay_line();
        if (typed) view_results(u, pw, body_h);
        else if (search_mode) view_top(u, pw, body_h);
        else if (page == PAGE_MORE) view_more(u, pw, body_h);
        else view_home(u, pw, body_h);
        if (home) footer(u, pw);
    }
    if (side) phone_panel(u, x + pw + 8, y, ph);
    if (group >= npins || (group >= 0 && pins[group].item.kind != 'f')) group = -1;
    if ((category >= 0 || group >= 0) && home) folder_overlay(u, x, y, pw, ph);
    if (index_open && home) index_overlay(u, x, y, pw, ph);
    if (drag.active && (drag.kind == D_PIN || drag.kind == D_NEW || drag.kind == D_KID))
        CLAY_AUTO_ID({ .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .offset = { drag.x - 16, drag.y - 20 },
                                     .zIndex = 10 } }) {
            const Pin *p = NULL;
            if (drag.kind == D_PIN && drag.from < nshown) p = &pins[shown[drag.from]];
            item_icon(&drag.item, p, 32);
        }
    lay_end();

    bool overlay = (category >= 0 || group >= 0 || index_open) && home;
    if (overlay) { // the keyboard stays in the overlay
        int at = -1;
        for (int i = 0; i < u->nhit; i++)
            if (u->hits[i].id == ID_SCRIM) at = i;
        for (int i = 0; i < at; i++)
            if (u->hits[i].id >= 100) u->hits[i].id = ID_UNDER;
    }
    {
        Clay_ScrollContainerData list = Clay_GetScrollContainerData(CLAY_ID("start-page"));
        if (list.found) {
            scroll_max = fmaxf(0, list.contentDimensions.height - list.scrollContainerDimensions.height);
            if (page_scroll.pos > scroll_max) scroll_jump(&page_scroll, scroll_max), moving = true;
            if (!overlay && (home || search_mode || typed)) scrollbar(u);
        }
    }
    if (home) tooltip(u, W, H);
    static float drawn_at;
    if (drawn_at != page_scroll.pos + over_scroll.pos && !drag.active) { // the page moved under a still pointer
        drawn_at = page_scroll.pos + over_scroll.pos;
        const Hit *h = ui_find(u, u->mx, u->my);
        int id = h ? h->id : 0, arg = h ? h->arg : 0;
        if (id != u->hover_id || arg != u->hover_arg) u->hover_id = id, u->hover_arg = arg, moving = true;
    }
    popup_fit_rect((Rectangle){ x - 20, y - 24, pw + sw + 40, ph + 48 });
    if (moving) win_redraw(w);
}

/* ---------------------------------------------------------------- input */

static void open_start(void)
{
    static double scanned;
    if (now_s() - scanned > 20 || !apps_count()) {
        apps_scan();
        scanned = now_s();
    }
    apps_hidden_load();
    update_known();
    scan_files();
    picks_load();
    pins_load();
    refresh_shown();
    apps_uses_load();
    nopened = recent_files(opened, MAX_RECENT);
    build_recs();
    build_categories();
    jumps_for[0] = 0;
    tf_set(&query, "");
    selected = nresults = 0;
    page = PAGE_HOME;
    tab = 0;
    category = group = -1;
    index_open = naming = false;
    scroll_jump(&page_scroll, 0);
    scroll_jump(&over_scroll, 0);
    memset(&drag, 0, sizeof drag);
    phone_here = cfg.start_phone && phone_available();
    if (phone_here) phone_refresh();
}

void start_tick(void)
{
    if (phone_here && phone_open) phone_tick();
}

double start_deadline(void)
{
    return phone_here && phone_open ? phone_deadline() : 0;
}

static void click_start(Ui *u, const Hit *h, const Event *e)
{
    if (drag.active) return; // the release drops it instead
    bool keyboard = popup_focus(NULL, NULL);
    if (naming && h->id != ID_NAME) commit_name();
    switch (h->id) {
    case ID_PIN:
        if (h->arg >= nshown) break;
        if (pins[shown[h->arg]].item.kind == 'f') open_group(shown[h->arg], keyboard);
        else open_item(&pins[shown[h->arg]].item);
        break;
    case ID_KID:
        if (group >= 0 && h->arg < pins[group].nkids) open_item(&pins[group].kids[h->arg]);
        break;
    case ID_NAME:
        if (!naming) start_naming();
        break;
    case ID_HISTORY:
        if (h->arg >= 0 && h->arg < npicks) {
            tf_set(&query, picks[h->arg].query);
            category = group = -1;
            index_open = false;
            popup_focus_hide();
            search();
        }
        break;
    case ID_TOP:
    case ID_ALLAPP:
    case ID_MOST:
    case ID_FOLDERAPP:
    case ID_CATICON: launch(apps_get(h->arg)); break;
    case ID_SHOWALL:
        cfg.start_pins_all = !cfg.start_pins_all;
        config_save();
        break;
    case ID_MORE:
        page = PAGE_MORE;
        scroll_jump(&page_scroll, 0);
        if (keyboard) popup_focus_set(ID_BACK, 0);
        break;
    case ID_BACK:
        page = PAGE_HOME;
        scroll_jump(&page_scroll, 0);
        if (keyboard) popup_focus_set(ID_MORE, 0);
        break;
    case ID_RECENT: open_rec(h->arg); break;
    case ID_VIEW: {
        bool grid = !strcmp(cfg.start_view, "grid"), list = !strcmp(cfg.start_view, "list");
        MenuItem m[] = {
            { _("Category"), !grid && !list ? "check" : NULL, NULL, A_CATEGORY },
            { _("Grid"), grid ? "check" : NULL, NULL, A_GRID },
            { _("List"), list ? "check" : NULL, NULL, A_LIST },
        };
        show_menu(h->r.x + h->r.width - 190, h->r.y + h->r.height + 4, m, 3);
        break;
    }
    case ID_CAT:
        category = h->arg;
        scroll_jump(&over_scroll, 0);
        if (keyboard && cat_n[category]) popup_focus_set(ID_FOLDERAPP, cat_apps[category][0]);
        break;
    case ID_SCRIM: close_overlay(); break;
    case ID_LETTER:
        index_open = true;
        if (keyboard) popup_focus_set(ID_JUMP, h->arg);
        break;
    case ID_JUMP: {
        index_open = false;
        Clay_ElementData at = Clay_GetElementData(CLAY_IDI("start-letter", h->arg));
        if (at.found)
            scroll_to(&page_scroll, page_scroll.pos + at.boundingBox.y - lay_rect(CLAY_ID("start-page")).y - 4,
                      scroll_max);
        if (keyboard) popup_focus_set(ID_LETTER, h->arg);
        break;
    }
    case ID_RESULT: activate_result(h->arg); break;
    case ID_TAB:
        if (h->arg == TAB_MORE) {
            MenuItem m[NMORE];
            for (int i = 0; i < NMORE; i++)
                m[i] = (MenuItem){ _(more_names[i]), tab == TAB_MORE && more_kind == i ? "check" : NULL, NULL,
                                   A_MORE_KIND + i };
            show_menu(h->r.x, h->r.y + h->r.height + 4, m, NMORE);
            break;
        }
        tab = h->arg;
        search();
        break;
    case ID_ACTION:
        if (selected >= nresults) break;
        if (h->arg == A_OPEN) {
            activate_result(selected);
            break;
        }
        target.pin = target.kid = -1;
        if (!result_item(&results[selected], &target.item)) break;
        if (h->arg == A_ADMIN || h->arg >= A_JUMP) learn(&results[selected]);
        menu_x = e->x;
        menu_y = e->y;
        act(h->arg);
        break;
    case ID_USER: {
        MenuItem m[4];
        int n = 0;
        m[n++] = (MenuItem){ _("Change account settings"), "gear", NULL, A_ACCOUNT };
        m[n++] = (MenuItem){ _("Lock"), "lock", NULL, A_LOCK, .disabled = !shell_power_available("lock") };
        m[n++] = (MenuItem){ _("Sign out"), "logout", NULL, A_SIGNOUT, .disabled = !shell_power_available("signout") };
        if (shell_power_available("switch")) m[n++] = (MenuItem){ _("Switch user"), "user", NULL, A_SWITCH };
        menu_above(h->r, m, n);
        break;
    }
    case ID_PLACE: {
        if (h->arg >= NPLACES) break;
        const StartPlace *p = &start_places[h->arg];
        popup_close();
        if (!strcmp(p->key, "settings")) shell_launch("winlose-settings");
        else if (!strcmp(p->key, "network")) spawn("exec winlose-app settings system");
        else if (!strcmp(p->key, "files")) shell_launch("winlose-files");
        else open_path(p->dir ? user_dir(p->dir) : home_dir());
        break;
    }
    case ID_POWER: {
        MenuItem m[] = {
            { _("Lock"), "lock", NULL, A_LOCK, .disabled = !shell_power_available("lock") },
            { _("Sleep"), "sleep", NULL, A_SLEEP, .disabled = !shell_power_available("sleep") },
            { _("Shut down"), "power", NULL, A_SHUTDOWN, .disabled = !shell_power_available("shutdown") },
            { _("Restart"), "restart", NULL, A_RESTART, .disabled = !shell_power_available("restart") },
            { _("Restart shell"), "refresh", NULL, A_RESTART_SHELL },
        };
        menu_above(h->r, m, 5);
        break;
    }
    case ID_PHONE:
        phone_open = !phone_open;
        if (phone_open) phone_refresh();
        break;
    case ID_PHONEACT:
        phone_do(h->arg);
        popup_close();
        break;
    case ID_LINK: act(A_SETTINGS); break;
    default: break;
    }
}

static void context_start(Ui *u, const Hit *h, const Event *e)
{
    PinItem it;
    target.pin = target.kid = -1;
    switch (h->id) {
    case 0: popup_close(); break;
    case ID_SCRIM: close_overlay(); break;
    case ID_PIN:
        if (h->arg >= nshown) break;
        target.pin = shown[h->arg];
        it = pins[target.pin].item;
        item_menu(&it, AT_PIN, e->x, e->y);
        break;
    case ID_KID:
        if (group < 0 || h->arg >= pins[group].nkids) break;
        target.pin = group;
        target.kid = h->arg;
        it = pins[group].kids[h->arg];
        item_menu(&it, AT_KID, e->x, e->y);
        break;
    case ID_TOP:
    case ID_ALLAPP:
    case ID_MOST:
    case ID_FOLDERAPP:
    case ID_CATICON:
        it = app_item(apps_get(h->arg)->id);
        item_menu(&it, AT_APP, e->x, e->y);
        break;
    case ID_RECENT:
        if (h->arg >= nrecs) break;
        it = recs[h->arg].path ? file_item(recs[h->arg].path) : app_item(recs[h->arg].app);
        item_menu(&it, AT_RECENT, e->x, e->y);
        break;
    case ID_RESULT:
        if (h->arg >= nresults) break;
        selected = h->arg;
        if (result_item(&results[selected], &it)) item_menu(&it, AT_RESULT, e->x, e->y);
        break;
    default: { // anywhere else in Start
        if (search_mode || query.text[0]) break;
        MenuItem m[] = { { _("Start settings"), "gear", NULL, A_SETTINGS } };
        show_menu(e->x, e->y, m, 1);
        break;
    }
    }
}

static bool key_start(const Event *e)
{
    int focus_id = 0, focus_arg = 0;
    bool focused = popup_focus(&focus_id, &focus_arg);
    bool shift = e->mods & MOD_SHIFT;
    if (naming) {
        if (e->sym == XKB_KEY_Escape) naming = false;
        else if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter || e->sym == XKB_KEY_Tab) commit_name();
        else tf_key(&name_field, e);
        return true;
    }
    if (e->sym == XKB_KEY_F2) {
        if (group >= 0) start_naming();
        else if (focused && focus_id == ID_PIN && focus_arg < nshown && pins[shown[focus_arg]].item.kind == 'f') {
            open_group(shown[focus_arg], false);
            start_naming();
        }
        return true;
    }
    if (e->sym == XKB_KEY_Escape) {
        if (category >= 0 || group >= 0 || index_open) close_overlay();
        else if (query.text[0]) {
            tf_set(&query, "");
            nresults = 0;
            popup_focus_hide();
        } else if (page == PAGE_MORE) {
            page = PAGE_HOME;
            scroll_jump(&page_scroll, 0);
        } else
            return false;
        return true;
    }
    if (query.text[0] && (e->mods & MOD_CTRL) && (e->sym == XKB_KEY_Tab || e->sym == XKB_KEY_ISO_Left_Tab)) {
        int main_tab = tab == TAB_MORE ? TAB_ALL : tab;
        tab = (main_tab + (shift ? TAB_MORE - 1 : 1)) % TAB_MORE;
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
                Action actions[MAX_ACTIONS];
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
        float by = lay_rect(CLAY_ID("start-page")).height * 0.85f;
        scroll_to(&page_scroll, page_scroll.target + (e->sym == XKB_KEY_Page_Down ? by : -by), scroll_max);
        return true;
    }
    char before[1024];
    str_copy(before, sizeof before, query.text);
    bool used = tf_key(&query, e);
    if (used && strcmp(before, query.text)) {
        category = group = -1;
        index_open = false;
        popup_focus_hide();
        scroll_jump(&page_scroll, 0);
        search();
    }
    return used;
}

static void scroll_start(const Event *e)
{
    if (category >= 0 || group >= 0) {
        scroll_event(&over_scroll, e, over_max);
        return;
    }
    if (index_open) return;
    scroll_event(&page_scroll, e, scroll_max);
}

// Scrolls the page (or folder) so that the focused item shows.
static void reveal_start(const Hit *h)
{
    bool in_folder = h->id == ID_FOLDERAPP || h->id == ID_KID;
    if (!in_folder && h->id != ID_PIN && h->id != ID_SHOWALL && h->id != ID_MORE && h->id != ID_BACK &&
        h->id != ID_RECENT && h->id != ID_VIEW && h->id != ID_CAT && h->id != ID_LETTER && h->id != ID_ALLAPP &&
        h->id != ID_MOST && h->id != ID_LINK)
        return;
    if (search_mode || query.text[0]) return;
    Rectangle view = lay_rect(in_folder ? CLAY_ID("start-folder") : CLAY_ID("start-page"));
    Scroll *s = in_folder ? &over_scroll : &page_scroll;
    float max = in_folder ? over_max : scroll_max, to = s->target;
    Rectangle r = h->full.height > 0 ? h->full : h->r;
    r.y -= s->target - s->pos; // where it will be
    float margin = h->id == ID_CAT ? 40 : 8; // the label under a card
    if (r.y < view.y + 4) to -= view.y + 4 - r.y;
    else if (r.y + r.height > view.y + view.height - margin) to += r.y + r.height - (view.y + view.height - margin);
    if (h->id == ID_PIN && h->arg < pin_cols && !in_folder) to = 0;
    if (to != s->target) scroll_to(s, to, max);
}

/* ---- dragging ---- */

static bool in_rect(Rectangle r, float x, float y)
{
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

// Where a dragged pin would go: before or after its neighbours, or into one.
static void drag_over(float x, float y)
{
    drag.merge = -1;
    if (drag.kind == D_KID) {
        Rectangle card = lay_rect(CLAY_ID("start-card"));
        if (group >= 0 && in_rect(card, x, y)) {
            Rectangle g = lay_rect(CLAY_ID("start-folder"));
            int cols = (int)roundf(g.width / 88), n = pins[group].nkids;
            int col = (int)floorf((x - g.x) / 88), row = (int)floorf((y - g.y + over_scroll.pos) / CELL_H);
            int k = (row < 0 ? 0 : row) * cols + (col < 0 ? 0 : col >= cols ? cols - 1 : col);
            drag.gap = k >= n ? n - 1 : k;
            return;
        }
        // Out of the folder: it closes, and the pin goes to the grid.
        drag.kind = D_NEW;
        drag.out_of = group;
        drag.gap = -1;
        group = -1;
    }
    Rectangle g = lay_rect(CLAY_ID("start-pins"));
    bool over = cfg.start_show_pinned && page == PAGE_HOME && x >= g.x && x < g.x + g.width && y >= g.y - 48 &&
                y < g.y + g.height + CELL_H / 2;
    if (!over) {
        drag.gap = drag.kind == D_PIN ? drag.from : -1;
        return;
    }
    int col = (int)floorf((x - g.x - (PAD - 8)) / pin_cell), row = (int)floorf((y - g.y) / CELL_H);
    col = col < 0 ? 0 : col >= pin_cols ? pin_cols - 1 : col;
    row = row < 0 ? 0 : row;
    int k = row * pin_cols + col;
    int order[MAX_PINS + 1], n = pin_order(order);
    int end = drag.kind == D_PIN ? nshown - 1 : nshown;
    if (drag.gap < 0) {
        drag.gap = k > end ? end : k;
        return;
    }
    if (k >= n) {
        drag.gap = end;
        return;
    }
    if (order[k] < 0) return; // over the gap
    if (drag.item.kind == 'f') { // folders do not nest
        drag.gap = k;
        return;
    }
    float fx = (x - g.x - (PAD - 8)) / pin_cell - col, fy = (y - g.y) / CELL_H - row;
    if (fx > 0.22f && fx < 0.78f && fy > 0.08f && fy < 0.85f) { // over its middle: a folder
        if (!(drag.out_of >= 0 && shown[order[k]] == drag.out_of)) drag.merge = order[k];
        return;
    }
    bool same_row = drag.gap / pin_cols == k / pin_cols;
    if (!same_row || (k > drag.gap ? fx >= 0.78f : fx <= 0.22f)) drag.gap = k > end ? end : k;
}

static void drag_start(const Hit *h, const Event *e)
{
    if (e->type == EV_PRESS) {
        memset(&drag, 0, sizeof drag);
        drag.gap = drag.merge = drag.out_of = -1;
        scroll_jump(&page_scroll, page_scroll.pos); // a press stops coasting
        if (h->id == ID_SCROLLBAR) {
            float y, height;
            Rectangle v = lay_rect(CLAY_ID("start-page"));
            thumb(v, &y, &height);
            drag.kind = D_BAR;
            drag.active = true;
            drag.grab = (e->y >= y && e->y < y + height) ? (e->y - y) : height / 2;
            if (!(e->y >= y && e->y < y + height) && (v.height - height) > 0 && scroll_max > 0) {
                float to = (e->y - drag.grab - v.y) / (v.height - height) * scroll_max;
                scroll_jump(&page_scroll, fmaxf(0, fminf(to, scroll_max)));
            }
        } else if (search_mode || query.text[0] || naming) {
            return;
        } else if (h->id == ID_PIN && h->arg < nshown && page == PAGE_HOME) {
            drag.kind = D_PIN;
            drag.from = drag.gap = h->arg;
            drag.item = pins[shown[h->arg]].item;
        } else if (h->id == ID_KID && group >= 0 && h->arg < pins[group].nkids) {
            drag.kind = D_KID;
            drag.from = h->arg;
            drag.item = pins[group].kids[h->arg];
        } else if (h->id == ID_ALLAPP || h->id == ID_MOST || h->id == ID_CATICON || h->id == ID_FOLDERAPP) {
            drag.kind = D_NEW;
            drag.item = app_item(apps_get(h->arg)->id);
            int kid, at = pins_find('a', drag.item.value, &kid);
            if (at >= 0 && kid < 0) // already pinned: move that pin
                for (int s = 0; s < nshown; s++)
                    if (shown[s] == at) drag.kind = D_PIN, drag.from = drag.gap = s;
        }
        drag.x0 = drag.x = e->x;
        drag.y0 = drag.y = e->y;
        if (drag.kind != D_BAR) return;
    }
    if (!drag.kind) return;
    drag.x = e->x;
    drag.y = e->y;
    if (drag.kind == D_BAR) {
        Rectangle v = lay_rect(CLAY_ID("start-page"));
        float y, height;
        thumb(v, &y, &height);
        float denom = v.height - height;
        if (denom > 0 && scroll_max > 0) {
            float to = (e->y - drag.grab - v.y) / denom * scroll_max;
            scroll_jump(&page_scroll, fmaxf(0, fminf(to, scroll_max)));
        }
        return;
    }
    if (!drag.active && fabsf(e->x - drag.x0) + fabsf(e->y - drag.y0) > 8) {
        drag.active = true;
        category = -1; // an app dragged from a category goes to the grid
    }
    if (drag.active) drag_over(e->x, e->y);
}

// A shortcut on the desktop, for something dropped there.
static void shortcut(const PinItem *it)
{
    const char *desk = user_dir("DESKTOP");
    mkdir_p(desk);
    char path[1400];
    if (it->kind == 'p') {
        snprintf(path, sizeof path, "%s/%s", desk, base_name(it->value));
        if (symlink(it->value, path)) return;
    } else if (it->kind == 'a' || it->kind == 'u') {
        const App *a = it->kind == 'a' ? apps_find(it->value) : NULL;
        snprintf(path, sizeof path, "%s/%s.desktop", desk, a ? a->id : pins_name(it));
        if (file_exists(path)) return;
        FILE *out = fopen(path, "w");
        if (!out) return;
        FILE *in = a ? fopen(a->path, "r") : NULL;
        if (in) {
            char buf[4096];
            for (size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) fwrite(buf, 1, n, out);
            fclose(in);
        } else if (!a) {
            char q[2400];
            shell_quote(q, sizeof q, it->value);
            fprintf(out, "[Desktop Entry]\nType=Application\nName=%s\nIcon=web-browser\nExec=xdg-open ", pins_name(it));
            for (const char *s = q; *s; s++) fprintf(out, *s == '%' ? "%%%%" : "%c", *s);
            fprintf(out, "\n");
        }
        fclose(out);
        chmod(path, 0755);
    } else
        return;
    desktop_refresh();
}

static void drop(float x, float y)
{
    if (drag.kind == D_KID) {
        if (group >= 0) pins_move_kid(group, drag.from, drag.gap);
        pins_changed();
        return;
    }
    const App *a = drag.item.kind == 'a' ? apps_find(drag.item.value) : NULL;
    if (y >= surface_h && a) { // onto the taskbar, below this surface
        taskbar_pin(a, true);
        return;
    }
    if (!in_rect(panel, x, y)) {
        if (y < surface_h) shortcut(&drag.item);
        return;
    }
    if (drag.kind == D_PIN && drag.from < nshown) {
        int from = shown[drag.from];
        if (drag.merge >= 0 && drag.merge < nshown) pins_merge(from, shown[drag.merge]);
        else if (drag.gap >= 0 && drag.gap != drag.from) {
            int others[MAX_PINS], n = 0;
            for (int i = 0; i < nshown; i++)
                if (i != drag.from) others[n++] = shown[i];
            int to = drag.gap < n ? others[drag.gap] : others[n - 1] + 1;
            pins_move(from, to > from ? to - 1 : to);
        } else
            return;
    } else if (drag.kind == D_NEW) {
        if (drag.merge >= 0 && drag.merge < nshown) {
            int onto = shown[drag.merge];
            pins_put_in(&drag.item, onto);
            if (drag.out_of >= 0) pins_remove(drag.out_of, drag.from);
        } else if (drag.gap >= 0) {
            int to = drag.gap < nshown ? shown[drag.gap] : npins;
            if (drag.out_of >= 0) pins_take_out(drag.out_of, drag.from, to);
            else if (pins_find(drag.item.kind, drag.item.value, NULL) < 0) pins_insert(&drag.item, to);
        } else
            return;
    } else
        return;
    pins_changed();
}

static void release_start(Ui *u, const Event *e)
{
    if (drag.active && drag.kind != D_BAR && e->button == MOUSE_BTN_LEFT) drop(e->x, e->y);
    memset(&drag, 0, sizeof drag);
}

// Tab treats the letter headers and their apps as one group; the footer, the
// phone and its button sit outside the page.
static int group_start(int id)
{
    switch (id) {
    case ID_USER: return -1;
    case ID_PLACE: return -2;
    case ID_POWER: return -3;
    case ID_PHONE: return -4;
    case ID_PHONEACT: return -5;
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
    .first_focus = ID_PIN,
};
