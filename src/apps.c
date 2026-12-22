// Index of freedesktop .desktop entries plus icon lookup.
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "apps.h"
#include "gfx.h"
#include "util.h"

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

/* ---------------------------------------------------------------- icons */

struct icon_query {
    const char *name;
    char png[600], svg[600];
};

static void find_icon_in(const char *base, void *ud)
{
    struct icon_query *q = ud;
    if (q->png[0]) return;
    static const char *themes[] = { "hicolor", "Adwaita", "breeze", "Papirus" };
    static const char *sizes[] = { "128x128", "256x256", "96x96", "64x64", "48x48", "scalable" };
    char path[700];
    for (int t = 0; t < 4; t++)
        for (int s = 0; s < 6; s++) {
            snprintf(path, sizeof path, "%s/icons/%s/%s/apps/%s.png", base, themes[t], sizes[s], q->name);
            if (file_exists(path)) {
                str_copy(q->png, sizeof q->png, path);
                return;
            }
            snprintf(path, sizeof path, "%s/icons/%s/%s/apps/%s.svg", base, themes[t], sizes[s], q->name);
            if (!q->svg[0] && file_exists(path)) str_copy(q->svg, sizeof q->svg, path);
        }
    snprintf(path, sizeof path, "%s/pixmaps/%s.png", base, q->name);
    if (file_exists(path)) str_copy(q->png, sizeof q->png, path);
}

// SVG icons are rasterised once into the cache with rsvg-convert (if present).
static bool rasterise(const char *svg, const char *name, char *out, size_t n)
{
    char dir[600];
    snprintf(dir, sizeof dir, "%s/winlose13/icons", xdg_cache_home());
    snprintf(out, n, "%s/%s.webp", dir, name);
    if (file_exists(out)) return true;
    if (!have_cmd("rsvg-convert") || !have_cmd("cwebp")) return false;
    mkdir_p(dir);
    char qs[700], qo[700], cmd[1600];
    shell_quote(qs, sizeof qs, svg);
    shell_quote(qo, sizeof qo, out);
    snprintf(cmd, sizeof cmd, "rsvg-convert -w 128 -h 128 %s | cwebp -quiet -lossless -o %s -- - >/dev/null 2>&1", qs, qo);
    return system(cmd) == 0 && file_exists(out);
}

