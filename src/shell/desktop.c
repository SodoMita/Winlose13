// Background layer: wallpaper on every output, icons on the primary one.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "shell.h"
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
} DeskItem;

typedef struct Background {
    Win *win;
    Ui ui;
    struct Background *next;
} Background;

static Background *backgrounds;
static DeskItem items[MAX_DESK];
static int nitems;
static time_t desk_mtime;
static bool banding;
static Vector2 band_start, band_end;
static int press_item = -1;
static int menu_item = -1;
static int key_item = -1, rows = 1; // where the arrow keys are; icons per column

enum { ID_ICON = 100, ID_DESK };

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

void desktop_refresh(void)
{
    char sel[MAX_DESK][160];
    int nsel = 0;
    for (int i = 0; i < nitems; i++)
        if (items[i].selected) str_copy(sel[nsel++], sizeof sel[0], items[i].label);
    for (int i = 0; i < nitems; i++) free(items[i].app);
    nitems = 0;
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
    add_item("Computer", "/", "computer", D_COMPUTER, true);
    add_item(user_name(), home_dir(), "home", D_HOME, true);
    add_item("Trash", trash, full_trash ? "trash-full" : "trash", D_TRASH, true);
    int fixed = nitems;

    const char *desk = user_dir("DESKTOP");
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
    struct stat st;
    desk_mtime = stat(desk, &st) == 0 ? st.st_mtime : 0;
    desktop_redraw();
}

void desktop_redraw(void)
{
    for (Background *b = backgrounds; b; b = b->next) win_redraw(b->win);
}

void desktop_tick(void)
{
    struct stat st;
    if (stat(user_dir("DESKTOP"), &st) == 0 && st.st_mtime != desk_mtime) desktop_refresh();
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
    // Two centred lines with a soft shadow so labels stay readable on any image.
    float maxw = cell.width - 6;
    char one[160], two[160];
    int rest = gfx_break_name(FW_MEDIUM, 12, s, maxw, one, sizeof one);
    str_copy(two, sizeof two, s + rest);
    bool bright = wallpaper_luma() > 0.6f;
    Color ink = bright ? gfx_rgb(0x1B1B1B) : WHITE;
    Color shadow = bright ? gfx_rgba(0xffffff, 170) : gfx_rgba(0x000000, 170);
    float w1 = gfx_text_w(FW_MEDIUM, 12, one);
    float x = cell.x + (cell.width - w1) / 2;
    gfx_text(FW_MEDIUM, 12, x, y + 1, shadow, one);
    gfx_text(FW_MEDIUM, 12, x, y, ink, one);
    if (two[0]) {
        float w2 = fminf(gfx_text_w(FW_MEDIUM, 12, two), maxw);
        float x2 = cell.x + (cell.width - w2) / 2;
        gfx_text_fit(FW_MEDIUM, 12, x2, y + 16, maxw, shadow, two);
        gfx_text_fit(FW_MEDIUM, 12, x2, y + 15, maxw, ink, two);
    }
}

static void paint_label(Rectangle r, const void *data) { draw_label(data, r, r.y); }

static void icon_cell(Background *b, int i)
{
    DeskItem *d = &items[i];
    Decor box = { .radius = 8, .hit = ID_ICON, .arg = i, .out = &d->cell };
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
                   .custom = lay_decor(box) }) {
        if (d->app) lay_app(d->app, d->label, icon_sizes[cfg.desktop_icons].icon);
        else if (d->kind == D_ENTRY) lay_file(d->path, d->is_dir, icon_sizes[cfg.desktop_icons].icon);
        else lay_appicon(d->icon, icon_sizes[cfg.desktop_icons].icon);
        lay_space(FIXED(0), FIXED(5));
        lay_paint(GROW, FIXED(31), paint_label, d->label, strlen(d->label) + 1);
    }
}

static void bg_draw(Win *w)
{
    Background *b = w->user;
    wallpaper_draw(w->width, w->height);
    ui_reset(&b->ui);
    ui_hit(&b->ui, (Rectangle){ 0, 0, (float)w->width, (float)w->height }, ID_DESK, 0);
    if (!is_primary(b)) return;
    rows = (w->height - TASKBAR_ZONE - 16) / CELL_H;
    if (rows < 1) rows = 1;
    for (int i = 0; i < nitems; i++) items[i].cell = (Rectangle){ 0 };

    lay_begin(&b->ui, (float)w->width, (float)w->height);
    CLAY_AUTO_ID({ .layout = { .padding = { 10, 0, 10, 0 }, .childGap = 4 } }) { // icons fill columns
        for (int first = 0; first < nitems; first += rows)
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .childGap = 4 } }) {
                for (int i = first; i < first + rows && i < nitems; i++) icon_cell(b, i);
            }
    }
    if (banding) {
        Rectangle br = band_rect();
        Decor band = { .radius = 3, .fill = gfx_fade(T.accent, 0.22f), .border = 1, .line = T.accent };
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(br.width), FIXED(br.height) }, .floating = AT(br.x, br.y),
                       .custom = lay_decor(band) }) {}
    }
    lay_end();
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
        mkdir_p(user_dir("DESKTOP"));
        unique_path(path, sizeof path, user_dir("DESKTOP"), "New folder", "");
        mkdir_p(path);
        desktop_refresh();
        break;
    case M_NEW_TEXT: {
        mkdir_p(user_dir("DESKTOP"));
        unique_path(path, sizeof path, user_dir("DESKTOP"), "New text document", ".txt");
        FILE *f = fopen(path, "w");
        if (f) fclose(f);
        desktop_refresh();
        break;
    }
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
            snprintf(body, sizeof body, "%s%s%s", items[i].path, size[0] ? "\nSize: " : "", size);
            note_add(0, "Properties", "info", items[i].label, body, 8000, false, false);
        }
        break;
    }
}

