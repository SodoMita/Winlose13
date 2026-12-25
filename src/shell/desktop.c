// Background layer: wallpaper on every output, icons on the primary one.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include "shell.h"
#include "../fileclip.h"
#include "../pins.h"

#define MAX_DESK 96

static const struct { int cell_w, cell_h; float icon; } icon_sizes[] = { // cfg.desktop_icons
    { 82, 82, 32 }, { 92, 98, 48 }, { 112, 122, 72 },
};
#define CELL_W (icon_sizes[cfg.desktop_icons].cell_w)
#define CELL_H (icon_sizes[cfg.desktop_icons].cell_h)

enum { D_COMPUTER, D_HOME, D_TRASH, D_ENTRY };

typedef struct {
    char label[160];
    char path[1024];
    char icon[32]; // for Computer, Home and Trash; files have their own
    int kind;
    bool is_dir, selected;
    Rectangle cell;
    App *app; // a shortcut to an application
    int col, row;
} DeskItem;

typedef struct Background {
    Win *win;
    Ui ui;
    int ox, oy; // global output position
    char output_name[64];
    Wallpaper wp;
    struct Background *next;
} Background;

static Background *backgrounds;
static DeskItem items[MAX_DESK];
static int nitems;
static int desk_fd = -1;
static bool desk_changed;
static bool banding;
static Vector2 band_start, band_end;
static int press_item = -1;
static int untoggle = -1; // Ctrl pressed on a selected icon: unselect on release
static int menu_item = -1;
static int key_item = -1;           // where the arrow keys are
static int rows = 1, grid_cols = 1; // the icon grid
static int desk_ox, desk_oy;        // primary output origin, base of the icon grid

// Where the user put the icons, by path ("computer" and so on for the others).
// Until one is moved there are none, and the icons stay arranged in order.
#define MAX_SPOTS 160
static struct {
    char key[1024];
    int col, row;
} spots[MAX_SPOTS];
static int nspots;
static bool spots_loaded;

static struct {
    bool armed, active, copy;
    Vector2 start, at;
} move;

// Pasted items, selected and placed once they show up: a copy may still be
// running in the background.
static char arriving[64][1024];
static int narriving;
static Vector2 arrive_at; // where the menu was, or off screen
static double arrive_until;

static char renaming[1024]; // the path of the icon being renamed
static TextField name_field;
static Vector2 new_at; // where the menu was opened, so new items appear there

enum { ID_ICON = 100, ID_DESK, ID_NAME };

static const char *item_key(const DeskItem *d)
{
    return d->kind == D_COMPUTER ? "computer" : d->kind == D_HOME ? "home" : d->kind == D_TRASH ? "trash" : d->path;
}

static void spots_path(char *out, size_t n) { snprintf(out, n, "%s/winlose13/desktop-icons", xdg_config_home()); }

static void spots_load(void)
{
    spots_loaded = true;
    nspots = 0;
    char path[700], line[1100];
    spots_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (nspots < MAX_SPOTS && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        int col, row, at = 0;
        if (sscanf(line, "%d %d %n", &col, &row, &at) < 2 || !at || col < 0 || row < 0) continue;
        str_copy(spots[nspots].key, sizeof spots[0].key, line + at);
        spots[nspots].col = col;
        spots[nspots].row = row;
        nspots++;
    }
    fclose(f);
}

static int spot_find(const char *key)
{
    for (int i = 0; i < nspots; i++)
        if (!strcmp(spots[i].key, key)) return i;
    return -1;
}

static void spot_set(const char *key, int col, int row)
{
    int i = spot_find(key);
    if (i < 0) {
        if (nspots == MAX_SPOTS) return;
        i = nspots++;
        str_copy(spots[i].key, sizeof spots[0].key, key);
    }
    spots[i].col = col;
    spots[i].row = row;
}

// Writes the positions, dropping those of icons that are gone.
static void spots_save(void)
{
    int n = 0;
    for (int i = 0; i < nspots; i++)
        for (int k = 0; k < nitems; k++)
            if (!strcmp(item_key(&items[k]), spots[i].key)) {
                spots[n++] = spots[i];
                break;
            }
    nspots = n;
    char path[700], dir[700];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_config_home());
    mkdir_p(dir);
    spots_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < nspots; i++) fprintf(f, "%d %d %s\n", spots[i].col, spots[i].row, spots[i].key);
    fclose(f);
}

#define GRID_MAX (64 * 40)

// The free cell closest to (col, row); ties go up and left.
static void nearest_free(const unsigned char *used, int *col, int *row)
{
    int best = -1, score = 1 << 30;
    for (int n = 0; n < grid_cols * rows; n++) {
        int c = n / rows, r = n % rows, s = (c - *col) * (c - *col) + (r - *row) * (r - *row);
        if (!used[n] && s < score) score = s, best = n;
    }
    if (best >= 0) *col = best / rows, *row = best % rows;
}

// Gives every icon a cell: its own if it has one, else the first free one.
static void place_items(void)
{
    if (!spots_loaded) spots_load();
    unsigned char used[GRID_MAX] = { 0 };
    for (int i = 0; i < nitems; i++) {
        items[i].col = -1;
        int s = spot_find(item_key(&items[i]));
        if (s < 0 || spots[s].col >= grid_cols || spots[s].row >= rows) continue;
        int n = spots[s].col * rows + spots[s].row;
        if (used[n]) continue;
        used[n] = 1;
        items[i].col = spots[s].col;
        items[i].row = spots[s].row;
    }
    bool added = false;
    for (int i = 0; i < nitems; i++) {
        if (items[i].col >= 0) continue;
        int n = 0;
        while (n < grid_cols * rows - 1 && used[n]) n++; // down the columns
        used[n] = 1;
        items[i].col = n / rows;
        items[i].row = n % rows;
        if (nspots && spot_find(item_key(&items[i])) < 0) {
            spot_set(item_key(&items[i]), items[i].col, items[i].row);
            added = true;
        }
    }
    if (added) spots_save();
}

