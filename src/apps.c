// Index of freedesktop .desktop entries. Their icons are found by icons.c.
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "apps.h"
#include "config.h"
#include "i18n.h"
#include "match.h"
#include "icons.h"
#include "util.h"
#include "wl.h"

#define HALF_LIFE (14 * 86400.0) // a launch counts half as much two weeks later

static App *apps;
static int napps, cap;

static void data_dirs(void (*fn)(const char *dir, void *ud), void *ud)
{
    fn(xdg_data_home(), ud);
    const char *dirs = getenv("XDG_DATA_DIRS");
    if (!dirs || !*dirs) dirs = "/usr/local/share:/usr/share";
    while (*dirs) {
        const char *e = strchrnul(dirs, ':');
        char d[512];
        snprintf(d, sizeof d, "%.*s", (int)(e - dirs), dirs);
        if (d[0]) fn(d, ud);
        dirs = *e ? e + 1 : e;
    }
}

/* ---------------------------------------------------------------- parsing */

static bool in_list(const char *list, const char *item)
{
    size_t l = strlen(item);
    while (list && *list) {
        const char *e = strchrnul(list, ';');
        if ((size_t)(e - list) == l && !strncasecmp(list, item, l)) return true;
        list = *e ? e + 1 : e;
    }
    return false;
}

// The language of messages, from "ru_RU.UTF-8@variant".
typedef struct {
    char lang[16], country[16], variant[32];
} Locale;

static Locale locale;
static char layout_langs[64]; // the keyboard's languages, also searched in

static Locale parse_locale(const char *v)
{
    Locale l = { 0 };
    snprintf(l.lang, sizeof l.lang, "%.*s", (int)strcspn(v, "_.@"), v);
    const char *u = strchr(v, '_'), *at = strchr(v, '@');
    if (u && (!at || u < at)) snprintf(l.country, sizeof l.country, "%.*s", (int)strcspn(u + 1, ".@"), u + 1);
    if (at) str_copy(l.variant, sizeof l.variant, at + 1);
    return l;
}

static void read_languages(void)
{
    // Names in the UI language if it is one, or was chosen in Settings; else
    // the locale's.
    const char *v = i18n_language();
    if (!strcmp(v, "en") && (!cfg.language[0] || !strcmp(cfg.language, "auto"))) {
        v = getenv("LC_ALL");
        if (!v || !*v) v = getenv("LC_MESSAGES");
        if (!v || !*v) v = getenv("LANG");
    }
    locale = parse_locale(v ? v : "C");
    wl_layout_languages(layout_langs, sizeof layout_langs);
}

// How well a key's [tag] suits the locale: up to 4, or 0 if not at all.
static int locale_rank(const char *tag)
{
    Locale t = parse_locale(tag);
    if (strcmp(t.lang, locale.lang) || (t.country[0] && strcmp(t.country, locale.country)) ||
        (t.variant[0] && strcmp(t.variant, locale.variant)))
        return 0;
    return 1 + (t.country[0] ? 2 : 0) + (t.variant[0] ? 1 : 0);
}

// Whether names in the tag's language are searched too.
static bool searched_in(const char *tag)
{
    Locale t = parse_locale(tag);
    if (!strcmp(t.lang, "en")) return false; // the untagged names are English
    if (!strcmp(t.lang, locale.lang)) return true;
    for (const char *p = layout_langs; *p;) {
        size_t n = strcspn(p, ",");
        if (strlen(t.lang) == n && !strncmp(p, t.lang, n)) return true;
        p += n + (p[n] == ',');
    }
    return false;
}

// The escapes of a string value: \s \n \t \r and \\; others are kept.
static void unescape(const char *in, char *out, size_t n)
{
    size_t j = 0;
    for (; *in && j + 2 < n; in++) {
        if (*in != '\\' || !in[1]) {
            out[j++] = *in;
            continue;
        }
        char c = *++in;
        if (c == 's') out[j++] = ' ';
        else if (c == 'n') out[j++] = '\n';
        else if (c == 't') out[j++] = '\t';
        else if (c == 'r') out[j++] = '\r';
        else if (c == '\\') out[j++] = '\\';
        else out[j++] = '\\', out[j++] = c;
    }
    out[j] = 0;
}

