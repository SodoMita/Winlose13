// Task Manager: process list with CPU/memory use, and performance graphs.
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"

typedef struct {
    int pid;
    char name[64], user[32];
    unsigned long long ticks;
    float cpu;          // percent of all cores
    float mem_mb;
} Proc;

enum { ID_TAB = 10, ID_ROW, ID_END, ID_SORT, ID_SEARCH, ID_RUN };

static Proc *procs, *prev;
static int nprocs, nprev, cap, prev_cap;
static int *shown, nshown;
static int tab, sort_key = 1, selected_pid = -1;    // 0 name, 1 cpu, 2 memory, 3 pid
static float scroll, scroll_max, perf_scroll, perf_max;
static Smooth smooth, perf_smooth;
static TextField search;
static bool search_focus;
static double sampled;
static char cpu_model[128];

static const char *user_of(unsigned uid, char *out, size_t n)
{
    static struct { unsigned uid; char name[32]; } cache[32];
    static int count;
    for (int i = 0; i < count; i++)
        if (cache[i].uid == uid) {
            str_copy(out, n, cache[i].name);
            return out;
        }
    struct passwd *pw = getpwuid(uid);
    if (pw) str_copy(out, n, pw->pw_name);
    else snprintf(out, n, "%u", uid);
    if (count < 32) {
        cache[count].uid = uid;
        str_copy(cache[count++].name, sizeof cache[0].name, out);
    }
    return out;
}

static int compare(const void *a, const void *b)
{
    const Proc *x = a, *y = b;
    if (sort_key == 0) return strcasecmp(x->name, y->name);
    if (sort_key == 3) return x->pid - y->pid;
    float d = sort_key == 1 ? y->cpu - x->cpu : y->mem_mb - x->mem_mb;
    if (d == 0) d = y->mem_mb - x->mem_mb;
    return d > 0 ? 1 : d < 0 ? -1 : x->pid - y->pid;
}

static void filter(void)
{
    free(shown);
    shown = malloc(sizeof *shown * (nprocs ? nprocs : 1));
    nshown = 0;
    for (int i = 0; i < nprocs; i++) {
        char pid[16];
        snprintf(pid, sizeof pid, "%d", procs[i].pid);
        if (!search.text[0] || str_icontains(procs[i].name, search.text) || !strcmp(pid, search.text))
            shown[nshown++] = i;
    }
}

static void sample(void)
{
    double now = now_s(), dt = sampled ? now - sampled : 0;
    sampled = now;
    // swap buffers so CPU time deltas can be computed
    Proc *t = prev;
    int tc = prev_cap;
    prev = procs;
    nprev = nprocs;
    prev_cap = cap;
    procs = t;
    cap = tc;
    nprocs = 0;

    long hz = sysconf(_SC_CLK_TCK), page = sysconf(_SC_PAGESIZE), ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char path[300], buf[1024];
        snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[n] = 0;
        char *open = strchr(buf, '('), *close = strrchr(buf, ')');
        if (!open || !close) continue;
        Proc p = { .pid = atoi(e->d_name) };
        snprintf(p.name, sizeof p.name, "%.*s", (int)(close - open - 1), open + 1);
        unsigned long long utime = 0, stime = 0;
        long rss = 0;
        // fields after ")": state(3) ... utime(14) stime(15) ... rss(24)
        if (sscanf(close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %*d %*d %*u %*u %ld",
                   &utime, &stime, &rss) != 3)
            continue;
        if (rss <= 0) continue; // kernel threads
        p.ticks = utime + stime;
        p.mem_mb = (float)rss * page / 1048576.0f;

        // prefer the executable name over a truncated comm
        snprintf(path, sizeof path, "/proc/%s/cmdline", e->d_name);
        f = fopen(path, "r");
        if (f) {
            char cmd[512];
            size_t m = fread(cmd, 1, sizeof cmd - 1, f);
            fclose(f);
            cmd[m] = 0;
            const char *base = strrchr(cmd, '/');
            base = base ? base + 1 : cmd;
            if (strlen(p.name) >= 15 && !strncmp(base, p.name, 15)) str_copy(p.name, sizeof p.name, base);
            if (!strcmp(p.name, "winlose-app") && m > strlen(cmd) + 1)
                snprintf(p.name, sizeof p.name, "winlose-app %.40s", cmd + strlen(cmd) + 1);
        }
        snprintf(path, sizeof path, "/proc/%s", e->d_name);
        struct stat st;
        if (!stat(path, &st)) user_of(st.st_uid, p.user, sizeof p.user);
        for (int i = 0; i < nprev && dt > 0; i++)
            if (prev[i].pid == p.pid) {
                if (p.ticks >= prev[i].ticks)
                    p.cpu = (float)((p.ticks - prev[i].ticks) / (double)hz / dt * 100.0 / (ncpu > 0 ? ncpu : 1));
                break;
            }
        if (nprocs == cap) {
            cap = cap ? cap * 2 : 256;
            procs = realloc(procs, sizeof *procs * cap);
        }
        procs[nprocs++] = p;
    }
    closedir(d);
    qsort(procs, nprocs, sizeof *procs, compare);
    bool alive = false;
    for (int i = 0; i < nprocs; i++) alive |= procs[i].pid == selected_pid;
    if (!alive) selected_pid = -1;
    filter();
}