// Once an icon has been moved, every icon keeps its place.
static void customize(void)
{
    for (int i = 0; i < nitems; i++)
        if (spot_find(item_key(&items[i])) < 0) spot_set(item_key(&items[i]), items[i].col, items[i].row);
}

static Rectangle cell_rect(int col, int row)
{
    return (Rectangle){ desk_ox + 10 + col * CELL_W, desk_oy + 10 + row * CELL_H, CELL_W - 4, CELL_H - 4 };
}

static Rectangle local_cell(const Background *b, Rectangle c)
{
    return (Rectangle){ c.x - b->ox, c.y - b->oy, c.width, c.height };
}

static void bg_origin(Background *b)
{
    ShellOutput out;
    if (shell_output_for(b->win->output, &out)) { b->ox = out.x; b->oy = out.y; }
}

static int item_at_path(const char *path)
{
    for (int i = 0; i < nitems; i++)
        if (!strcmp(items[i].path, path) && items[i].kind == D_ENTRY) return i;
    return -1;
}

static void add_item(const char *label, const char *path, const char *icon, int kind, bool is_dir)
{
    if (nitems >= MAX_DESK) return;
    DeskItem *d = &items[nitems++];
    memset(d, 0, sizeof *d);
    str_copy(d->label, sizeof d->label, label);
    str_copy(d->path, sizeof d->path, path);
    str_copy(d->icon, sizeof d->icon, icon);
    d->kind = kind;
    d->is_dir = is_dir;
}

static int entry_cmp(const void *a, const void *b)
{
    const DeskItem *x = a, *y = b;
    if (x->is_dir != y->is_dir) return y->is_dir - x->is_dir;
    return strcmp(x->label, y->label);
}

static void welcome(void);

void desktop_refresh(void)
{
    char sel[MAX_DESK][160];
    int nsel = 0;
    for (int i = 0; i < nitems; i++)
        if (items[i].selected) str_copy(sel[nsel++], sizeof sel[0], items[i].label);
    for (int i = 0; i < nitems; i++) free(items[i].app);
    nitems = 0;
    if (!cfg.show_desktop) {
        if (desk_fd >= 0) close(desk_fd), desk_fd = -1;
        desk_changed = false;
        desktop_redraw();
        return;
    }
    char trash[700];
    snprintf(trash, sizeof trash, "%s/Trash/files", xdg_data_home());
    DIR *t = opendir(trash);
    bool full_trash = false;
    if (t) {
        struct dirent *e;
        while ((e = readdir(t)))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) full_trash = true;
        closedir(t);
    }
    add_item(_("Computer"), "/", "computer", D_COMPUTER, true);
    add_item(user_name(), home_dir(), "home", D_HOME, true);
    add_item(_("Trash"), trash, full_trash ? "trash-full" : "trash", D_TRASH, true);
    int fixed = nitems;

    const char *desk = user_dir("DESKTOP");
    if (desk_fd >= 0) close(desk_fd);
    desk_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    char parent[1200];
    str_copy(parent, sizeof parent, desk);
    char *slash = strrchr(parent, '/');
    if (slash == parent) slash[1] = 0;
    else if (slash) *slash = 0;
    else str_copy(parent, sizeof parent, ".");
    uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB |
                    IN_DELETE_SELF | IN_MOVE_SELF;
    bool parent_watched = desk_fd >= 0 && inotify_add_watch(desk_fd, parent, mask) >= 0;
    bool desk_watched = desk_fd >= 0 && inotify_add_watch(desk_fd, desk, mask) >= 0;
    if (!desk_watched && (!parent_watched || errno != ENOENT)) {
        fprintf(stderr, "winlose-shell: cannot watch desktop folder %s\n", desk);
        if (desk_fd >= 0) close(desk_fd), desk_fd = -1;
    }
    desk_changed = false;
    DIR *d = opendir(desk);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char path[1400];
            snprintf(path, sizeof path, "%s/%s", desk, e->d_name);
            bool dir = dir_exists(path);
            add_item(e->d_name, path, "", D_ENTRY, dir);
            App app;
            if (nitems && is_shortcut(path) && apps_read(path, &app)) {
                DeskItem *item = &items[nitems - 1];
                str_copy(item->label, sizeof item->label, app.name);
                item->app = malloc(sizeof app);
                *item->app = app;
            }
        }
        closedir(d);
    }
    qsort(items + fixed, nitems - fixed, sizeof *items, entry_cmp);
    for (int i = 0; i < nitems; i++)
        for (int j = 0; j < nsel; j++)
            if (!strcmp(items[i].label, sel[j])) items[i].selected = true;
    place_items();
    welcome();
    desktop_redraw();
}

void desktop_redraw(void)
{
    for (Background *b = backgrounds; b; b = b->next) win_redraw(b->win);
}

void desktop_tick(void)
{
    if (!cfg.show_desktop) return;
    static long long clip_seen;
    long long stamp = fileclip_stamp();
    if (stamp != clip_seen) {
        clip_seen = stamp;
        desktop_redraw();
    }
    if (desk_changed && !renaming[0] && !move.active) {
        desk_changed = false;
        desktop_refresh();
    }
}

int desktop_fd(void) { return desk_fd; }

void desktop_pump(void)
{
    if (desk_fd < 0) return;
    char events[4096];
    for (;;) {
        ssize_t n = read(desk_fd, events, sizeof events);
        if (n > 0) {
            desk_changed = true;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN) {
            fprintf(stderr, "winlose-shell: desktop folder watch failed\n");
            close(desk_fd);
            desk_fd = -1;
            desk_changed = false;
        }
        break;
    }
}

static bool is_primary(const Background *b)
{
    const Background *p = backgrounds;
    while (p && p->next) p = p->next; // the first one created is at the tail
    return b == p;
}

static Rectangle band_rect(void)
{
    return (Rectangle){ fminf(band_start.x, band_end.x), fminf(band_start.y, band_end.y),
                        fabsf(band_end.x - band_start.x), fabsf(band_end.y - band_start.y) };
}