static void add_part(char *list, size_t n, const char *part)
{
    if (!part[0] || strstr(list, part)) return;
    size_t len = strlen(list);
    snprintf(list + len, n - len, "%s%s", len ? ";" : "", part);
}

// The program an Exec= line runs, such as "soffice", if it says more than the
// app's name: not "env", a shell or a launcher.
static void program_of(const char *exec, char *out, size_t n)
{
    out[0] = 0;
    for (const char *p = exec; *p;) {
        while (*p == ' ') p++;
        const char *word = p, *end = p + strcspn(p, " ");
        p = end;
        if (*word == '"') word++, end = word + strcspn(word, "\"");
        if (*word == '-' || memchr(word, '=', end - word)) continue; // env's VAR=value
        const char *base = end;
        while (base > word && base[-1] != '/') base--;
        snprintf(out, n, "%.*s", (int)(end - base), base);
        static const char *const skip[] = { "env", "sh", "bash", "flatpak", "snap", "gtk-launch", "xdg-open",
                                            "winlose-app" };
        for (size_t i = 0; i < sizeof skip / sizeof *skip; i++)
            if (!strcmp(out, skip[i])) {
                if (!strcmp(out, "env")) break; // its argument is the program
                out[0] = 0;
                return;
            }
        if (strcmp(out, "env")) return;
    }
    out[0] = 0;
}

// Reads the [Desktop Entry] of one file; false unless it is an application.
static bool read_entry(const char *path, const char *id, App *out)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    App a = { 0 };
    str_copy(a.id, sizeof a.id, id);
    str_copy(a.path, sizeof a.path, path);
    char line[2048], v[2048], type[32] = "", tryexec[256] = "", only[256] = "", notin[256] = "", plain[128] = "";
    bool in_entry = false, hidden = false;
    int rank = -1; // of the name taken so far
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') {
            in_entry = !strcmp(line, "[Desktop Entry]");
            continue;
        }
        if (!in_entry) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *tag = strchr(k, '[');
        if (tag) {
            *tag++ = 0;
            tag[strcspn(tag, "]")] = 0;
        }
        unescape(eq + 1, v, sizeof v);
        if (!strcmp(k, "Name")) {
            int r = tag ? locale_rank(tag) : 0;
            if (!tag) str_copy(plain, sizeof plain, v);
            if ((!tag || r) && r > rank) rank = r, str_copy(a.name, sizeof a.name, v);
            if (tag && searched_in(tag)) add_part(a.names, sizeof a.names, v);
        } else if (!strcmp(k, "GenericName") || !strcmp(k, "Keywords")) {
            if (!tag || locale_rank(tag) || searched_in(tag)) add_part(a.keywords, sizeof a.keywords, v);
        } else if (tag) continue;
        else if (!strcmp(k, "Exec")) str_copy(a.exec, sizeof a.exec, v);
        else if (!strcmp(k, "Icon")) str_copy(a.icon, sizeof a.icon, v);
        else if (!strcmp(k, "Path")) str_copy(a.cwd, sizeof a.cwd, v);
        else if (!strcmp(k, "Type")) str_copy(type, sizeof type, v);
        else if (!strcmp(k, "TryExec")) str_copy(tryexec, sizeof tryexec, v);
        else if (!strcmp(k, "StartupWMClass")) str_copy(a.wmclass, sizeof a.wmclass, v);
        else if (!strcmp(k, "Terminal")) a.terminal = !strcmp(v, "true");
        else if (!strcmp(k, "NoDisplay")) a.nodisplay = !strcmp(v, "true");
        else if (!strcmp(k, "Hidden")) hidden = !strcmp(v, "true");
        else if (!strcmp(k, "OnlyShowIn")) str_copy(only, sizeof only, v);
        else if (!strcmp(k, "NotShowIn")) str_copy(notin, sizeof notin, v);
        else if (!strcmp(k, "Categories")) str_copy(a.categories, sizeof a.categories, v);
        else if (!strcmp(k, "MimeType")) add_part(a.mimetypes, sizeof a.mimetypes, v);
    }
    fclose(f);
    if (only[0] && !in_list(only, "Winlose13") && !in_list(only, "wlroots")) a.nodisplay = true;
    if (in_list(notin, "Winlose13")) a.nodisplay = true;
    if (hidden) {
        a.nodisplay = true;
        a.exec[0] = 0;
    }
    if (strcmp(type, "Application") || !a.name[0]) return false;
    if (tryexec[0] && !have_cmd(tryexec)) return false;
    if (strcmp(plain, a.name)) add_part(a.names, sizeof a.names, plain);
    char program[128];
    program_of(a.exec, program, sizeof program);
    add_part(a.keywords, sizeof a.keywords, program);
    *out = a;
    return true;
}