static void kill_selected(int sig)
{
    if (selected_pid <= 1) return;
    // It stays selected until it is gone, so Shift+Delete can force one that ignored Delete.
    if (kill(selected_pid, sig) && errno != ESRCH) app_alert(_("Couldn't end task"), strerror(errno));
}

static void force_kill(void) { kill_selected(SIGKILL); }

static void end_task(void)
{
    for (int i = 0; i < nprocs; i++)
        if (procs[i].pid == selected_pid) {
            if (!strcmp(procs[i].name, "labwc") || !strcmp(procs[i].name, "winlose-shell")) {
                char msg[200];
                snprintf(msg, sizeof msg, _("Ending %s will close your desktop session or its taskbar."), procs[i].name);
                app_confirm(_("End a system task?"), msg, _("End task"), true, force_kill);
                return;
            }
        }
    kill_selected(SIGTERM);
}

/* ---------------------------------------------------------------- drawing */

// Laid out like the Windows 11 Task Manager: a page list on the left, a search
// box on top, and the page on a sheet with its own title bar.
#define STRIP_H 44 // the search box
#define TITLE_H 44 // page title and commands
#define HEAD_H 46  // column headers
#define ROW_H 28

// Wide enough for the translated tab names, up to a point.
static float nav_width(float W)
{
    if (W < 640) return 48;
    float text = fmaxf(gfx_text_w(FW_REGULAR, 14, _("Processes")), gfx_text_w(FW_REGULAR, 14, _("Performance")));
    return fminf(260, fmaxf(176, ceilf(text) + 68));
}

static void graph(Rectangle r, const float *hist, Color c)
{
    gfx_box(r, 0, gfx_fade(c, 0.04f), 1, gfx_fade(c, 0.75f));
    Color grid = gfx_fade(c, 0.16f);
    for (int i = 1; i < 5; i++) gfx_fill((Rectangle){ r.x + 1, r.y + r.height * i / 5, r.width - 2, 1 }, grid);
    for (int i = 1; i < 8; i++) gfx_fill((Rectangle){ r.x + r.width * i / 8, r.y + 1, 1, r.height - 2 }, grid);
    float step = (r.width - 2) / (CPU_HISTORY - 1);
    for (int i = 0; i < CPU_HISTORY - 1; i++) {
        float x0 = r.x + 1 + i * step, x1 = x0 + step;
        float y0 = r.y + r.height - 1 - (r.height - 4) * hist[i], y1 = r.y + r.height - 1 - (r.height - 4) * hist[i + 1];
        for (float x = x0; x < x1 - 0.01f; x += 2) {
            float y = y0 + (y1 - y0) * (x - x0) / step;
            gfx_fill((Rectangle){ x, y, fminf(2, x1 - x), r.y + r.height - 1 - y }, gfx_fade(c, 0.12f));
        }
        gfx_line(x0, y0, x1, y1, 1.5f, c);
    }
}