static void draw_label(const char *s, Rectangle cell, float y)
{
    // Two centred lines, white with a soft shadow as on Windows, so they read
    // on light and dark parts of the picture alike.
    float maxw = cell.width - 6;
    char one[160], two[160];
    int rest = gfx_break_name(FW_MEDIUM, 12, s, maxw, one, sizeof one);
    str_copy(two, sizeof two, s + rest);
    float x = cell.x + (cell.width - gfx_text_w(FW_MEDIUM, 12, one)) / 2;
    float x2 = cell.x + (cell.width - fminf(gfx_text_w(FW_MEDIUM, 12, two), maxw)) / 2;
    static const struct {
        signed char x, y;
        unsigned char a;
    } halo[] = { { 0, 1, 150 }, { 1, 1, 90 }, { -1, 1, 70 }, { 1, 0, 60 }, { -1, 0, 60 },
                 { 0, -1, 45 }, { 0, 2, 80 },  { 2, 1, 35 },  { -2, 1, 35 } };
    int n = (int)(sizeof halo / sizeof *halo);
    for (int i = 0; i <= n; i++) {
        bool ink = i == n;
        Color c = ink ? WHITE : gfx_rgba(0x000000, halo[i].a);
        float dx = ink ? 0 : halo[i].x, dy = ink ? 0 : halo[i].y;
        gfx_text(FW_MEDIUM, 12, x + dx, y + dy, c, one);
        if (two[0]) gfx_text_fit(FW_MEDIUM, 12, x2 + dx, y + 15 + dy, maxw, c, two);
    }
}

static void paint_label(Rectangle r, const void *data) { draw_label(data, r, r.y); }

static void draw_icon(const DeskItem *d, float x, float y, float size)
{
    if (d->app) apps_draw_icon(d->app, d->label, x, y, size);
    else if (d->kind == D_ENTRY) icons_draw_file(d->path, d->is_dir, x, y, size);
    else gfx_appicon(d->icon, x, y, size);
}

static void icon_cell(Background *b, int i)
{
    DeskItem *d = &items[i];
    d->cell = cell_rect(d->col, d->row);
    Rectangle cell = local_cell(b, d->cell);
    if (cell.x + cell.width < -CELL_W || cell.y + cell.height < -CELL_H ||
        cell.x > b->win->width + CELL_W || cell.y > b->win->height + CELL_H)
        return;
    Decor box = { .radius = 8, .hit = ID_ICON, .arg = i };
    float size = icon_sizes[cfg.desktop_icons].icon;
    if (d->selected) {
        box.fill = gfx_fade(T.accent, 0.32f);
        box.border = 1;
        box.line = gfx_fade(T.accent, 0.8f);
    } else if (ui_hot(&b->ui, ID_ICON, i)) {
        unsigned int tone = wallpaper_luma() > 0.6f ? 0x000000 : 0xffffff;
        box.fill = gfx_rgba(tone, 24);
        box.border = 1;
        box.line = gfx_rgba(tone, 34);
    }
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(CELL_W - 4), FIXED(CELL_H - 4) },
                               .padding = { 0, 0, 8, 0 }, .childAlignment.x = CENTER_X },
                   .floating = AT(cell.x, cell.y), .custom = lay_decor(box) }) {
        if (d->app) lay_app(d->app, d->label, size);
        else if (d->kind == D_ENTRY) lay_file_alpha(d->path, d->is_dir, size, fileclip_is_cut(d->path) ? 0.5f : 1);
        else lay_appicon(d->icon, size);
        lay_space(FIXED(0), FIXED(5));
        if (!renaming[0] || strcmp(renaming, d->path))
            lay_paint(GROW, FIXED(31), paint_label, d->label, strlen(d->label) + 1);
    }
}

// The folder or Trash under the pointer, for the icons being dragged.
static int drop_target(Background *b)
{
    bool files = false;
    for (int i = 0; i < nitems; i++) files |= items[i].selected && items[i].kind == D_ENTRY;
    for (int i = 0; files && i < nitems; i++) {
        const DeskItem *d = &items[i];
        Rectangle cell = local_cell(b, d->cell);
        if (d->selected || !CheckCollisionPointRec(move.at, cell)) continue;
        if (d->kind == D_TRASH || d->kind == D_HOME || (d->kind == D_ENTRY && d->is_dir && !d->app)) return i;
    }
    return -1;
}

// The dragged icons follow the pointer, with where a drop would take them.
static void draw_drag(Background *b)
{
    int t = drop_target(b);
    if (t >= 0) gfx_box(local_cell(b, items[t].cell), 8, gfx_fade(T.accent, 0.3f), 1, T.accent);
    float size = icon_sizes[cfg.desktop_icons].icon, a = gfx_alpha;
    gfx_alpha *= 0.6f;
    for (int i = 0; i < nitems; i++) {
        if (!items[i].selected) continue;
        Rectangle c = local_cell(b, items[i].cell);
        c.x += move.at.x - move.start.x;
        c.y += move.at.y - move.start.y;
        draw_icon(&items[i], c.x + (c.width - size) / 2, c.y + 8, size);
        draw_label(items[i].label, c, c.y + 8 + size + 5);
    }
    gfx_alpha = a;
    if (t < 0) return;
    char label[300];
    // i18n: what dropping the dragged icons on a folder would do
    snprintf(label, sizeof label, items[t].kind != D_TRASH && move.copy ? _("+ Copy to %s") : _("→ Move to %s"),
             items[t].label);
    float w = fminf(gfx_text_w(FW_REGULAR, 12, label) + 20, 260);
    Rectangle tip = { fminf(move.at.x + 14, b->win->width - w - 4), move.at.y + 18, w, 26 };
    gfx_shadow(tip, 4, 8, 2, gfx_fade(T.shadow, 0.6f));
    gfx_box(tip, 4, T.window, 1, T.stroke_strong);
    gfx_text_fit(FW_REGULAR, 12, tip.x + 10, tip.y + 7, w - 18, T.text, label);
}

