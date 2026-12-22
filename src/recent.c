#define _GNU_SOURCE
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "recent.h"
#include "util.h"

#define KEEP 200

static void state_file(char *out, size_t n) { snprintf(out, n, "%s/winlose13/recent-opened", xdg_state_home()); }

void recent_opened(const char *app, const char *path)
{
    char full[PATH_MAX];
    if (path[0] != '/' && realpath(path, full)) path = full;
    if (path[0] != '/' || strchr(path, '\t') || strchr(path, '\n')) return;
    static char lines[KEEP][1300];
    int n = 0;
    char file[700], line[1300], entry[1300];
    snprintf(entry, sizeof entry, "%s\t%s", app, path);
    state_file(file, sizeof file);
    FILE *f = fopen(file, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            const char *rest = strchr(line, '\t');
            if (!rest || !strcmp(rest + 1, entry)) continue;
            if (n == KEEP - 1) memmove(lines[0], lines[1], sizeof lines[0] * --n);
            str_copy(lines[n++], sizeof lines[0], line);
        }
        fclose(f);
    }
    char dir[600];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_state_home());
    mkdir_p(dir);
    char target[2048];
    f = file_replace_begin(file, target, sizeof target);
    if (!f) return;
    for (int i = 0; i < n; i++) fprintf(f, "%s\n", lines[i]);
    fprintf(f, "%lld\t%s\n", (long long)time(NULL), entry);
    file_replace_end(f, target);
}

static void add(Recent *out, int *n, int max, const char *path, const char *app, long long when)
{
    for (int i = 0; i < *n; i++)
        if (!strcmp(out[i].path, path) && !strcmp(out[i].app, app)) {
            if (when > out[i].time) out[i].time = when;
            return;
        }
    int at = *n;
    if (at == max) { // full: the oldest goes
        at = 0;
        for (int i = 1; i < max; i++)
            if (out[i].time < out[at].time) at = i;
        if (out[at].time >= when) return;
    } else
        (*n)++;
    str_copy(out[at].path, sizeof out[at].path, path);
    str_copy(out[at].app, sizeof out[at].app, app);
    out[at].time = when;
}

static void add_if_file(Recent *out, int *n, int max, const char *path, const char *app, long long when)
{
    if (file_exists(path) && !dir_exists(path)) add(out, n, max, path, app, when);
}

// The value of attribute `name` inside the tag that starts at `tag`, with
// XML entities undone.
static bool attribute(const char *tag, const char *name, char *out, size_t n)
{
    const char *end = strchr(tag, '>');
    size_t l = strlen(name);
    for (const char *p = tag; end && (p = strstr(p + 1, name)) && p < end;) {
        if (p[-1] != ' ' && p[-1] != '\n' && p[-1] != '\t') continue;
        if (p[l] != '=' || (p[l + 1] != '"' && p[l + 1] != '\'')) continue;
        char quote = p[l + 1];
        size_t j = 0;
        for (const char *s = p + l + 2; *s && *s != quote && j + 1 < n; s++) {
            static const struct { const char *name; char c; } ents[] = {
                { "&amp;", '&' }, { "&apos;", '\'' }, { "&quot;", '"' }, { "&lt;", '<' }, { "&gt;", '>' },
            };
            char c = *s;
            for (int e = 0; c == '&' && e < 5; e++)
                if (!strncmp(s, ents[e].name, strlen(ents[e].name))) {
                    c = ents[e].c;
                    s += strlen(ents[e].name) - 1;
                    break;
                }
            out[j++] = c;
        }
        out[j] = 0;
        return true;
    }
    return false;
}

static long long iso_time(const char *s)
{
    struct tm t = { 0 };
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6)
        return 0;
    t.tm_year -= 1900;
    t.tm_mon -= 1;
    return (long long)timegm(&t);
}

// "file:///a%20b" -> "/a b"
static bool file_uri(const char *uri, char *out, size_t n)
{
    if (strncmp(uri, "file://", 7)) return false;
    size_t j = 0;
    for (const char *s = uri + 7; *s && j + 1 < n; s++) {
        unsigned hex;
        if (*s == '%' && s[1] && s[2] && sscanf(s + 1, "%2x", &hex) == 1) out[j++] = (char)hex, s += 2;
        else out[j++] = *s;
    }
    out[j] = 0;
    return out[0] == '/';
}

static void read_xbel(Recent *out, int *n, int max)
{
    char file[700];
    snprintf(file, sizeof file, "%s/recently-used.xbel", xdg_data_home());
    FILE *f = fopen(file, "r");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = size > 0 && size < 4 << 20 ? malloc(size + 1) : NULL;
    if (text) text[fread(text, 1, size, f)] = 0;
    fclose(f);
    for (char *b = text; b && (b = strstr(b, "<bookmark "));) {
        char *end = strstr(b, "</bookmark>");
        if (end) *end = 0;
        char uri[3100], path[1024], at[64] = "";
        if (attribute(b, "href", uri, sizeof uri) && file_uri(uri, path, sizeof path)) {
            if (!attribute(b, "visited", at, sizeof at)) attribute(b, "modified", at, sizeof at);
            long long when = iso_time(at);
            int apps = 0;
            for (const char *a = b; (a = strstr(a, "<bookmark:application ")); a++, apps++) {
                char name[128] = "", used[64] = "";
                attribute(a, "name", name, sizeof name);
                attribute(a, "modified", used, sizeof used);
                add_if_file(out, n, max, path, name, used[0] ? iso_time(used) : when);
            }
            if (!apps) add_if_file(out, n, max, path, "", when);
        }
        if (!end) break;
        b = end + 1;
    }
    free(text);
}

static int newest(const void *a, const void *b)
{
    long long x = ((const Recent *)a)->time, y = ((const Recent *)b)->time;
    return x < y ? 1 : x > y ? -1 : 0;
}

int recent_files(Recent *out, int max)
{
    int n = 0;
    char file[700], line[1300];
    state_file(file, sizeof file);
    FILE *f = fopen(file, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *app = strchr(line, '\t');
            char *path = app ? strchr(app + 1, '\t') : NULL;
            if (!path) continue;
            *app++ = 0;
            *path++ = 0;
            add_if_file(out, &n, max, path, app, atoll(line));
        }
        fclose(f);
    }
    read_xbel(out, &n, max);
    if (n) qsort(out, n, sizeof *out, newest);
    return n;
}