typedef struct {
    const float *hist;
    Color color;
} Graph;

static void paint_graph(Rectangle r, const void *data)
{
    const Graph *g = data;
    graph(r, g->hist, g->color);
}

// A small caption row: text on the left and on the right.
static void caption(float width, float height, const char *left, const char *right)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(height) }, .padding = { 0, 0, 3, 0 } } }) {
        lay_text(FW_REGULAR, 11, T.text3, left);
        lay_text_right(GROW, FW_REGULAR, 11, T.text3, right);
    }
}

// Title and reading, the device behind them, and the last minute and a half.
static void graph_block(const char *title, const char *value, const char *device, const char *unit,
                        const char *top, Graph g, float gw, float gh)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(gw), FIT } } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(gw), FIXED(30) }, .childGap = 10 } }) {
            lay_text(FW_REGULAR, 20, T.text, title);
            CLAY_AUTO_ID({ .layout.padding = { 0, 0, 7, 0 } }) { lay_text(FW_REGULAR, 13, T.text2, value); }
            float room = gw - gfx_text_w(FW_REGULAR, 20, title) - gfx_text_w(FW_REGULAR, 13, value) - 40;
            if (gfx_text_w(FW_REGULAR, 12, device) <= room)
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 0, 0, 8, 0 } } }) {
                    lay_text_right(GROW, FW_REGULAR, 12, T.text2, device);
                }
        }
        caption(gw, 18, unit, top);
        lay_paint(FIXED(gw), FIXED(gh), paint_graph, &g, sizeof g);
        int seconds = (CPU_HISTORY - 1) * 3 / 2;
        caption(gw, 16, TextFormat(tr_n("%d second", "%d seconds", seconds), seconds), "0");
    }
}

static void stat_block(float width, const char *label, const char *value)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIT } } }) {
        lay_text(FW_REGULAR, 12, T.text2, label);
        lay_space(FIXED(0), FIXED(5));
        lay_text(FW_REGULAR, 18, T.text, value);
    }
}

