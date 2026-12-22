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

enum { ID_TAB = 10, ID_ROW, ID_END, ID_SORT, ID_SEARCH };

static Proc *procs, *prev;
static int nprocs, nprev, cap, prev_cap;
static int *shown, nshown;
static int tab, sort_key = 1, selected_pid = -1;    // 0 name, 1 cpu, 2 memory, 3 pid
static float scroll, scroll_max, perf_scroll, perf_max;
static TextField search;
static bool search_focus;
static double sampled;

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
    filter();
}

static void kill_selected(int sig)
{
    if (selected_pid <= 1) return;
    if (kill(selected_pid, sig)) app_alert("Couldn't end task", strerror(errno));
    else selected_pid = -1;
}

static void force_kill(void) { kill_selected(SIGKILL); }

static void end_task(void)
{
    for (int i = 0; i < nprocs; i++)
        if (procs[i].pid == selected_pid) {
            if (!strcmp(procs[i].name, "labwc") || !strcmp(procs[i].name, "winlose-shell")) {
                char msg[200];
                snprintf(msg, sizeof msg, "Ending %s will close your desktop session or its taskbar.", procs[i].name);
                app_confirm("End a system task?", msg, "End task", true, force_kill);
                return;
            }
        }
    kill_selected(SIGTERM);
}

/* ---------------------------------------------------------------- drawing */

static void graph(Rectangle r, const float *hist, Color c)
{
    gfx_box(r, 8, gfx_fade(c, 0.05f), 1, T.stroke);
    for (int i = 1; i < 4; i++) gfx_fill((Rectangle){ r.x + 1, r.y + r.height * i / 4, r.width - 2, 1 }, T.stroke);
    for (int i = 1; i < 8; i++) gfx_fill((Rectangle){ r.x + r.width * i / 8, r.y + 1, 1, r.height - 2 }, T.stroke);
    float step = (r.width - 2) / (CPU_HISTORY - 1);
    for (int i = 0; i < CPU_HISTORY - 1; i++) {
        float x0 = r.x + 1 + i * step, x1 = x0 + step;
        float y0 = r.y + r.height - 1 - (r.height - 4) * hist[i], y1 = r.y + r.height - 1 - (r.height - 4) * hist[i + 1];
        for (float x = x0; x < x1 - 0.01f; x += 2) {
            float y = y0 + (y1 - y0) * (x - x0) / step;
            gfx_fill((Rectangle){ x, y, fminf(2, x1 - x), r.y + r.height - 1 - y }, gfx_fade(c, 0.15f));
        }
        gfx_line(x0, y0, x1, y1, 1.8f, c);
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

static void graph_block(const char *title, const char *value, Color vc, Graph g, float gw, float gh)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(gw), FIT } } }) {
        CLAY_AUTO_ID({ .layout.sizing = { GROW, FIXED(26) } }) {
            lay_text(FW_SEMIBOLD, 15, T.text, title);
            lay_text_right(GROW, FW_SEMIBOLD, 15, vc, value);
        }
        lay_paint(FIXED(gw), FIXED(gh), paint_graph, &g, sizeof g);
    }
}

static void stat_block(float width, const char *label, const char *value)
{
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIT } } }) {
        lay_text(FW_REGULAR, 11.5f, T.text3, label);
        lay_space(FIXED(0), FIXED(5.5f));
        lay_text(FW_SEMIBOLD, 16, T.text, value);
    }
}