static void bg_draw(Win *w)
{
    Background *b = w->user;
    bg_origin(b);
    bool primary = is_primary(b);
    if (b->output_name[0] == 0) {
        ShellOutput out;
        if (shell_output_for(b->win->output, &out)) str_copy(b->output_name, sizeof b->output_name, out.name);
    }
    bool show_wp = config_show_wallpaper_for(b->output_name);
    if (show_wp) {
        wallpaper_load(&b->wp, w->width, w->height, w->scale > 0 ? w->scale : 1, b->output_name, primary);
        wallpaper_draw(&b->wp, w->width, w->height);
    } else {
        if (b->wp.full.id) { wallpaper_unload(&b->wp); if (primary) gfx_set_backdrop((Texture2D){0}, 0, 0); }
        ClearBackground(cfg.dark ? (Color){ 16, 16, 16, 255 } : (Color){ 32, 32, 32, 255 });
    }
    ui_reset(&b->ui);
    ui_hit(&b->ui, (Rectangle){ 0, 0, (float)w->width, (float)w->height }, ID_DESK, 0);
    if (!cfg.show_desktop) return;
    if (primary) {
        ShellOutput outs[8];
        int n = shell_outputs(outs, 8);
        int minx = b->ox, miny = b->oy, maxx = b->ox + w->width, maxy = b->oy + w->height - TASKBAR_ZONE;
        for (int i = 0; i < n; i++) {
            if (outs[i].x < minx) minx = outs[i].x;
            if (outs[i].y < miny) miny = outs[i].y;
            if (outs[i].x + outs[i].w > maxx) maxx = outs[i].x + outs[i].w;
            int bottom = outs[i].y + outs[i].h - TASKBAR_ZONE;
            if (bottom > maxy) maxy = bottom;
        }
        desk_ox = minx;
        desk_oy = miny;
        rows = (maxy - miny - 16) / CELL_H;
        rows = rows < 1 ? 1 : rows > 40 ? 40 : rows;
        grid_cols = (maxx - minx - 16) / CELL_W;
        grid_cols = grid_cols < 1 ? 1 : grid_cols > 64 ? 64 : grid_cols;
        place_items();
    }

    lay_begin(&b->ui, (float)w->width, (float)w->height);
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(w->width), FIXED(w->height) } }) {
        for (int i = 0; i < nitems; i++) icon_cell(b, i);
    }
    int named = renaming[0] ? item_at_path(renaming) : -1;
    if (named >= 0) { // as wide as the name, within reason
        Rectangle c = local_cell(b, items[named].cell);
        float fw = fminf(fmaxf(CELL_W - 4, gfx_text_w(FW_REGULAR, 12, name_field.text) + 18), 240);
        float x = fmaxf(2, c.x + (c.width - fw) / 2), y = c.y + 8 + icon_sizes[cfg.desktop_icons].icon + 3;
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(fw), FIXED(22) }, .floating = AT(x, y) }) {
            lay_field(fw, 22, ID_NAME, (LayField){ .field = &name_field, .focused = true, .size = 12, .pad = 5 });
        }
    }
    if (banding) {
        Rectangle br = band_rect();
        Decor band = { .radius = 3, .fill = gfx_fade(T.accent, 0.22f), .border = 1, .line = T.accent };
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(br.width), FIXED(br.height) }, .floating = AT(br.x, br.y),
                       .custom = lay_decor(band) }) {}
    }
    lay_end();
    if (move.active) draw_drag(b);
}

static void open_item(int i)
{
    if (i < 0 || i >= nitems) return;
    if (items[i].kind == D_TRASH) spawn("exec winlose-app files trash:");
    else open_path(items[i].path);
}

enum {
    M_OPEN = 1, M_TERMINAL, M_TRASH_ITEM, M_EMPTY_TRASH, M_REFRESH, M_NEW_FOLDER, M_NEW_TEXT,
    M_WALLPAPER, M_DISPLAY, M_PERSONALIZE, M_DESK_TERMINAL, M_PROPERTIES, M_CHANGE_ICON, M_PIN,
    M_CUT, M_COPY, M_PASTE, M_RENAME, M_SORT,
    M_SMALL, M_MEDIUM, M_LARGE // in the order of cfg.desktop_icons
};

static void unique_path(char *out, size_t n, const char *dir, const char *stem, const char *ext)
{
    snprintf(out, n, "%s/%s%s", dir, stem, ext);
    for (int i = 2; file_exists(out) || dir_exists(out); i++) snprintf(out, n, "%s/%s (%d)%s", dir, stem, i, ext);
}

static void open_terminal_at(const char *dir)
{
    char q[1400], cmd[1500];
    shell_quote(q, sizeof q, dir);
    snprintf(cmd, sizeof cmd, "cd %s && exec winlose-terminal", q);
    spawn(cmd);
}

static void cycle_wallpaper(void)
{
    static const char *list[] = { "bloom-light.webp", "bloom-dark.webp", "morning-glass.webp", "night-glass.webp" };
    char cur[700];
    config_wallpaper_path(cur, sizeof cur);
    int next = 0;
    for (int i = 0; i < 4; i++)
        if (strstr(cur, list[i])) next = (i + 1) % 4;
    str_copy(cfg.wallpaper, sizeof cfg.wallpaper, list[next]);
    config_save();
    shell_reload();
}

static void start_rename(int i)
{
    if (i < 0 || i >= nitems || items[i].kind != D_ENTRY || items[i].app) return;
    DeskItem *d = &items[i];
    str_copy(renaming, sizeof renaming, d->path);
    tf_set(&name_field, d->label);
    const char *ext = strrchr(d->label, '.'); // like Explorer, keep a file's extension
    if (!d->is_dir && ext && ext != d->label) name_field.sel_len = name_field.cursor = (int)(ext - d->label);
    else name_field.select_all = true;
    desktop_redraw();
}

static void rename_failed(const char *why)
{
    note_add(0, _("Desktop"), "info", _("Couldn't rename"), why, 6000, false, false);
}