static void performance(float W, float height)
{
    char value[5][96];
    float load = 0;
    FILE *f = fopen("/proc/loadavg", "r");
    if (f) {
        if (fscanf(f, "%f", &load) != 1) load = 0;
        fclose(f);
    }
    const char *label[5] = { _("Logical processors"), _("Processes"), _("Load (1 min)"), _("Up time"), _("Disk used") };
    snprintf(value[0], sizeof value[0], "%ld", sysconf(_SC_NPROCESSORS_ONLN));
    snprintf(value[1], sizeof value[1], "%d", nprocs);
    fmt_number(value[2], sizeof value[2], 2, load);
    snprintf(value[3], sizeof value[3], "%ld:%02ld:%02ld", sys.uptime / 3600, sys.uptime % 3600 / 60, sys.uptime % 60);
    char used[16], size[16];
    fmt_number(used, sizeof used, 0, sys.disk_used_gb);
    fmt_number(size, sizeof size, 0, sys.disk_total_gb);
    snprintf(value[4], sizeof value[4], _("%s / %s GB"), used, size);

    // The figures wrap to fit the width; the graphs take what height is left,
    // side by side in a short, wide window. Whatever still does not fit scrolls.
    float w = W - 32;
    float cell = 130; // the widest translated label fits
    for (int i = 0; i < 5; i++) cell = fmaxf(cell, ceilf(gfx_text_w(FW_REGULAR, 12, label[i])) + 12);
    int cols = (int)(w / cell);
    cols = cols < 2 ? 2 : cols > 5 ? 5 : cols;
    int rows = (5 + cols - 1) / cols;
    bool beside = W > 640 && height < 440;
    float below = 12 + rows * 48 + 8; // the figures under the graphs
    float gh = beside ? height - 4 - 64 - below : (height - 4 - 2 * 64 - 14 - below) / 2;
    gh = fmaxf(gh, 56);
    float gw = beside ? (w - 24) / 2 : w;

    float content = 4 + (beside ? 64 + gh : 2 * (64 + gh) + 14) + below;
    perf_max = fmaxf(0, content - height);
    if (smooth_step(&perf_smooth, &perf_scroll, perf_max)) app_redraw();
    perf_scroll = fminf(perf_scroll, perf_max);

    char cpu[32], mem[96], total[64];
    snprintf(cpu, sizeof cpu, "%d%%", (int)lroundf(sys.cpu * 100));
    fmt_number(used, sizeof used, 1, sys.mem_used_gb);
    snprintf(mem, sizeof mem, _("%s GB (%d%%)"), used,
             (int)lroundf(sys.mem_total_gb > 0 ? sys.mem_used_gb / sys.mem_total_gb * 100 : 0));
    fmt_number(size, sizeof size, 1, sys.mem_total_gb);
    snprintf(total, sizeof total, _("%s GB"), size);
    Graph cpu_graph = { sys.cpu_hist, T.accent }, mem_graph = { sys.mem_hist, T.memory };

    CLAY(CLAY_ID("perf"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(height) },
                                        .padding = { 16, 16, 4, 0 } },
                            .clip = { .vertical = true, .childOffset = { 0, -perf_scroll } } }) {
        if (beside)
            CLAY_AUTO_ID({ .layout.childGap = 24 }) {
                graph_block(_("CPU"), cpu, cpu_model, _("% Utilization"), "100%", cpu_graph, gw, gh);
                graph_block(_("Memory"), mem, "", _("Memory usage"), total, mem_graph, gw, gh);
            }
        else {
            graph_block(_("CPU"), cpu, cpu_model, _("% Utilization"), "100%", cpu_graph, gw, gh);
            lay_space(FIXED(0), FIXED(14));
            graph_block(_("Memory"), mem, "", _("Memory usage"), total, mem_graph, gw, gh);
        }
        lay_space(FIXED(0), FIXED(12));
        for (int row = 0; row < rows; row++)
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(w), FIXED(48) } }) {
                for (int i = row * cols; i < 5 && i < (row + 1) * cols; i++) stat_block(w / cols, label[i], value[i]);
            }
    }
}

// Cells are tinted in the accent colour, darker for heavier use.
static Color heat(float v)
{
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    return gfx_fade(T.accent, (T.dark ? 0.2f : 0.16f) + 0.42f * v);
}

// Where the columns go. They give way as the window narrows: first User, then PID.
typedef struct {
    float w, name, pid_w, user_w, cpu_w, mem_w;
    bool pid, user, tight;
} Columns;

static Columns columns(float w)
{
    Columns c = { .w = w, .pid = w >= 400, .user = w >= 520, .tight = w < 340 };
    c.pid_w = 68, c.user_w = 104, c.cpu_w = c.tight ? 58 : 76, c.mem_w = c.tight ? 72 : 96;
    c.name = w - c.cpu_w - c.mem_w - 2 - (c.pid ? c.pid_w + 1 : 0) - (c.user ? c.user_w + 1 : 0);
    return c;
}

static void divider(float height)
{
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(1), FIXED(height) },
                   .custom = lay_decor((Decor){ .fill = T.stroke }) }) {}
}

// A column header, clickable to sort. Numeric columns show the system total above the name.
static void head_cell(Ui *u, float width, int sort, const char *label, const char *total, bool right)
{
    bool sorted = sort >= 0 && sort_key == sort;
    Decor bg = { .hit = sort >= 0 ? ID_SORT : 0, .arg = sort,
                 .fill = sort >= 0 && ui_hot(u, ID_SORT, sort) ? T.subtle : BLANK };
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIXED(HEAD_H) },
                               .padding = { right ? 6 : 16, 8, 4, 0 } },
                   .custom = lay_decor(bg) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width - (right ? 14 : 24)), FIXED(22) },
                                   .padding = { 0, 0, 1, 0 } } }) {
            if (sorted) // names and PIDs ascend, use descends
                lay_glyph(sort == 1 || sort == 2 ? "chevron-down" : "chevron-up", 9, T.text2);
            if (total) lay_text_right(GROW, FW_REGULAR, 15, T.text, total);
        }
        if (right) lay_text_right(GROW, FW_REGULAR, 12, T.text2, label);
        else lay_text(FW_REGULAR, 12, T.text2, label);
    }
}