static void performance(float W, float height)
{
    char value[5][48];
    float load = 0;
    FILE *f = fopen("/proc/loadavg", "r");
    if (f) {
        if (fscanf(f, "%f", &load) != 1) load = 0;
        fclose(f);
    }
    static const char *label[5] = { "Logical processors", "Processes", "Load (1 min)", "Up time", "Disk used" };
    snprintf(value[0], sizeof value[0], "%ld", sysconf(_SC_NPROCESSORS_ONLN));
    snprintf(value[1], sizeof value[1], "%d", nprocs);
    snprintf(value[2], sizeof value[2], "%.2f", load);
    snprintf(value[3], sizeof value[3], "%ld:%02ld:%02ld", sys.uptime / 3600, sys.uptime % 3600 / 60, sys.uptime % 60);
    snprintf(value[4], sizeof value[4], "%.0f / %.0f GB", sys.disk_used_gb, sys.disk_total_gb);

    // The figures wrap to fit the width; the graphs take what height is left,
    // side by side in a short, wide window. Whatever still does not fit scrolls.
    int cols = (int)((W - 40) / 120);
    cols = cols < 2 ? 2 : cols > 5 ? 5 : cols;
    int rows = (5 + cols - 1) / cols;
    bool beside = W > 640 && height < 420;
    float gh = beside ? height - 14 - 26 - 14 - rows * 44 - 4 : (height - 14 - 26 - 18 - 26 - 16 - rows * 44 - 4) / 2;
    gh = fmaxf(gh, 56);
    float w = W - 40, gw = beside ? (w - 20) / 2 : w;

    float content = (beside ? 26 + gh + 14 : 2 * (26 + gh) + 18 + 16) + rows * 44 + 14;
    perf_max = fmaxf(0, content - height);
    perf_scroll = fminf(perf_scroll, perf_max);

    char cpu[32], mem[64];
    snprintf(cpu, sizeof cpu, "%d%%", (int)lroundf(sys.cpu * 100));
    snprintf(mem, sizeof mem, "%.1f of %.1f GB", sys.mem_used_gb, sys.mem_total_gb);
    Color mem_color = gfx_rgb(T.dark ? 0x2DD4BF : 0x0F9D8A);
    Graph cpu_graph = { sys.cpu_hist, T.accent }, mem_graph = { sys.mem_hist, mem_color };

    CLAY(CLAY_ID("perf"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(height) },
                                        .padding = { 20, 20, 14, 0 } },
                            .clip = { .vertical = true, .childOffset = { 0, -perf_scroll } } }) {
        if (beside)
            CLAY_AUTO_ID({ .layout.childGap = 20 }) {
                graph_block("CPU", cpu, T.accent, cpu_graph, gw, gh);
                graph_block("Memory", mem, mem_color, mem_graph, gw, gh);
            }
        else {
            graph_block("CPU", cpu, T.accent, cpu_graph, gw, gh);
            lay_space(FIXED(0), FIXED(18));
            graph_block("Memory", mem, mem_color, mem_graph, gw, gh);
        }
        lay_space(FIXED(0), FIXED(beside ? 14 : 16));
        for (int row = 0; row < rows; row++)
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(w), FIXED(44) } }) {
                for (int i = row * cols; i < 5 && i < (row + 1) * cols; i++) stat_block(w / cols, label[i], value[i]);
            }
    }
}

static Color heat(float v) // Windows-style cell tint
{
    return gfx_fade(T.accent, fminf(0.55f, v));
}

// Where the columns go. They give way as the window narrows: first User, then PID.
typedef struct {
    float w, name, name_w;          // row width; name column and its text
    float after_pid, after_user;    // gaps
    float cpu_chip, mem_chip, between;
    bool user, pid, tight;
} Columns;

static Columns columns(float W)
{
    Columns c = { .w = W - 24 };
    c.user = c.w >= 520, c.pid = c.w >= 420, c.tight = c.w < 360;
    c.cpu_chip = c.tight ? 52 : 68, c.mem_chip = c.tight ? 68 : 88;
    float cpu_left = c.w - (c.tight ? 82 : 110) + 6 - c.cpu_chip, mem_left = c.w - 2 - c.mem_chip;
    float pid_left = c.w - (c.user ? 330 : 230), user_left = c.w - 260;
    c.name = c.pid ? pid_left : cpu_left;
    c.name_w = c.pid ? pid_left - 56 : cpu_left - 48;
    c.after_pid = (c.user ? user_left : cpu_left) - (pid_left + 44);
    c.after_user = cpu_left - (user_left + 80);
    c.between = mem_left - (cpu_left + c.cpu_chip);
    return c;
}

static void space(float w) { lay_space(FIXED(w), FIXED(0)); }

// Header cell, clickable to sort when id is set.
static void head_cell(float width, int id, int arg, int left, int right, bool align_right, bool active,
                      const char *text)
{
    Color c = active ? T.text : T.text2;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(30) }, .padding = { left, right, 9, 0 } },
                   .custom = lay_decor((Decor){ .hit = id, .arg = arg }) }) {
        if (align_right) lay_text_right(GROW, FW_MEDIUM, 12, c, text);
        else lay_text(FW_MEDIUM, 12, c, text);
    }
}

static void chip(float width, Color tint, const char *text)
{
    CLAY_AUTO_ID({ .layout.padding = { 0, 0, 2, 0 } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(24) }, .padding = { 0, 6, 6, 0 } },
                       .custom = lay_decor((Decor){ .radius = 4, .fill = tint }) }) {
            lay_text_right(GROW, FW_REGULAR, 12, T.text, text);
        }
    }
}