static void finish_rename(bool commit)
{
    if (!renaming[0]) return;
    char old[1024], to[1400];
    str_copy(old, sizeof old, renaming);
    renaming[0] = 0;
    const char *base = strrchr(old, '/'), *name = name_field.text;
    if (!base || !commit || !strcmp(base + 1, name)) {
        desktop_redraw();
        return;
    }
    snprintf(to, sizeof to, "%.*s/%s", (int)(base - old), old, name);
    bool renamed = false;
    if (!*name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, ".."))
        rename_failed(_("Names can't be empty or contain \"/\"."));
    else if (file_exists(to) || dir_exists(to)) rename_failed(_("An item with that name already exists."));
    else if (rename(old, to)) rename_failed(strerror(errno));
    else renamed = true;
    if (renamed) {
        int s = spot_find(old);
        if (s >= 0) str_copy(spots[s].key, sizeof spots[s].key, to);
    }
    desktop_refresh();
    int i = item_at_path(renamed ? to : old);
    for (int k = 0; k < nitems; k++) items[k].selected = k == i;
    key_item = i;
    if (renamed && nspots) spots_save();
}

static void clip(bool cut)
{
    char *paths[MAX_DESK];
    int n = 0;
    for (int k = 0; k < nitems; k++)
        if (items[k].selected && items[k].kind == D_ENTRY) paths[n++] = items[k].path;
    if (!n) return;
    fileclip_set(paths, n, cut);
    desktop_redraw();
}

// Puts an item's icon in the free cell nearest to (x, y).
static void place_near(int i, Vector2 at)
{
    if (i < 0 || at.x < 0) return;
    customize();
    unsigned char used[GRID_MAX] = { 0 };
    for (int k = 0; k < nitems; k++)
        if (k != i) used[items[k].col * rows + items[k].row] = 1;
    int col = (int)((at.x - 10) / CELL_W), row = (int)((at.y - 10) / CELL_H);
    col = col < 0 ? 0 : col >= grid_cols ? grid_cols - 1 : col;
    row = row < 0 ? 0 : row >= rows ? rows - 1 : row;
    nearest_free(used, &col, &row);
    spot_set(item_key(&items[i]), col, row);
    spots_save();
    items[i].col = col;
    items[i].row = row;
}

static void expect(const char *path)
{
    if (narriving < 64) str_copy(arriving[narriving++], sizeof arriving[0], path);
}

static void welcome(void)
{
    if (now_s() > arrive_until) narriving = 0;
    int left = 0;
    for (int a = 0; a < narriving; a++) {
        int i = item_at_path(arriving[a]);
        if (i < 0) {
            str_copy(arriving[left++], sizeof arriving[0], arriving[a]);
            continue;
        }
        items[i].selected = true;
        key_item = i;
        place_near(i, arrive_at);
    }
    narriving = left;
}

static bool has_picture_or_text(void)
{
    static const char *const types[] = { "image/png", "image/jpeg", "image/webp", "image/gif", "image/bmp",
                                         "text/plain;charset=utf-8", "UTF8_STRING", "text/plain" };
    for (int i = 0; i < (int)(sizeof types / sizeof *types); i++)
        if (wl_paste_offers(types[i])) return true;
    return false;
}

// A copied picture or text becomes a new file.
static void paste_data(const char *desk)
{
    static const struct {
        const char *mime, *stem, *ext;
    } kinds[] = {
        { "image/png", N_("Pasted image"), ".png" },   { "image/jpeg", N_("Pasted image"), ".jpg" },
        { "image/webp", N_("Pasted image"), ".webp" }, { "image/gif", N_("Pasted image"), ".gif" },
        { "image/bmp", N_("Pasted image"), ".bmp" },   { "text/plain;charset=utf-8", N_("Pasted text"), ".txt" },
        { "UTF8_STRING", N_("Pasted text"), ".txt" },  { "text/plain", N_("Pasted text"), ".txt" },
    };
    for (int i = 0; i < (int)(sizeof kinds / sizeof *kinds); i++) {
        if (!wl_paste_offers(kinds[i].mime)) continue;
        size_t len = 0;
        char *data = wl_paste_data(kinds[i].mime, &len), path[1400];
        unique_path(path, sizeof path, desk, _(kinds[i].stem), kinds[i].ext);
        FILE *f = data && len ? fopen(path, "wx") : NULL;
        bool ok = f && fwrite(data, 1, len, f) == len;
        ok = (f && !fclose(f)) && ok;
        if (ok) expect(path);
        else
            note_add(0, _("Desktop"), "info", _("Couldn't paste"), _("The clipboard contents couldn't be saved."), 6000,
                     false, false);
        free(data);
        return;
    }
}

// Copies (or, after a cut, moves) the files on the clipboard to the desktop,
// where the menu was opened if `at` is on screen.
static void paste(Vector2 at)
{
    char *const *paths;
    bool cut;
    int n = fileclip_paste(&paths, &cut);
    const char *desk = user_dir("DESKTOP");
    mkdir_p(desk);
    customize(); // what is there stays where it is
    for (int k = 0; k < nitems; k++) items[k].selected = false;
    narriving = 0;
    arrive_at = at;
    arrive_until = now_s() + 30;
    int refused = 0, missing = 0;
    for (int k = 0; k < n; k++) {
        struct stat st;
        char to[1600];
        if (lstat(paths[k], &st)) missing++;
        else if (file_transfer(paths[k], desk, cut, to, sizeof to) < 0) refused++;
        else expect(to);
    }
    if (n && cut && missing < n) fileclip_clear(), wl_copy_clear(); // a cut pastes once
    if (!n) paste_data(desk);
    if (refused)
        note_add(0, _("Desktop"), "info", _("Can't paste here"), _("A folder can't be pasted into itself."), 6000, false, false);
    else if (n && missing == n)
        note_add(0, _("Desktop"), "info", _("Couldn't paste"), _("The copied files are no longer there."), 6000, false, false);
    desktop_refresh();
}