static void text_cell(float width, Color c, const char *text, bool right)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(ROW_H) }, .padding = { 10, 8, 7, 0 } } }) {
        if (right) lay_text_right(GROW, FW_REGULAR, 12, c, text);
        else lay_label(FW_REGULAR, 12, c, text);
    }
}

static void heat_cell(float width, float v, const char *text)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(ROW_H) }, .padding = { 0, 8, 7, 0 } },
                   .custom = lay_decor((Decor){ .fill = heat(v) }) }) {
        lay_text_right(GROW, FW_REGULAR, 12, T.text, text);
    }
}

// One decimal, with the language's separator.
static const char *decimal(double v)
{
    static char out[24];
    fmt_number(out, sizeof out, 1, v);
    return out;
}

static void process_row(Ui *u, const Proc *p, const Columns *c)
{
    Decor bg = { .hit = ID_ROW, .arg = p->pid,
                 .fill = p->pid == selected_pid ? T.accent_soft : ui_hot(u, ID_ROW, p->pid) ? T.subtle : BLANK };
    const App *app = apps_match(p->name);
    if (!strncmp(p->name, "winlose-app ", strlen("winlose-app ")))
        app = apps_find(TextFormat("winlose-%s", p->name + strlen("winlose-app ")));

    CLAY_AUTO_ID({ .layout.sizing = { FIXED(c->w), FIXED(ROW_H) }, .custom = lay_decor(bg) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(c->name), FIXED(ROW_H) }, .padding = { 16, 0, 6, 0 },
                                   .childGap = 10 } }) {
            // Processes without an icon get the generic one, as in Windows.
            if (app && icons_app_known(app)) lay_app(app, app->name, 16);
            else lay_appicon("app", 16);
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(c->name - 48), FIT }, .padding = { 0, 0, 1, 0 } } }) {
                lay_label(FW_REGULAR, 12.5f, T.text, app ? app->name : p->name);
            }
        }
        if (c->pid) {
            divider(ROW_H);
            text_cell(c->pid_w, T.text2, TextFormat("%d", p->pid), true);
        }
        if (c->user) {
            divider(ROW_H);
            text_cell(c->user_w, T.text2, p->user, false);
        }
        divider(ROW_H);
        heat_cell(c->cpu_w, p->cpu / 50.0f, TextFormat("%s%%", decimal(p->cpu)));
        divider(ROW_H);
        char mb[24];
        fmt_number(mb, sizeof mb, c->tight ? 0 : 1, p->mem_mb);
        heat_cell(c->mem_w, p->mem_mb / 800.0f, TextFormat(_("%s MB"), mb));
    }
}

static float list_top(void) { return STRIP_H + TITLE_H + HEAD_H + 1; }

