#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fileclip.h"
#include "i18n.h"
#include "util.h"
#include "wl.h"

#define URI_LIST "text/uri-list"
#define GNOME_FILES "x-special/gnome-copied-files" // Files (Nautilus), Thunar, Nemo...
#define KDE_CUT "application/x-kde-cutselection"   // Dolphin

#define MAX_CLIP 512

static char *held[MAX_CLIP];
static int nheld;
static bool held_cut;
static long long stamp;
static int watch = -1;
static bool watch_setup;
static char watch_name[128];

static bool clip_path(char *out, size_t n)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) return false;
    const char *wd = getenv("WAYLAND_DISPLAY");
    const char *dp = getenv("DISPLAY");
    const char *key = (wd && *wd) ? wd : (dp && *dp ? dp : "default");
    snprintf(out, n, "%s/winlose13-clip-%s", rt, key);
    return true;
}

static void forget(void)
{
    for (int i = 0; i < nheld; i++) free(held[i]);
    nheld = 0;
}

// Rereads the shared list when another program changed it.
static void refresh(void)
{
    char path[600];
    struct stat st;
    long long now = 0;
    if (clip_path(path, sizeof path) && !stat(path, &st))
        now = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec + st.st_size;
    if (now == stamp) return;
    stamp = now;
    forget();
    held_cut = false;
    FILE *f = now ? fopen(path, "rb") : NULL;
    if (!f) return;
    char *line = NULL;
    size_t cap = 0;
    if (getdelim(&line, &cap, '\0', f) > 0) {
        held_cut = !strcmp(line, "cut");
        while (nheld < MAX_CLIP && getdelim(&line, &cap, '\0', f) > 0) held[nheld++] = strdup(line);
    }
    free(line);
    fclose(f);
}

static void put_uri(FILE *f, const char *path)
{
    fputs("file://", f);
    for (const unsigned char *c = (const unsigned char *)path; *c; c++)
        if (isalnum(*c) || strchr("-._~/", *c)) fputc(*c, f);
        else fprintf(f, "%%%02X", *c);
}

// "file:///a%20b" to "/a b"; false for anything but a file on this computer.
static bool uri_path(const char *uri, char *out, size_t n)
{
    if (strncasecmp(uri, "file:", 5)) return false;
    const char *p = uri + 5;
    if (!strncmp(p, "//", 2)) {
        p += 2;
        const char *slash = strchr(p, '/');
        char host[256] = "";
        gethostname(host, sizeof host - 1);
        size_t l = slash ? (size_t)(slash - p) : 0;
        if (!slash || (l && !(l == 9 && !strncasecmp(p, "localhost", 9)) && !(l == strlen(host) && !strncasecmp(p, host, l))))
            return false;
        p = slash;
    }
    if (*p != '/') return false;
    size_t j = 0;
    for (; *p && j + 1 < n; p++)
        if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            char hex[3] = { p[1], p[2], 0 };
            out[j++] = (char)strtol(hex, NULL, 16);
            p += 2;
        } else
            out[j++] = *p;
    out[j] = 0;
    return true;
}

static void offer_files(char *const *paths, int n, bool cut)
{
    char *uris = NULL, *gnome = NULL, *text = NULL;
    size_t nu = 0, ng = 0, nt = 0;
    FILE *u = open_memstream(&uris, &nu), *g = open_memstream(&gnome, &ng), *t = open_memstream(&text, &nt);
    if (u && g && t) {
        fputs(cut ? "cut" : "copy", g);
        for (int i = 0; i < n; i++) {
            fputc('\n', g);
            put_uri(g, paths[i]);
            put_uri(u, paths[i]);
            fputs("\r\n", u);
            fprintf(t, "%s%s", i ? "\n" : "", paths[i]);
        }
    }
    if (u) fclose(u);
    if (g) fclose(g);
    if (t) fclose(t);
    if (uris && gnome && text) {
        WlData d[] = { { URI_LIST, uris, nu },  { GNOME_FILES, gnome, ng }, { KDE_CUT, cut ? "1" : "0", 1 },
                       { OUR_FILES_MIME, "1", 1 }, { "text/plain;charset=utf-8", text, nt },
                       { "text/plain", text, nt }, { "UTF8_STRING", text, nt } };
        wl_copy_data(d, 7);
    }
    free(uris);
    free(gnome);
    free(text);
}

void fileclip_set(char *const *paths, int n, bool cut)
{
    offer_files(paths, n, cut);
    char path[600], tmp[620];
    if (!clip_path(path, sizeof path)) return;
    snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fputs(cut ? "cut" : "copy", f);
    fputc(0, f);
    for (int i = 0; i < n && i < MAX_CLIP; i++) {
        fputs(paths[i], f);
        fputc(0, f);
    }
    if (fclose(f) || rename(tmp, path)) unlink(tmp);
    stamp = -1;
    refresh();
}

int fileclip_get(char *const **paths, bool *cut)
{
    refresh();
    if (paths) *paths = held;
    if (cut) *cut = held_cut;
    return nheld;
}

bool fileclip_is_cut(const char *p)
{
    refresh();
    for (int i = 0; held_cut && i < nheld; i++)
        if (!strcmp(held[i], p)) return true;
    return false;
}