static void menu_action(int id)
{
    int i = menu_item;
    char path[1400];
    switch (id) {
    case M_OPEN: open_item(i); break;
    case M_TERMINAL:
        if (i >= 0 && i < nitems) open_terminal_at(items[i].path);
        break;
    case M_TRASH_ITEM:
        for (int k = 0; k < nitems; k++)
            if (items[k].selected && items[k].kind == D_ENTRY) move_to_trash(items[k].path);
        desktop_refresh();
        break;
    case M_EMPTY_TRASH: {
        snprintf(path, sizeof path, "%s/Trash", xdg_data_home());
        remove_recursive(path);
        desktop_refresh();
        break;
    }
    case M_REFRESH: desktop_refresh(); break;
    case M_PIN:
        if (i >= 0 && i < nitems) {
            pins_load();
            PinItem it = pins_item_for_path(items[i].path);
            int kid, at = pins_find(it.kind, it.value, &kid);
            if (at >= 0) pins_remove(at, kid);
            else pins_add(it.kind, it.value, NULL);
            pins_save();
        }
        break;
    case M_NEW_FOLDER:
    case M_NEW_TEXT: {
        mkdir_p(user_dir("DESKTOP"));
        if (id == M_NEW_FOLDER) {
            unique_path(path, sizeof path, user_dir("DESKTOP"), _("New folder"), "");
            mkdir_p(path);
        } else {
            unique_path(path, sizeof path, user_dir("DESKTOP"), _("New text document"), ".txt");
            FILE *f = fopen(path, "w");
            if (f) fclose(f);
        }
        desktop_refresh();
        // It appears where the menu was, ready to be named.
        int k = item_at_path(path);
        place_near(k, new_at);
        for (int j = 0; j < nitems; j++) items[j].selected = j == k;
        key_item = k;
        start_rename(k);
        break;
    }
    case M_CUT: clip(true); break;
    case M_COPY: clip(false); break;
    case M_PASTE: paste(new_at); break;
    case M_RENAME: start_rename(i); break;
    case M_SORT:
        nspots = 0;
        spots_save();
        desktop_refresh();
        break;
    case M_WALLPAPER: cycle_wallpaper(); break;
    case M_DISPLAY: spawn("exec winlose-app settings system"); break;
    case M_PERSONALIZE: spawn("exec winlose-app settings personalization"); break;
    case M_DESK_TERMINAL: open_terminal_at(user_dir("DESKTOP")); break;
    case M_CHANGE_ICON:
        if (i >= 0 && i < nitems) {
            char key[1200];
            snprintf(key, sizeof key, "%s:%s", items[i].kind == D_ENTRY ? "folder" : "kind",
                     items[i].kind == D_ENTRY ? items[i].path : items[i].icon);
            icons_choose(key);
        }
        break;
    case M_SMALL:
    case M_MEDIUM:
    case M_LARGE:
        cfg.desktop_icons = id - M_SMALL;
        config_save();
        shell_reload();
        break;
    case M_PROPERTIES:
        if (i >= 0 && i < nitems) {
            struct stat st;
            char size[32] = "", body[700];
            if (stat(items[i].path, &st) == 0 && !S_ISDIR(st.st_mode)) format_size(st.st_size, size, sizeof size);
            int l = snprintf(body, sizeof body, "%s", items[i].path);
            if (size[0] && l < (int)sizeof body) {
                body[l++] = '\n';
                snprintf(body + l, sizeof body - l, _("Size: %s"), size);
            }
            note_add(0, _("Properties"), "info", items[i].label, body, 8000, false, false);
        }
        break;
    }
}

static void context_menu(float x, float y, int i)
{
    menu_item = i;
    new_at = i < 0 ? (Vector2){ x, y } : (Vector2){ -1, -1 };
    if (i >= 0) {
        DeskItem *d = &items[i];
        MenuItem m[16];
        int n = 0;
        m[n++] = (MenuItem){ _("Open"), "external", "Enter", M_OPEN };
        if (d->is_dir && d->kind != D_TRASH) m[n++] = (MenuItem){ _("Open in Terminal"), "terminal", NULL, M_TERMINAL };
        if (d->kind == D_ENTRY) {
            m[n++] = (MenuItem){ .separator = true };
            m[n++] = (MenuItem){ _("Cut"), "cut", "Ctrl+X", M_CUT };
            m[n++] = (MenuItem){ _("Copy"), "copy", "Ctrl+C", M_COPY };
            m[n++] = (MenuItem){ .separator = true };
            if (!d->app) m[n++] = (MenuItem){ _("Rename"), "rename", "F2", M_RENAME };
            m[n++] = (MenuItem){ _("Move to Trash"), "trash", "Del", M_TRASH_ITEM, .danger = true };
        }
        if (d->kind == D_TRASH) {
            m[n++] = (MenuItem){ .separator = true };
            m[n++] = (MenuItem){ _("Empty Trash"), "trash", NULL, M_EMPTY_TRASH,
                                 .disabled = !strcmp(d->icon, "trash"), .danger = true };
        }
        m[n++] = (MenuItem){ .separator = true };
        if (d->kind != D_TRASH) {
            pins_load();
            PinItem it = pins_item_for_path(d->path);
            m[n++] = pins_find(it.kind, it.value, NULL) >= 0
                         ? (MenuItem){ _("Unpin from Start"), "unpin", NULL, M_PIN }
                         : (MenuItem){ _("Pin to Start"), "pin", NULL, M_PIN };
        }
        if (d->kind != D_ENTRY || d->is_dir) m[n++] = (MenuItem){ _("Change icon…"), "image", NULL, M_CHANGE_ICON };
        m[n++] = (MenuItem){ _("Properties"), "info", NULL, M_PROPERTIES };
        popup_desktop_menu(x, y, m, n, menu_action);
    } else {
        int size = cfg.desktop_icons;
        MenuItem m[] = {
            { _("Large icons"), size == 2 ? "check" : NULL, NULL, M_LARGE },
            { _("Medium icons"), size == 1 ? "check" : NULL, NULL, M_MEDIUM },
            { _("Small icons"), size == 0 ? "check" : NULL, NULL, M_SMALL },
            { .separator = true },
            { _("Sort by name"), "sort", NULL, M_SORT },
            { _("Refresh"), "refresh", NULL, M_REFRESH },
            { .separator = true },
            { _("Paste"), "paste", "Ctrl+V", M_PASTE, .disabled = !fileclip_ready() && !has_picture_or_text() },
            { _("New folder"), "folder", NULL, M_NEW_FOLDER },
            { _("New text document"), "document", NULL, M_NEW_TEXT },
            { _("Open in Terminal"), "terminal", NULL, M_DESK_TERMINAL },
            { .separator = true },
            { _("Next wallpaper"), "image", NULL, M_WALLPAPER },
            { _("Display settings"), "monitor", NULL, M_DISPLAY },
            { _("Personalize"), "palette", NULL, M_PERSONALIZE },
        };
        popup_desktop_menu(x, y, m, sizeof m / sizeof m[0], menu_action);
    }
}