static void resolve_icon(App *a)
{
    if (!a->icon[0]) return;
    if (!strncmp(a->icon, "winlose-", strlen("winlose-"))) {
        const char *n = a->icon + strlen("winlose-");
        if (gfx_has_appicon(n)) {
            str_copy(a->builtin, sizeof a->builtin, n);
            return;
        }
    }
    if (a->icon[0] == '/') {
        const char *ext = strrchr(a->icon, '.');
        if (ext && (!strcasecmp(ext, ".png") || !strcasecmp(ext, ".webp")) && file_exists(a->icon))
            str_copy(a->icon_file, sizeof a->icon_file, a->icon);
        else if (ext && !strcasecmp(ext, ".svg")) {
            char out[600];
            if (rasterise(a->icon, a->id, out, sizeof out)) str_copy(a->icon_file, sizeof a->icon_file, out);
        }
        return;
    }
    struct icon_query q = { .name = a->icon };
    data_dirs(find_icon_in, &q);
    if (q.png[0]) str_copy(a->icon_file, sizeof a->icon_file, q.png);
    else if (q.svg[0]) {
        char out[600];
        if (rasterise(q.svg, a->icon, out, sizeof out)) str_copy(a->icon_file, sizeof a->icon_file, out);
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

static void parse_file(const char *path, const char *id)
{
    if (apps_find(id)) return; // earlier directories take precedence
    FILE *f = fopen(path, "r");
    if (!f) return;
    App a = { 0 };
    str_copy(a.id, sizeof a.id, id);
    str_copy(a.path, sizeof a.path, path);
    char line[1024], type[32] = "", tryexec[256] = "", only[256] = "", notin[256] = "";
    bool in_entry = false, hidden = false;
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
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "Name")) str_copy(a.name, sizeof a.name, v);
        else if (!strcmp(k, "Exec")) str_copy(a.exec, sizeof a.exec, v);
        else if (!strcmp(k, "Icon")) str_copy(a.icon, sizeof a.icon, v);
        else if (!strcmp(k, "Type")) str_copy(type, sizeof type, v);
        else if (!strcmp(k, "TryExec")) str_copy(tryexec, sizeof tryexec, v);
        else if (!strcmp(k, "StartupWMClass")) str_copy(a.wmclass, sizeof a.wmclass, v);
        else if (!strcmp(k, "Terminal")) a.terminal = !strcmp(v, "true");
        else if (!strcmp(k, "NoDisplay")) a.nodisplay = !strcmp(v, "true");
        else if (!strcmp(k, "Hidden")) hidden = !strcmp(v, "true");
        else if (!strcmp(k, "OnlyShowIn")) str_copy(only, sizeof only, v);
        else if (!strcmp(k, "NotShowIn")) str_copy(notin, sizeof notin, v);
        else if (!strcmp(k, "Categories")) str_copy(a.categories, sizeof a.categories, v);
        else if (!strcmp(k, "GenericName") || !strcmp(k, "Keywords")) {
            size_t len = strlen(a.keywords);
            snprintf(a.keywords + len, sizeof a.keywords - len, "%s%s", len ? ";" : "", v);
        }
    }
    fclose(f);
    if (only[0] && !in_list(only, "Winlose13") && !in_list(only, "wlroots")) a.nodisplay = true;
    if (in_list(notin, "Winlose13")) a.nodisplay = true;
    if (hidden) {
        a.nodisplay = true;
        a.exec[0] = 0;
    }
    if (strcmp(type, "Application") || !a.name[0]) return;
    if (tryexec[0] && !have_cmd(tryexec)) return;
    if (napps == cap) {
        cap = cap ? cap * 2 : 128;
        apps = realloc(apps, cap * sizeof *apps);
    }
    apps[napps++] = a;
}

static void scan_dir(const char *base, void *ud)
{
    char dir[600];
    snprintf(dir, sizeof dir, "%s/applications", base);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
        char path[900], id[256];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        snprintf(id, sizeof id, "%.*s", (int)(l - 8), e->d_name);
        parse_file(path, id);
    }
    closedir(d);
}

static int by_name(const void *x, const void *y)
{
    return strcasecmp(((const App *)x)->name, ((const App *)y)->name);
}

void apps_scan(void)
{
    napps = 0;
    data_dirs(scan_dir, NULL);
    if (napps) qsort(apps, napps, sizeof *apps, by_name);
    for (int i = 0; i < napps; i++)
        if (!apps[i].nodisplay) resolve_icon(&apps[i]);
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

void apps_launch(const App *a)
{
    if (!a || !a->exec[0]) return;
    char cmd[1200] = "";
    const char *s = a->exec;
    size_t j = 0;
    if (a->terminal) j += snprintf(cmd, sizeof cmd, "winlose-terminal -e ");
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
}

void apps_launch_id(const char *id) { apps_launch(apps_find(id)); }

void apps_draw_icon(const App *a, const char *fallback, float x, float y, float size)
{
    if (a && a->builtin[0]) {
        gfx_appicon(a->builtin, x, y, size);
        return;
    }
    if (a && a->icon_file[0]) {
        Texture2D t = gfx_texture_file(a->icon_file);
        if (t.id) {
            DrawTexturePro(t, (Rectangle){ 0, 0, (float)t.width, (float)t.height },
                           (Rectangle){ x, y, size, size }, (Vector2){ 0, 0 }, 0, gfx_fade(WHITE, gfx_alpha));
            return;
        }
    }
    gfx_letter_icon(a ? a->name : fallback, x, y, size);
}