static void process_row(Ui *u, const Proc *p, const Columns *c)
{
    Decor bg = { .radius = 6, .hit = ID_ROW, .arg = p->pid };
    if (p->pid == selected_pid) {
        bg.fill = T.accent_soft;
        bg.border = 1;
        bg.line = gfx_fade(T.accent, 0.7f);
    } else if (ui_hot(u, ID_ROW, p->pid))
        bg.fill = T.card_hover;
    const App *app = apps_match(p->name);
    if (!strncmp(p->name, "winlose-app ", strlen("winlose-app ")))
        app = apps_find(TextFormat("winlose-%s", p->name + strlen("winlose-app ")));

    CLAY_AUTO_ID({ .layout.sizing = { FIXED(c->w), FIXED(28) }, .custom = lay_decor(bg) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(c->name), GROW }, .padding = { 10, 0, 0, 0 }, .childGap = 10 } }) {
            CLAY_AUTO_ID({ .layout.padding = { 0, 0, 4, 0 } }) { lay_app(app, p->name, 20); }
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(c->name_w), FIT }, .padding = { 0, 0, 8, 0 } } }) {
                lay_label(FW_REGULAR, 13, T.text, app ? app->name : p->name);
            }
        }
        if (c->pid) {
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(44), FIT }, .padding = { 0, 0, 8, 0 } } }) {
                lay_text_right(GROW, FW_REGULAR, 12, T.text2, TextFormat("%d", p->pid));
            }
            space(c->after_pid);
        }
        if (c->user) {
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(80), FIT }, .padding = { 0, 0, 8, 0 } } }) {
                lay_label(FW_REGULAR, 12, T.text2, p->user);
            }
            space(c->after_user);
        }
        chip(c->cpu_chip, heat(p->cpu / 60.0f + 0.04f), TextFormat("%.1f%%", p->cpu));
        space(c->between);
        chip(c->mem_chip, heat(p->mem_mb / 1500.0f + 0.04f), TextFormat(c->tight ? "%.0f MB" : "%.1f MB", p->mem_mb));
    }
}

#define ROW_H 30
#define LIST_TOP 40 // below the column headers

static void processes(Ui *u, float W, float height)
{
    Columns c = columns(W);
    float total_cpu = sys.cpu * 100, total_mem = sys.mem_total_gb > 0 ? sys.mem_used_gb / sys.mem_total_gb * 100 : 0;
    float list_h = height - LIST_TOP;
    scroll_max = fmaxf(0, nshown * ROW_H + 8 - list_h);
    scroll = fminf(scroll, scroll_max);

    lay_space(FIXED(0), FIXED(6));
    CLAY_AUTO_ID({ .layout.padding = { 12, 0, 0, 0 } }) {
        head_cell(c.name, ID_SORT, 0, 40, 0, false, sort_key == 0, "Name");
        if (c.pid) {
            head_cell(44, ID_SORT, 3, 0, 0, true, sort_key == 3, "PID");
            space(c.after_pid);
        }
        if (c.user) {
            head_cell(80, 0, 0, 0, 0, false, false, "User");
            space(c.after_user);
        }
        head_cell(c.cpu_chip, ID_SORT, 1, 0, 6, true, sort_key == 1,
                  TextFormat("CPU %d%%", (int)lroundf(total_cpu)));
        space(c.between);
        head_cell(c.mem_chip, ID_SORT, 2, 0, 6, true, sort_key == 2,
                  TextFormat(c.tight ? "Mem %d%%" : "Memory %d%%", (int)lroundf(total_mem)));
    }
    lay_space(FIXED(0), FIXED(1));
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(W), FIT }, .padding = { 12, 12, 0, 0 } } }) { lay_line(); }
    lay_space(FIXED(0), FIXED(2));

    // Only the rows in view are declared: hundreds of processes would not fit in a layout.
    CLAY(CLAY_ID("processes"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(list_h) },
                                             .padding = { 12, 0, 4, 0 } },
                                 .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
        int first = (int)fmaxf(0, (scroll - 4) / ROW_H);
        lay_space(FIXED(0), FIXED(first * ROW_H));
        for (int k = first; k < nshown && 4 + k * ROW_H - scroll <= list_h; k++)
            CLAY_AUTO_ID({ .layout.sizing = { FIT, FIXED(ROW_H) } }) { process_row(u, &procs[shown[k]], &c); }
    }
}

static void tab_button(Ui *u, int i, const char *label, float width)
{
    Decor bg = { .radius = 7, .hit = ID_TAB, .arg = i,
                 .fill = tab == i ? T.card_hover : ui_hot(u, ID_TAB, i) ? T.card : BLANK };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(32) }, .childAlignment.y = CENTER_Y },
                   .custom = lay_decor(bg) }) {
        lay_label_center(FW_MEDIUM, 13, T.text, label);
        if (tab == i)
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(20), FIXED(3) },
                           .floating = { .attachTo = CLAY_ATTACH_TO_PARENT,
                                         .attachPoints = { CLAY_ATTACH_POINT_CENTER_BOTTOM,
                                                           CLAY_ATTACH_POINT_CENTER_BOTTOM } },
                           .custom = lay_decor((Decor){ .radius = 1.5f, .fill = T.accent }) }) {}
    }
}