static void select_only(int i)
{
    for (int k = 0; k < nitems; k++) items[k].selected = k == i;
    key_item = i;
}

static void open_properties(int i)
{
    menu_item = i;
    menu_action(M_PROPERTIES);
}

// The icon next to `at` in the direction of an arrow key, or -1. With no
// icon given: the first one down the columns (dr > 0), else the last.
static int neighbour(int at, int dc, int dr)
{
    int best = -1, score = 1 << 30;
    for (int i = 0; i < nitems; i++) {
        if (at < 0) {
            int s = (items[i].col * rows + items[i].row) * (dr > 0 ? 1 : -1);
            if (s < score) score = s, best = i;
            continue;
        }
        int x = items[i].col - items[at].col, y = items[i].row - items[at].row;
        if (dc ? x * dc <= 0 : y * dr <= 0) continue;
        int s = dc ? abs(y) * 100 + abs(x) : abs(x) * 100 + abs(y);
        if (s < score) score = s, best = i;
    }
    return best;
}

// Explorer's desktop keys.
static void desktop_key(const Event *e)
{
    if (popup_kind() == POP_MENU) { // the desktop's own menu
        popup_key(e);
        return;
    }
    if (renaming[0]) {
        if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter || e->sym == XKB_KEY_Tab) finish_rename(true);
        else if (e->sym == XKB_KEY_Escape) finish_rename(false);
        else tf_key(&name_field, e);
        desktop_redraw();
        return;
    }
    bool ctrl = e->mods & MOD_CTRL, shift = e->mods & MOD_SHIFT, alt = e->mods & MOD_ALT;
    int at = key_item >= 0 && key_item < nitems && items[key_item].selected ? key_item : -1;
    for (int k = 0; at < 0 && k < nitems; k++)
        if (items[k].selected) at = k;
    int to = -1;
    switch (e->sym) {
    case XKB_KEY_Up: to = neighbour(at, 0, -1); break;
    case XKB_KEY_Down: to = neighbour(at, 0, 1); break;
    case XKB_KEY_Left: to = neighbour(at, -1, 0); break;
    case XKB_KEY_Right: to = neighbour(at, 1, 0); break;
    case XKB_KEY_Home: select_only(neighbour(-1, 0, 1)); break;
    case XKB_KEY_End: select_only(neighbour(-1, 0, -1)); break;
    case XKB_KEY_F2: start_rename(at); break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        if (alt && at >= 0) open_properties(at);
        for (int k = 0; !alt && k < nitems; k++)
            if (items[k].selected) open_item(k);
        break;
    case XKB_KEY_Delete:
        if (!shift && at >= 0) menu_action(M_TRASH_ITEM);
        break;
    case XKB_KEY_F5: desktop_refresh(); break;
    case XKB_KEY_Escape: select_only(-1); break;
    case XKB_KEY_Menu:
    case XKB_KEY_F10:
        if (e->sym == XKB_KEY_F10 && !shift) return;
        if (at < 0) context_menu(120, 40, -1);
        else context_menu(items[at].cell.x + items[at].cell.width / 2, items[at].cell.y + items[at].cell.height / 2, at);
        popup_menu_by_key();
        return;
    default:
        if (ctrl && e->sym == XKB_KEY_a)
            for (int k = 0; k < nitems; k++) items[k].selected = true;
        else if (ctrl && e->sym == XKB_KEY_c) clip(false);
        else if (ctrl && e->sym == XKB_KEY_x) clip(true);
        else if (ctrl && e->sym == XKB_KEY_v) paste((Vector2){ -1, -1 });
        else if (e->text[0] && e->text[0] != ' ') { // the next icon starting with that letter
            for (int k = 1; k <= nitems; k++) {
                int i = (at + k + nitems) % nitems;
                if (!strncasecmp(items[i].label, e->text, strlen(e->text))) {
                    select_only(i);
                    break;
                }
            }
        }
        break;
    }
    if (e->sym == XKB_KEY_Up || e->sym == XKB_KEY_Down || e->sym == XKB_KEY_Left || e->sym == XKB_KEY_Right)
        select_only(at < 0 ? 0 : to >= 0 && to < nitems ? to : at);
    desktop_redraw();
}

// Dropped on a folder or the Trash the files go there; anywhere else the
// icons move to the cells under them.
static void finish_drag(Background *b, const Event *e)
{
    move.active = move.armed = banding = false;
    move.at = (Vector2){ e->x, e->y };
    int t = drop_target(b);
    if (t >= 0 && items[t].kind == D_TRASH) {
        menu_action(M_TRASH_ITEM);
        return;
    }
    if (t >= 0) {
        char dir[1024];
        str_copy(dir, sizeof dir, items[t].kind == D_HOME ? home_dir() : items[t].path);
        for (int k = 0; k < nitems; k++)
            if (items[k].selected && items[k].kind == D_ENTRY)
                file_transfer(items[k].path, dir, !(e->mods & MOD_CTRL), NULL, 0);
        desktop_refresh();
        return;
    }
    int dc = (int)roundf((move.at.x - move.start.x) / CELL_W), dr = (int)roundf((move.at.y - move.start.y) / CELL_H);
    if (dc || dr) {
        customize();
        unsigned char used[GRID_MAX] = { 0 };
        for (int k = 0; k < nitems; k++)
            if (!items[k].selected) used[items[k].col * rows + items[k].row] = 1;
        for (int k = 0; k < nitems; k++) {
            if (!items[k].selected) continue;
            int c = items[k].col + dc, r = items[k].row + dr;
            c = c < 0 ? 0 : c >= grid_cols ? grid_cols - 1 : c;
            r = r < 0 ? 0 : r >= rows ? rows - 1 : r;
            nearest_free(used, &c, &r);
            used[c * rows + r] = 1;
            items[k].col = c;
            items[k].row = r;
            spot_set(item_key(&items[k]), c, r);
        }
        spots_save();
    }
    desktop_redraw();
}