static void processes(Ui *u, float W, float height)
{
    Columns c = columns(W - 12); // a gutter for the scrollbar
    float total_mem = sys.mem_total_gb > 0 ? sys.mem_used_gb / sys.mem_total_gb * 100 : 0;
    float list_h = height - HEAD_H - 1;
    scroll_max = fmaxf(0, nshown * ROW_H - list_h);
    if (smooth_step(&smooth, &scroll, scroll_max)) app_redraw();
    scroll = fminf(scroll, scroll_max);

    CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(HEAD_H) } }) {
        head_cell(u, c.name, 0, tr_c("column", "Name"), NULL, false);
        if (c.pid) {
            divider(HEAD_H);
            head_cell(u, c.pid_w, 3, "PID", NULL, true);
        }
        if (c.user) {
            divider(HEAD_H);
            head_cell(u, c.user_w, -1, tr_c("column", "User"), NULL, false);
        }
        divider(HEAD_H);
        head_cell(u, c.cpu_w, 1, _("CPU"), TextFormat("%d%%", (int)lroundf(sys.cpu * 100)), true);
        divider(HEAD_H);
        head_cell(u, c.mem_w, 2, _("Memory"), TextFormat("%d%%", (int)lroundf(total_mem)), true);
    }
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(1) } }) { lay_line(); }

    // Only the rows in view are declared: hundreds of processes would not fit in a layout.
    CLAY(CLAY_ID("processes"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(list_h) } },
                                 .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
        int first = (int)(scroll / ROW_H);
        lay_space(FIXED(0), FIXED(first * ROW_H));
        for (int k = first; k < nshown && k * ROW_H - scroll <= list_h; k++)
            CLAY_AUTO_ID({ .layout.sizing = { FIT, FIXED(ROW_H) } }) { process_row(u, &procs[shown[k]], &c); }
    }
}

static void title_row(Ui *u, float width)
{
    bool labels = width >= 440;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(TITLE_H) }, .padding = { 16, 8, 7, 0 },
                               .childGap = 4 } }) {
        CLAY_AUTO_ID({ .layout.padding = { 0, 0, 7, 0 } }) {
            lay_text(FW_SEMIBOLD, 14, T.text, tab ? _("Performance") : _("Processes"));
        }
        lay_space(GROW, FIXED(0));
        app_command(u, ID_RUN, "plus", labels ? _("Run new task") : NULL, false, true);
        if (!tab) app_command(u, ID_END, "close", labels ? _("End task") : NULL, false, selected_pid > 1);
    }
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height;
    float nw = nav_width(W), cw = W - nw, ch = H - STRIP_H;
    LayField filter_field = { .field = &search, .placeholder = _("Type a name or PID to search"),
                              .focused = search_focus, .size = 13, .pad = 34, .glyph = "search", .glyph_x = 11 };

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) } } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(W), FIXED(STRIP_H) }, .padding = { 0, 0, 4, 0 },
                                   .childAlignment.x = CENTER_X } }) {
            lay_field(fminf(380, W - 16), 32, ID_SEARCH, filter_field);
        }
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(ch) } }) {
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(nw), FIXED(ch) },
                                       .padding = { 4, 4, 2, 0 }, .childGap = 4 } }) {
                app_nav_item(u, nw - 8, 36, ID_TAB, 0, "process", nw > 48 ? _("Processes") : NULL, tab == 0, 0);
                app_nav_item(u, nw - 8, 36, ID_TAB, 1, "performance", nw > 48 ? _("Performance") : NULL, tab == 1, 0);
            }
            // Oversized by the corner radius, so that only the top left corner shows rounded.
            Decor sheet = { .radius = 8, .fill = T.layer, .border = 1, .line = T.stroke };
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(cw + 8), FIXED(ch + 8) } },
                           .custom = lay_decor(sheet) }) {
                title_row(u, cw);
                if (tab == 0) processes(u, cw, ch - TITLE_H);
                else performance(cw, ch - TITLE_H);
            }
        }
    }
    lay_end();
    if (tab == 0)
        ui_scrollbar((Rectangle){ nw, list_top(), cw, H - list_top() }, nshown * ROW_H, scroll);
    else
        ui_scrollbar((Rectangle){ nw, STRIP_H + TITLE_H, cw, ch - TITLE_H }, perf_max + ch - TITLE_H, perf_scroll);
}

static void run_task(const char *cmd) { spawn(cmd); }

static void press(Ui *u, const Hit *h, const Event *e)
{
    search_focus = h->id == ID_SEARCH;
    if (search_focus) tab = 0; // the box searches processes
    if (h->id == ID_ROW) selected_pid = h->arg;
}

static void click(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_TAB: tab = h->arg; break;
    case ID_END: end_task(); break;
    case ID_RUN: app_prompt(_("Run new task"), "", _("Run"), run_task); break;
    case ID_SORT:
        sort_key = h->arg;
        qsort(procs, nprocs, sizeof *procs, compare);
        filter();
        break;
    }
}