static void header(Ui *u, float W)
{
    static const char *tabs[] = { "Processes", "Performance" };
    // Narrow windows turn the filter box and "End task" into buttons.
    bool narrow = W < 560, searching = search_focus || search.text[0];
    bool tiny = W < 300; // "End task" then stays in the row's right-click menu
    float tw = W < 420 ? fminf(96, (W - (tiny ? 68 : 104)) / 2) : 112;
    bool show_tabs = !(tab == 0 && narrow && searching);
    bool can_end = selected_pid > 1;
    LayField filter_field = { .field = &search, .placeholder = "Filter by name or PID", .focused = search_focus,
                              .size = 12.5f, .pad = 32, .glyph = "search", .glyph_x = 10 };

    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(51) }, .padding = { 10, 0, 10, 0 } } }) {
        if (show_tabs) {
            tab_button(u, 0, tabs[0], tw);
            space(6);
            tab_button(u, 1, tabs[1], tw);
        }
        if (tab == 0 && !narrow) {
            float tabs_end = 10 + 2 * tw + 6, sx = fmaxf(250, W - 330), sw = fminf(206, W - 120 - sx);
            space(sx - tabs_end);
            lay_field(sw, 32, ID_SEARCH, filter_field); // stops short of "End task"
            space(W - 112 - sx - sw);
            lay_button(100, 32, can_end ? ID_END : 0, 0, "End task", "close", false);
        } else if (tab == 0) {
            if (searching)
                lay_field(W - (tiny ? 20 : 60), 32, ID_SEARCH, filter_field);
            else {
                lay_space(GROW, FIXED(0));
                lay_icon_button(32, 32, ID_SEARCH, 0, "search", 16, true);
            }
            if (!tiny) {
                space(searching ? 8 : 4);
                lay_icon_button(32, 32, can_end ? ID_END : 0, 0, "close", 16, can_end);
                space(10);
            } else
                space(10);
        }
    }
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height;
    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) } } }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(52) } },
                       .custom = lay_decor((Decor){ .fill = T.sidebar }) }) {
            header(u, W);
            lay_line();
        }
        if (tab == 0) processes(u, W, H - 52);
        else performance(W, H - 52);
    }
    lay_end();
    if (tab == 0)
        ui_scrollbar((Rectangle){ 0, 52 + LIST_TOP, W, H - 52 - LIST_TOP }, nshown * ROW_H + 8, scroll);
    else
        ui_scrollbar((Rectangle){ 0, 52, W, H - 52 }, perf_max + H - 52, perf_scroll);
}

static void press(Ui *u, const Hit *h, const Event *e)
{
    search_focus = h->id == ID_SEARCH;
    if (h->id == ID_ROW) selected_pid = h->arg;
}

static void click(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_TAB: tab = h->arg; break;
    case ID_END: end_task(); break;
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
        { "End task", "close", "Del", M_END },
        { "Force quit", "power", "Shift+Del", M_KILL, .danger = true },
    };
    app_menu(e->x, e->y, m, 2, menu_action);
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
        if (tf_key(&search, e)) {
            scroll = 0;
            filter();
            return true;
        }
        return false;
    }
    if (e->sym == XKB_KEY_Delete) {
        if (e->mods & MOD_SHIFT) force_kill();
        else end_task();
        return true;
    }
    if ((e->mods & MOD_CTRL) && e->sym == XKB_KEY_f) {
        search_focus = true;
        return true;
    }
    return false;
}

static void scroll_list(const Event *e)
{
    if (tab == 0) scroll = fmaxf(0, fminf(scroll + e->scroll * 3, scroll_max));
    else perf_scroll = fmaxf(0, fminf(perf_scroll + e->scroll * 3, perf_max));
}

static void tick(void)
{
    static int n;
    if (++n % 3) return; // every 1.5 s
    sys_sample_load();
    sample();
    app_redraw();
}

static void init(int argc, char **argv)
{
    if (argc > 0 && !strcmp(argv[0], "performance")) tab = 1;
    apps_scan();
    sys_refresh();
    sys_sample_load();
    sample();
}

const AppDef monitor_app = {
    .name = "monitor", .title = "Task Manager", .width = 780, .height = 540, .init = init, .draw = draw,
    .press = press, .click = click, .context = context, .key = key, .scroll = scroll_list, .tick = tick,
};