static void bg_event(Win *w, const Event *e)
{
    Background *b = w->user;
    if (w && w->output) shell_set_active_output(w->output);
    if (e->type == EV_CONFIGURE) {
        if (is_primary(b)) {
            screen_width = w->width;
            screen_height = w->height;
        }
        return;
    }
    if (e->type == EV_CLOSE) {
        for (Background **pp = &backgrounds; *pp; pp = &(*pp)->next)
            if (*pp == b) {
                *pp = b->next;
                break;
            }
        wallpaper_unload(&b->wp);
        win_destroy(w);
        free(b);
        desktop_redraw();
        return;
    }
    if (e->type == EV_PRESS && popup_kind() != POP_NONE) popup_close();
    if (!cfg.show_desktop) return;
    if (e->type == EV_KEY) {
        if (nitems) desktop_key(e);
        return;
    }
    if (e->type == EV_FOCUS_OUT && renaming[0] && popup_kind() == POP_NONE) {
        finish_rename(true);
        return;
    }

    Hit h;
    UiResult r = ui_input(&b->ui, e, &h);
    int item = h.id == ID_ICON ? h.arg : -1;
    bool ctrl = e->mods & MOD_CTRL;

    if (move.armed && e->type == EV_MOTION) {
        move.at = (Vector2){ e->x, e->y };
        move.copy = ctrl;
        if (!move.active && hypotf(e->x - move.start.x, e->y - move.start.y) > 5) move.active = true;
        if (move.active) {
            win_redraw(w);
            return;
        }
    }
    if (e->type == EV_RELEASE && e->button == MOUSE_BTN_LEFT) {
        move.armed = false;
        if (move.active) {
            finish_drag(b, e);
            return;
        }
    }
    if ((r == UI_PRESS || r == UI_CONTEXT) && renaming[0]) {
        if (h.id == ID_NAME) return;
        char pressed[1024] = "";
        if (item >= 0) str_copy(pressed, sizeof pressed, item_key(&items[item]));
        finish_rename(true); // the icons may move in the list
        item = -1;
        for (int k = 0; pressed[0] && k < nitems; k++)
            if (!strcmp(item_key(&items[k]), pressed)) item = k;
    }

    if (r == UI_PRESS) {
        press_item = item;
        untoggle = -1;
        if (item >= 0) {
            key_item = item;
            if (ctrl && items[item].selected) untoggle = item; // on release: Ctrl may be dragging a copy
            else if (ctrl) items[item].selected = true;
            else if (!items[item].selected) {
                for (int i = 0; i < nitems; i++) items[i].selected = false;
                items[item].selected = true;
            }
        } else {
            if (!ctrl)
                for (int i = 0; i < nitems; i++) items[i].selected = false;
            banding = true;
            band_start = band_end = (Vector2){ e->x, e->y };
        }
        move.armed = item >= 0 && items[item].selected;
        move.start = move.at = (Vector2){ e->x, e->y };
        win_redraw(w);
    } else if (banding && (e->type == EV_MOTION)) {
        band_end = (Vector2){ e->x, e->y };
        Rectangle br = band_rect();
        for (int i = 0; i < nitems; i++)
            items[i].selected = CheckCollisionRecs(br, local_cell(b, items[i].cell)) && br.width + br.height > 4;
        win_redraw(w);
    } else if (e->type == EV_RELEASE && e->button == MOUSE_BTN_LEFT) {
        banding = false;
        if (r == UI_CLICK && item >= 0 && item == press_item) {
            if (untoggle == item) items[item].selected = false;
            if (!ctrl)
                for (int i = 0; i < nitems; i++) items[i].selected = i == item;
            if (e->clicks >= 2) open_item(item);
        }
        win_redraw(w);
    } else if (r == UI_CONTEXT) {
        if (item >= 0 && !items[item].selected)
            for (int i = 0; i < nitems; i++) items[i].selected = i == item;
        if (item < 0)
            for (int i = 0; i < nitems; i++) items[i].selected = false;
        win_redraw(w);
        context_menu(e->x, e->y, item);
    } else if (r == UI_CHANGED)
        win_redraw(w);
}

void desktop_remove_all(void)
{
    if (desk_fd >= 0) close(desk_fd), desk_fd = -1;
    desk_changed = false;
    while (backgrounds) {
        Background *b = backgrounds;
        backgrounds = b->next;
        wallpaper_unload(&b->wp);
        win_destroy(b->win);
        free(b);
    }
}

static bool any_wallpaper_enabled(void)
{
    if (cfg.show_wallpaper) return true;
    for (int i = 0; i < ndisplay_cfgs; i++)
        if (display_cfgs[i].show_wallpaper[0] && !strcmp(display_cfgs[i].show_wallpaper, "true")) return true;
    return false;
}

void desktop_add_output(struct wl_output *output)
{
    if (!any_wallpaper_enabled() && !cfg.show_desktop) return;
    for (Background *b = backgrounds; b; b = b->next)
        if (b->win->output == output) return;
    LayerDesc d = {
        .ns = "winlose-desktop",
        .layer = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
        .anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                  ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
        .exclusive_zone = -1, // no space reserved: windows go under it
        .keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND, // after a click, like Windows
        .output = output,
    };
    Win *w = win_layer(&d);
    if (!w) return;
    Background *b = calloc(1, sizeof *b);
    b->win = w;
    ShellOutput out;
    if (shell_output_for(output, &out)) str_copy(b->output_name, sizeof b->output_name, out.name);
    if (b->output_name[0]) config_display_get(b->output_name, true);
    b->next = backgrounds;
    backgrounds = b;
    w->user = b;
    w->draw = bg_draw;
    w->event = bg_event;
}