static void context_menu(float x, float y, int i)
{
    menu_item = i;
    if (i >= 0) {
        DeskItem *d = &items[i];
        MenuItem m[10];
        int n = 0;
        m[n++] = (MenuItem){ "Open", "external", "Enter", M_OPEN };
        if (d->is_dir && d->kind != D_TRASH) m[n++] = (MenuItem){ "Open in Terminal", "terminal", NULL, M_TERMINAL };
        if (d->kind == D_ENTRY) {
            m[n++] = (MenuItem){ .separator = true };
            m[n++] = (MenuItem){ "Move to Trash", "trash", NULL, M_TRASH_ITEM, .danger = true };
        }
        if (d->kind == D_TRASH) {
            m[n++] = (MenuItem){ .separator = true };
            m[n++] = (MenuItem){ "Empty Trash", "trash", NULL, M_EMPTY_TRASH,
                                 .disabled = !strcmp(d->icon, "trash"), .danger = true };
        }
        m[n++] = (MenuItem){ .separator = true };
        if (d->kind != D_TRASH) {
            pins_load();
            PinItem it = pins_item_for_path(d->path);
            m[n++] = pins_find(it.kind, it.value, NULL) >= 0
                         ? (MenuItem){ "Unpin from Start", "unpin", NULL, M_PIN }
                         : (MenuItem){ "Pin to Start", "pin", NULL, M_PIN };
        }
        if (d->kind != D_ENTRY || d->is_dir) m[n++] = (MenuItem){ "Change icon…", "image", NULL, M_CHANGE_ICON };
        m[n++] = (MenuItem){ "Properties", "info", NULL, M_PROPERTIES };
        popup_desktop_menu(x, y, m, n, menu_action);
    } else {
        int size = cfg.desktop_icons;
        MenuItem m[] = {
            { "Large icons", size == 2 ? "check" : NULL, NULL, M_LARGE },
            { "Medium icons", size == 1 ? "check" : NULL, NULL, M_MEDIUM },
            { "Small icons", size == 0 ? "check" : NULL, NULL, M_SMALL },
            { .separator = true },
            { "Refresh", "refresh", NULL, M_REFRESH },
            { .separator = true },
            { "New folder", "folder", NULL, M_NEW_FOLDER },
            { "New text document", "document", NULL, M_NEW_TEXT },
            { "Open in Terminal", "terminal", NULL, M_DESK_TERMINAL },
            { .separator = true },
            { "Next wallpaper", "image", NULL, M_WALLPAPER },
            { "Display settings", "monitor", NULL, M_DISPLAY },
            { "Personalize", "palette", NULL, M_PERSONALIZE },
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

// Explorer's desktop keys; icons run down columns.
static void desktop_key(const Event *e)
{
    if (popup_kind() == POP_MENU) { // the desktop's own menu
        popup_key(e);
        return;
    }
    bool ctrl = e->mods & MOD_CTRL, shift = e->mods & MOD_SHIFT, alt = e->mods & MOD_ALT;
    int at = key_item >= 0 && key_item < nitems && items[key_item].selected ? key_item : -1;
    for (int k = 0; at < 0 && k < nitems; k++)
        if (items[k].selected) at = k;
    int to = -1;
    switch (e->sym) {
    case XKB_KEY_Up: to = at - 1; break;
    case XKB_KEY_Down: to = at + 1; break;
    case XKB_KEY_Left: to = at - rows; break;
    case XKB_KEY_Right: to = at + rows; break;
    case XKB_KEY_Home: select_only(0); break;
    case XKB_KEY_End: select_only(nitems - 1); break;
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

static void bg_event(Win *w, const Event *e)
{
    Background *b = w->user;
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
        win_destroy(w);
        free(b);
        desktop_redraw();
        return;
    }
    if (e->type == EV_PRESS && popup_kind() != POP_NONE) popup_close();
    if (e->type == EV_KEY) {
        if (nitems) desktop_key(e);
        return;
    }

    Hit h;
    UiResult r = ui_input(&b->ui, e, &h);
    int item = h.id == ID_ICON ? h.arg : -1;
    bool ctrl = e->mods & MOD_CTRL;

    if (r == UI_PRESS) {
        press_item = item;
        if (item >= 0) {
            key_item = item;
            if (ctrl) items[item].selected = !items[item].selected;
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
        win_redraw(w);
    } else if (banding && (e->type == EV_MOTION)) {
        band_end = (Vector2){ e->x, e->y };
        Rectangle br = band_rect();
        for (int i = 0; i < nitems; i++)
            items[i].selected = CheckCollisionRecs(br, items[i].cell) && br.width + br.height > 4;
        win_redraw(w);
    } else if (e->type == EV_RELEASE && e->button == MOUSE_BTN_LEFT) {
        banding = false;
        if (r == UI_CLICK && item >= 0 && item == press_item) {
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

void desktop_add_output(struct wl_output *output)
{
    LayerDesc d = {
        .ns = "winlose-desktop",
        .layer = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
        .anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                  ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
        .exclusive_zone = -1,
        .keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND, // after a click, like Windows
        .output = output,
    };
    Win *w = win_layer(&d);
    if (!w) return;
    Background *b = calloc(1, sizeof *b);
    b->win = w;
    b->next = backgrounds;
    backgrounds = b;
    w->user = b;
    w->draw = bg_draw;
    w->event = bg_event;
}