enum { M_END = 1, M_KILL };

static void menu_action(int id)
{
    if (id == M_END) end_task();
    else force_kill();
}

static void context(Ui *u, const Hit *h, const Event *e)
{
    if (h->id != ID_ROW) return;
    selected_pid = h->arg;
    MenuItem m[] = {
        { _("End task"), "close", "Del", M_END },
        { _("Force quit"), "power", "Shift+Del", M_KILL, .danger = true },
    };
    app_menu(e->x, e->y, m, 2, menu_action);
}

static void move_selection(int by)
{
    if (tab || !nshown) return;
    int k = -1;
    for (int i = 0; i < nshown; i++)
        if (procs[shown[i]].pid == selected_pid) k = i;
    k = k < 0 ? (by >= 100000 ? nshown - 1 : 0) : k + by; // End with nothing selected
    k = k < 0 ? 0 : k >= nshown ? nshown - 1 : k;
    selected_pid = procs[shown[k]].pid;
    float view = app_win->height - list_top(), y = k * ROW_H;
    if (y < scroll) scroll = y;
    if (y + ROW_H > scroll + view) scroll = y + ROW_H - view;
}

static bool keyboard_menu(Ui *u)
{
    const Hit *at = !tab && !search_focus ? ui_hit_of(u, ID_ROW, selected_pid) : NULL;
    if (!at || at->r.width <= 0) return false;
    Hit h = *at;
    Event ev = { .type = EV_RELEASE, .button = MOUSE_BTN_RIGHT, .x = h.r.x + 160, .y = h.r.y + h.r.height };
    context(u, &h, &ev);
    return true;
}

static bool key(const Event *e)
{
    if (search_focus) {
        if (e->sym == XKB_KEY_Escape) {
            tf_set(&search, "");
            search_focus = false;
            filter();
            return true;
        }
        if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter || e->sym == XKB_KEY_Down) {
            search_focus = false; // into the results, as in Files
            if (!tab && nshown) selected_pid = procs[shown[0]].pid;
            return true;
        }
        if (tf_key(&search, e)) {
            scroll = 0;
            filter();
            return true;
        }
        return false;
    }
    switch (e->sym) {
    case XKB_KEY_Up: move_selection(-1); return true;
    case XKB_KEY_Down: move_selection(1); return true;
    case XKB_KEY_Page_Up: move_selection(-12); return true;
    case XKB_KEY_Page_Down: move_selection(12); return true;
    case XKB_KEY_Home: move_selection(-100000); return true;
    case XKB_KEY_End: move_selection(100000); return true;
    }
    if (e->sym == XKB_KEY_Delete) {
        if (e->mods & MOD_SHIFT) force_kill();
        else end_task();
        return true;
    }
    if ((e->mods & MOD_CTRL) && e->sym == XKB_KEY_f) {
        tab = 0;
        search_focus = true;
        return true;
    }
    return false;
}

static void scroll_list(const Event *e)
{
    if (tab == 0) smooth_event(&smooth, &scroll, e, scroll_max);
    else smooth_event(&perf_smooth, &perf_scroll, e, perf_max);
}

static void tick(void)
{
    sys_sample_load();
    sample();
    app_redraw();
}

static double tick_deadline(void) { return sampled ? sampled + 1.5 : 0; }

static void init(int argc, char **argv)
{
    if (argc > 0 && !strcmp(argv[0], "performance")) tab = 1;
    apps_scan();
    read_key("/proc/cpuinfo", "model name", cpu_model, sizeof cpu_model);
    sys_refresh();
    sys_sample_load();
    sample();
}

const AppDef monitor_app = {
    .name = "monitor", .title = N_("Task Manager"), .width = 860, .height = 600, .init = init, .draw = draw,
    .press = press, .click = click, .context = context, .key = key, .scroll = scroll_list, .tick = tick,
    .tick_deadline = tick_deadline,
    .keyboard_menu = keyboard_menu,
};