static void parse_file(const char *path, const char *id)
{
    if (apps_find(id)) return; // earlier directories take precedence
    if (napps == cap) {
        cap = cap ? cap * 2 : 128;
        apps = realloc(apps, cap * sizeof *apps);
    }
    if (read_entry(path, id, &apps[napps])) napps++;
}

bool apps_read(const char *path, App *out)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    char id[128];
    size_t l = strlen(base);
    snprintf(id, sizeof id, "%.*s", (int)(l > 8 && !strcmp(base + l - 8, ".desktop") ? l - 8 : l), base);
    read_languages();
    return read_entry(path, id, out) && out->exec[0];
}

int apps_actions(const App *a, AppAction *out, int max)
{
    FILE *f = a && a->path[0] ? fopen(a->path, "r") : NULL;
    if (!f) return 0;
    char line[2048], v[2048], wanted[512] = "";
    int n = 0, at = -1, rank = -1;
    bool in_entry = false;
    read_languages();
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') {
            in_entry = !strcmp(line, "[Desktop Entry]");
            if (at >= 0 && (!out[at].name[0] || !out[at].exec[0])) n--; // half an action
            at = -1, rank = -1;
            char id[128];
            if (sscanf(line, "[Desktop Action %127[^]]", id) == 1 && in_list(wanted, id) && n < max) {
                at = n++;
                out[at] = (AppAction){ 0 };
            }
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *tag = strchr(line, '[');
        if (tag) {
            *tag++ = 0;
            tag[strcspn(tag, "]")] = 0;
        }
        unescape(eq + 1, v, sizeof v);
        if (in_entry && !tag && !strcmp(line, "Actions")) str_copy(wanted, sizeof wanted, v);
        else if (at >= 0 && !strcmp(line, "Name")) {
            int r = tag ? locale_rank(tag) : 0;
            if ((!tag || r) && r > rank) rank = r, str_copy(out[at].name, sizeof out[at].name, v);
        } else if (at >= 0 && !tag && !strcmp(line, "Exec")) str_copy(out[at].exec, sizeof out[at].exec, v);
    }
    if (at >= 0 && (!out[at].name[0] || !out[at].exec[0])) n--;
    fclose(f);
    return n;
}

// The entries under a data directory's "applications", subfolders too (Wine
// puts Windows programs in them): "wine/x.desktop" is "wine-x".
static void scan_apps(const char *dir, const char *prefix, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[900], id[256];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (e->d_type == DT_DIR ||
            ((e->d_type == DT_UNKNOWN || e->d_type == DT_LNK) && !stat(path, &st) && S_ISDIR(st.st_mode))) {
            snprintf(id, sizeof id, "%s%s-", prefix, e->d_name);
            if (depth) scan_apps(path, id, depth - 1);
            continue;
        }
        size_t l = strlen(e->d_name);
        if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
        snprintf(id, sizeof id, "%s%.*s", prefix, (int)(l - 8), e->d_name);
        parse_file(path, id);
    }
    closedir(d);
}

static void scan_data_dir(const char *base, void *ud)
{
    char dir[600];
    snprintf(dir, sizeof dir, "%s/applications", base);
    scan_apps(dir, "", 5);
}