long long fileclip_stamp(void)
{
    return stamp;
}

int fileclip_fd(void)
{
    if (watch_setup) return watch;
    watch_setup = true;
    char path[600], dir[600];
    if (!clip_path(path, sizeof path)) return -1;
    str_copy(dir, sizeof dir, path);
    char *slash = strrchr(dir, '/');
    if (!slash) return -1;
    str_copy(watch_name, sizeof watch_name, slash + 1);
    if (slash == dir) slash[1] = 0;
    else *slash = 0;
    watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (watch < 0 || inotify_add_watch(watch, dir, IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB) < 0) {
        fprintf(stderr, "winlose: cannot watch shared file clipboard\n");
        if (watch >= 0) close(watch);
        watch = -1;
        return watch;
    }
    refresh();
    return watch;
}

void fileclip_pump(void)
{
    if (watch < 0) return;
    union {
        struct inotify_event align;
        char data[4096];
    } events;
    bool changed = false;
    for (;;) {
        ssize_t n = read(watch, events.data, sizeof events.data);
        if (n > 0) {
            for (char *p = events.data; p < events.data + n;) {
                struct inotify_event *e = (struct inotify_event *)p;
                if (e->mask & IN_Q_OVERFLOW || (e->len && !strcmp(e->name, watch_name))) changed = true;
                p += sizeof *e + e->len;
            }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN) {
            fprintf(stderr, "winlose: shared file clipboard watch failed\n");
            close(watch);
            watch = -1;
        }
        break;
    }
    if (changed) refresh();
}

void fileclip_clear(void)
{
    char path[600];
    if (clip_path(path, sizeof path)) unlink(path);
    stamp = -1;
    refresh();
}

int fileclip_paste(char *const **paths, bool *cut)
{
    static char *list[MAX_CLIP];
    static int n;
    const char *type = wl_paste_offers(GNOME_FILES) ? GNOME_FILES : wl_paste_offers(URI_LIST) ? URI_LIST : NULL;
    if (!type) // something else copied since is what the clipboard holds now
        return wl_clipboard_empty() ? fileclip_get(paths, cut) : 0;
    while (n) free(list[--n]);
    bool gnome = !strcmp(type, GNOME_FILES), move = false;
    char *data = wl_paste_data(type, NULL), *save = NULL;
    if (data && !gnome) {
        char *kde = wl_paste_data(KDE_CUT, NULL);
        move = kde && kde[0] == '1';
        free(kde);
    }
    for (char *line = data ? strtok_r(data, "\r\n", &save) : NULL; line && n < MAX_CLIP; line = strtok_r(NULL, "\r\n", &save)) {
        char path[4096];
        if (gnome && !strcmp(line, "cut")) move = true;
        else if (uri_path(line, path, sizeof path)) list[n++] = strdup(path); // "copy", comments and links skip
    }
    free(data);
    if (paths) *paths = list;
    if (cut) *cut = move;
    return n;
}

bool fileclip_ready(void)
{
    if (wl_paste_offers(GNOME_FILES) || wl_paste_offers(URI_LIST)) return true;
    return wl_clipboard_empty() && fileclip_get(NULL, NULL) > 0;
}

void unique_name(char *out, size_t n, const char *dir, const char *name, const char *tag)
{
    const char *slash = !strcmp(dir, "/") ? "" : "/";
    snprintf(out, n, "%s%s%s", dir, slash, name);
    if (access(out, F_OK)) return;
    const char *dot = strrchr(name, '.');
    if (dot == name) dot = NULL;
    int stem = dot ? (int)(dot - name) : (int)strlen(name);
    for (int i = 1; i < 10000; i++) {
        if (tag && i == 1) snprintf(out, n, "%s%s%.*s - %s%s", dir, slash, stem, name, tag, dot ? dot : "");
        else snprintf(out, n, "%s%s%.*s (%d)%s", dir, slash, stem, name, i, dot ? dot : "");
        if (access(out, F_OK)) return;
    }
}

int file_transfer(const char *src, const char *dir, bool move, char *to, size_t n)
{
    const char *base = strrchr(src, '/');
    base = base ? base + 1 : src;
    size_t l = strlen(src);
    if (!strncmp(dir, src, l) && (dir[l] == '/' || !dir[l])) return -1;
    char same[1600], dest[1600];
    snprintf(same, sizeof same, "%s%s%s", dir, !strcmp(dir, "/") ? "" : "/", base);
    if (to) str_copy(to, n, same);
    if (move && !strcmp(same, src)) return 0;
    unique_name(dest, sizeof dest, dir, base, tr_c("file name suffix", "Copy"));
    if (to) str_copy(to, n, dest);
    if (move && rename(src, dest) == 0) return 1;
    // Copies, and moves to another drive, run in the background.
    char qs[1700], qd[1700], cmd[3500];
    shell_quote(qs, sizeof qs, src);
    shell_quote(qd, sizeof qd, dest);
    snprintf(cmd, sizeof cmd, "%s -- %s %s", move ? "mv -n" : "cp -a", qs, qd);
    spawn(cmd);
    return 2;
}
