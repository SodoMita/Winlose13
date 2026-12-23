#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "thumbs.h"
#include "rlgl.h"
#include "util.h"

static bool thumb_dir(char *out, size_t n)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) return false;
    const char *wd = getenv("WAYLAND_DISPLAY");
    const char *dp = getenv("DISPLAY");
    const char *key = (wd && *wd) ? wd : (dp && *dp ? dp : "default");
    snprintf(out, n, "%s/winlose13-thumbs-%s", rt, key);
    return true;
}

void thumb_publish(const char *app_id, const char *title, Image *img)
{
    char dir[600], tmp[700], path[700];
    if (!img->data || !thumb_dir(dir, sizeof dir)) return;
    mkdir_p(dir);
    float s = fminf((float)THUMB_W / img->width, (float)THUMB_H / img->height);
    if (s < 1) ImageResize(img, (int)(img->width * s + 0.5f), (int)(img->height * s + 0.5f));
    snprintf(tmp, sizeof tmp, "%s/%d.tmp", dir, (int)getpid());
    snprintf(path, sizeof path, "%s/%d", dir, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, "%s\n%s\n%d %d\n", app_id, title, img->width, img->height);
    size_t n = (size_t)img->width * img->height * 4;
    bool ok = fwrite(img->data, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    if (ok) rename(tmp, path);
    else unlink(tmp);
}

void thumb_unpublish(void)
{
    char dir[600], path[700];
    if (!thumb_dir(dir, sizeof dir)) return;
    snprintf(path, sizeof path, "%s/%d", dir, (int)getpid());
    unlink(path);
}

/* ---------------------------------------------------------------- reading */

typedef struct {
    int pid;
    long long stamp;
    char app_id[64], title[256];
    Texture2D tex;
    bool seen;
} Preview;

static Preview previews[48];
static int npreviews;
static double scanned = -1;

static void load(Preview *p, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[64];
    int w = 0, h = 0;
    if (fgets(p->app_id, sizeof p->app_id, f) && fgets(p->title, sizeof p->title, f) && fgets(line, sizeof line, f) &&
        sscanf(line, "%d %d", &w, &h) == 2 && w > 0 && h > 0 && w <= THUMB_W && h <= THUMB_H) {
        p->app_id[strcspn(p->app_id, "\n")] = 0;
        p->title[strcspn(p->title, "\n")] = 0;
        size_t n = (size_t)w * h * 4;
        unsigned char *data = malloc(n);
        if (data && fread(data, 1, n, f) == n) {
            rlDrawRenderBatchActive(); // queued draws may still use the old one
            if (p->tex.id) UnloadTexture(p->tex);
            p->tex = LoadTextureFromImage((Image){ data, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 });
            SetTextureFilter(p->tex, TEXTURE_FILTER_BILINEAR);
        }
        free(data);
    }
    fclose(f);
}

static void scan(void)
{
    char dir[600], path[900];
    if (!thumb_dir(dir, sizeof dir)) return;
    for (int i = 0; i < npreviews; i++) previews[i].seen = false;
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char *end;
        long pid = strtol(e->d_name, &end, 10);
        if (pid <= 1 || *end) continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (kill((pid_t)pid, 0) && errno == ESRCH) {
            unlink(path);
            continue;
        }
        struct stat st;
        if (stat(path, &st)) continue;
        long long stamp = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
        Preview *p = NULL;
        for (int i = 0; i < npreviews && !p; i++)
            if (previews[i].pid == (int)pid) p = &previews[i];
        if (!p) {
            if (npreviews >= (int)(sizeof previews / sizeof *previews)) continue;
            p = &previews[npreviews++];
            memset(p, 0, sizeof *p);
            p->pid = (int)pid;
        }
        p->seen = true;
        if (p->stamp != stamp) {
            p->stamp = stamp;
            load(p, path);
        }
    }
    if (d) closedir(d);
    for (int i = 0; i < npreviews; i++)
        if (!previews[i].seen) {
            rlDrawRenderBatchActive();
            if (previews[i].tex.id) UnloadTexture(previews[i].tex);
            previews[i--] = previews[--npreviews];
        }
}

const Texture2D *thumb_find(const char *app_id, const char *title)
{
    if (now_s() - scanned > 0.25 || scanned < 0) {
        scanned = now_s();
        scan();
    }
    for (int i = 0; i < npreviews; i++)
        if (previews[i].tex.id && !strcmp(previews[i].app_id, app_id) && !strcmp(previews[i].title, title))
            return &previews[i].tex;
    return NULL;
}