static int by_name(const void *x, const void *y)
{
    const char *a = ((const App *)x)->name, *b = ((const App *)y)->name;
    int la = match_letter(a), lb = match_letter(b); // by heading first: see Start's All list
    if (la != lb) return (la == '#' ? 0 : la) - (lb == '#' ? 0 : lb);
    char fa[160], fb[160];
    match_fold(a, fa, sizeof fa);
    match_fold(b, fb, sizeof fb);
    return strcmp(fa, fb);
}

void apps_scan(void)
{
    napps = 0;
    read_languages();
    data_dirs(scan_data_dir, NULL);
    if (napps) qsort(apps, napps, sizeof *apps, by_name);
}

int apps_count(void) { return napps; }
const App *apps_get(int i) { return &apps[i]; }

const App *apps_find(const char *id)
{
    for (int i = 0; i < napps; i++)
        if (!strcmp(apps[i].id, id)) return &apps[i];
    return NULL;
}

const App *apps_match(const char *app_id)
{
    if (!app_id || !*app_id) return NULL;
    for (int i = 0; i < napps; i++)
        if (!strcasecmp(apps[i].id, app_id) || (apps[i].wmclass[0] && !strcasecmp(apps[i].wmclass, app_id)))
            return &apps[i];
    // "org.mozilla.firefox" <-> "firefox"
    for (int i = 0; i < napps; i++) {
        const char *dot = strrchr(apps[i].id, '.');
        if (dot && !strcasecmp(dot + 1, app_id)) return &apps[i];
    }
    if (!strcmp(app_id, "foot")) return apps_find("winlose-terminal");
    return NULL;
}

// Launches, one "id<tab>count<tab>last<tab>weight" line per app: the weight is
// the count with each launch worth half as much every two weeks.
typedef struct {
    char id[128];
    int count;
    long long last;
    double weight;
} Use;

static Use *uses;
static int nuses, uses_cap;

static void uses_path(char *out, size_t n) { snprintf(out, n, "%s/winlose13/usage", xdg_state_home()); }

static Use *add_use(void)
{
    if (nuses == uses_cap) {
        uses_cap = uses_cap ? uses_cap * 2 : 64;
        uses = realloc(uses, uses_cap * sizeof *uses);
    }
    uses[nuses] = (Use){ 0 };
    return &uses[nuses++];
}

void apps_uses_load(void)
{
    nuses = 0;
    char path[700], line[300];
    uses_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    struct stat st;
    long long saved = fstat(fileno(f), &st) ? 0 : st.st_mtime; // for lines without a time
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        Use *u = add_use();
        str_copy(u->id, sizeof u->id, line);
        if (sscanf(tab + 1, "%d %lld %lf", &u->count, &u->last, &u->weight) < 3)
            u->last = saved, u->weight = u->count;
    }
    fclose(f);
}

static double worth(const Use *u, long long now)
{
    double age = (double)(now - u->last);
    return u->weight * pow(0.5, age > 0 ? age / HALF_LIFE : 0);
}

double apps_weight(const char *id)
{
    for (int i = 0; i < nuses; i++)
        if (!strcmp(uses[i].id, id)) return worth(&uses[i], (long long)time(NULL));
    return 0;
}

int apps_uses(const char *id) { return (int)ceil(apps_weight(id) * 1000); }

static void count_use(const char *id)
{
    apps_uses_load(); // other processes launch apps too
    int i = 0;
    while (i < nuses && strcmp(uses[i].id, id)) i++;
    if (i == nuses) str_copy(add_use()->id, sizeof uses[0].id, id);
    long long now = (long long)time(NULL);
    uses[i].weight = worth(&uses[i], now) + 1;
    uses[i].last = now;
    uses[i].count++;
    char dir[600], path[700], target[2048];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_state_home());
    mkdir_p(dir);
    uses_path(path, sizeof path);
    FILE *f = file_replace_begin(path, target, sizeof target);
    if (!f) return;
    for (int k = 0; k < nuses; k++)
        fprintf(f, "%s\t%d\t%lld\t%.4f\n", uses[k].id, uses[k].count, uses[k].last, uses[k].weight);
    file_replace_end(f, target);
}

