#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fileclip.h"
#include "util.h"

#define MAX_CLIP 512

static char *held[MAX_CLIP];
static int nheld;
static bool held_cut;
static long long stamp;

static bool clip_path(char *out, size_t n)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) return false;
    snprintf(out, n, "%s/winlose13-clip", rt);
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

void fileclip_set(char *const *paths, int n, bool cut)
{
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
    refresh();
    return stamp;
}

void fileclip_clear(void)
{
    char path[600];
    if (clip_path(path, sizeof path)) unlink(path);
    stamp = -1;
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

int file_transfer(const char *src, const char *dir, bool move)
{
    const char *base = strrchr(src, '/');
    base = base ? base + 1 : src;
    size_t l = strlen(src);
    if (!strncmp(dir, src, l) && (dir[l] == '/' || !dir[l])) return -1;
    char same[1600], dest[1600];
    snprintf(same, sizeof same, "%s%s%s", dir, !strcmp(dir, "/") ? "" : "/", base);
    if (move && !strcmp(same, src)) return 0;
    unique_name(dest, sizeof dest, dir, base, "Copy");
    if (move && rename(src, dest) == 0) return 1;
    // Copies, and moves to another drive, run in the background.
    char qs[1700], qd[1700], cmd[3500];
    shell_quote(qs, sizeof qs, src);
    shell_quote(qd, sizeof qd, dest);
    snprintf(cmd, sizeof cmd, "%s -- %s %s", move ? "mv -n" : "cp -a", qs, qd);
    spawn(cmd);
    return 2;
}