// The apps the user hid from Start, one id per line.
static char (*hidden)[128];
static int nhidden, hidden_cap;

static void hidden_path(char *out, size_t n) { snprintf(out, n, "%s/winlose13/start-hidden", xdg_config_home()); }

void apps_hidden_load(void)
{
    nhidden = 0;
    char path[700], line[200];
    hidden_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) continue;
        if (nhidden == hidden_cap) {
            hidden_cap = hidden_cap ? hidden_cap * 2 : 16;
            hidden = realloc(hidden, hidden_cap * sizeof *hidden);
        }
        str_copy(hidden[nhidden++], sizeof hidden[0], line);
    }
    fclose(f);
}

int apps_hidden_count(void) { return nhidden; }
const char *apps_hidden_id(int i) { return hidden[i]; }

bool apps_hidden(const char *id)
{
    for (int i = 0; i < nhidden; i++)
        if (!strcmp(hidden[i], id)) return true;
    return false;
}

void apps_set_hidden(const char *id, bool hide)
{
    char copy[128]; // `id` may point into the list reloaded here
    str_copy(copy, sizeof copy, id);
    id = copy;
    apps_hidden_load();
    if (apps_hidden(id) == hide) return;
    char dir[600], path[700], target[2048];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_config_home());
    mkdir_p(dir);
    hidden_path(path, sizeof path);
    FILE *f = file_replace_begin(path, target, sizeof target);
    if (!f) return;
    for (int i = 0; i < nhidden; i++)
        if (strcmp(hidden[i], id)) fprintf(f, "%s\n", hidden[i]);
    if (hide) fprintf(f, "%s\n", id);
    file_replace_end(f, target);
    apps_hidden_load();
}

void apps_run(const App *a, const char *exec)
{
    char cmd[4200] = "";
    const char *s = exec;
    size_t j = 0;
    if (a->cwd[0]) {
        char q[600];
        shell_quote(q, sizeof q, a->cwd);
        j += snprintf(cmd, sizeof cmd, "cd %s 2>/dev/null; ", q);
    }
    if (a->terminal) j += snprintf(cmd + j, sizeof cmd - j, "winlose-terminal -e ");
    for (; *s && j + 1 < sizeof cmd; s++) {
        if (*s == '%') { // drop field codes (%f %U ...); "%%" is a literal percent
            if (s[1] == '%') cmd[j++] = '%';
            if (s[1]) s++;
            continue;
        }
        cmd[j++] = *s;
    }
    cmd[j] = 0;
    spawn(cmd);
    count_use(a->id);
}

void apps_launch(const App *a)
{
    if (!a || !a->exec[0]) return;
    apps_run(a, a->exec);
}

// The command line with the file in the place of %f, %U and so on, or at the end.
void apps_open(const App *a, const char *path)
{
    char q[2200], safe[2400], exec[3200];
    shell_quote(q, sizeof q, path);
    size_t j = 0;
    for (const char *s = q; *s && j + 2 < sizeof safe; s++) { // apps_run() reads "%%" as "%"
        safe[j++] = *s;
        if (*s == '%') safe[j++] = '%';
    }
    safe[j] = 0;
    bool placed = false;
    size_t n = 0;
    for (const char *s = a->exec; *s && n + 1 < sizeof exec; s++) {
        if (s[0] == '%' && s[1] && strchr("fFuU", s[1]) && !placed) {
            n += (size_t)snprintf(exec + n, sizeof exec - n, "%s", safe);
            placed = true;
            s++;
            continue;
        }
        exec[n++] = *s;
    }
    exec[n < sizeof exec ? n : sizeof exec - 1] = 0;
    if (!placed) snprintf(exec + strlen(exec), sizeof exec - strlen(exec), " %s", safe);
    apps_run(a, exec);
}

void apps_launch_id(const char *id) { apps_launch(apps_find(id)); }

void apps_draw_icon(const App *a, const char *fallback, float x, float y, float size)
{
    icons_draw_app(a, fallback, x, y, size);
}
