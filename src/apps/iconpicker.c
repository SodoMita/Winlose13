// The icon chooser, after KDE's: the theme's icons by category, the bundled
// art, or any picture file. `winlose-app icons <key>` sets the icon for a key
// of icons.h; `winlose-app icons theme-file` installs a theme archive.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app.h"

#define CELL_W 96
#define CELL_H 84
#define PAD 16

enum { ID_TAB = 10, ID_ICON, ID_DEFAULT, ID_DONT, ID_APPLY, ID_FIND };
enum { TAB_ALL, TAB_APPS, TAB_PLACES, TAB_DEVICES, TAB_TYPES, TAB_ACTIONS, TAB_STATUS, TAB_BUNDLED, TAB_FILES,
       TAB_COUNT };

static const struct { const char *label; IconContext context; } tabs[TAB_COUNT] = {
    { N_("All"), ICON_ALL },      { N_("Apps"), ICON_APPS },           { N_("Places"), ICON_PLACES },
    { N_("Devices"), ICON_DEVICES }, { N_("File types"), ICON_MIMETYPES }, { N_("Actions"), ICON_ACTIONS },
    { N_("Status"), ICON_STATUS }, { "Winlose13" },                 { N_("Files…") },
};

static const char *const bundled[] = {
    "folder", "computer", "home", "drive", "trash", "trash-full", "file", "file-text", "file-code", "file-image",
    "file-audio", "file-video", "file-archive", "file-doc", "files", "notepad", "calc", "photos", "settings",
    "monitor", "terminal", "app", "start",
};

typedef struct {
    char *label, *value;
    bool folder;
} Item;

static char key[1300];
static bool install; // picking a theme archive instead of an icon
static Item *items;
static int nitems, capitems;
static int tab, sel = -1;
static float scroll, scroll_max, view_h;
static Smooth smooth;
static int cols = 1;
static TextField search;
static char folder[1200]; // what the Files tab shows
static int loading = 2;   // frames to show before the names are read, so the window appears at once

static void add(const char *label, const char *value, bool is_folder)
{
    if (nitems == capitems) items = realloc(items, (capitems = capitems * 2 + 128) * sizeof *items);
    items[nitems++] = (Item){ strdup(label), strdup(value), is_folder };
}

static bool ends_with(const char *name, const char *const *exts)
{
    const char *dot = strrchr(name, '.');
    for (; dot && *exts; exts++)
        if (!strcasecmp(dot + 1, *exts)) return true;
    return false;
}

static int item_cmp(const void *a, const void *b)
{
    const Item *x = a, *y = b;
    if (x->folder != y->folder) return y->folder - x->folder;
    return strcasecmp(x->label, y->label);
}

static void list_folder(void)
{
    static const char *const pictures[] = { "svg", "svgz", "png", "webp", "jpg", "jpeg", NULL };
    static const char *const archives[] = { "zip", "xz", "gz", "bz2", "zst", "tar", "tgz", "txz", NULL };
    if (strcmp(folder, "/") && !search.text[0]) {
        char up[1200];
        str_copy(up, sizeof up, folder);
        char *slash = strrchr(up, '/');
        if (slash) slash[slash == up] = 0;
        add(_("Up one folder"), up, true);
    }
    int first = nitems;
    DIR *d = opendir(folder);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.' || (search.text[0] && !str_icontains(e->d_name, search.text))) continue;
        char path[1500];
        snprintf(path, sizeof path, "%s%s%s", folder, strcmp(folder, "/") ? "/" : "", e->d_name);
        bool is_folder = dir_exists(path);
        if (is_folder || ends_with(e->d_name, install ? archives : pictures)) add(e->d_name, path, is_folder);
    }
    if (d) closedir(d);
    if (nitems > first) qsort(items + first, nitems - first, sizeof *items, item_cmp);
}

static void rebuild(void)
{
    for (int i = 0; i < nitems; i++) {
        free(items[i].label);
        free(items[i].value);
    }
    nitems = 0;
    if (tab == TAB_FILES)
        list_folder();
    else if (tab == TAB_BUNDLED)
        for (size_t i = 0; i < sizeof bundled / sizeof *bundled; i++) {
            char value[80], label[64], k[80];
            snprintf(k, sizeof k, "kind:%s", bundled[i]);
            icons_label(k, label, sizeof label);
            snprintf(value, sizeof value, "winlose:%s", bundled[i]);
            if (!search.text[0] || str_icontains(label, search.text) || str_icontains(bundled[i], search.text))
                add(label, value, false);
        }
    else {
        const char *const *names;
        int n = icons_names(tabs[tab].context, &names);
        for (int i = 0; i < n; i++)
            if (!search.text[0] || str_icontains(names[i], search.text)) add(names[i], names[i], false);
    }
    sel = -1;
    scroll = 0;
}

static void go(const char *path)
{
    str_copy(folder, sizeof folder, path);
    tf_set(&search, "");
    rebuild();
}

static void choose(const char *value) // NULL: back to the default
{
    if (!icons_set_custom(key, value)) {
        app_alert(_("Could not save"), _("The choice could not be written to the settings folder."));
        return;
    }
    shell_send("reload");
    app_quit();
}

static void install_theme(const char *path)
{
    char message[600], id[64];
    if (!icons_install(path, message, sizeof message, id, sizeof id)) {
        app_alert(_("Could not install the theme"), message);
        return;
    }
    str_copy(cfg.icon_theme, sizeof cfg.icon_theme, id);
    config_save();
    shell_send("reload");
    app_notice(_("Theme installed and in use"), message, _("Done"), app_quit);
}

static void apply(void)
{
    if (sel < 0 || sel >= nitems) return;
    if (items[sel].folder) {
        char path[1500];
        str_copy(path, sizeof path, items[sel].value);
        go(path);
    } else if (install)
        install_theme(items[sel].value);
    else
        choose(items[sel].value);
}

static void reveal(void)
{
    float y = (float)(sel / cols) * CELL_H;
    if (y < scroll) scroll = y;
    if (y + CELL_H > scroll + view_h) scroll = y + CELL_H - view_h;
}

/* ---------------------------------------------------------------- drawing */

static void paint_item(Rectangle r, const void *data)
{
    const Item *it = &items[*(const int *)data];
    if (it->folder) gfx_appicon("folder", r.x, r.y, r.width);
    else if (install) gfx_appicon("file-archive", r.x, r.y, r.width);
    else if (!icons_draw_named(it->value, r.x, r.y, r.width)) gfx_letter_icon(it->label, r.x, r.y, r.width);
}

static void paint_preview(Rectangle r, const void *data)
{
    (void)data;
    if (install) gfx_appicon("file-archive", r.x, r.y, r.width);
    else if (sel >= 0 && sel < nitems && !items[sel].folder) icons_draw_named(items[sel].value, r.x, r.y, r.width);
    else icons_draw_key(key, r.x, r.y, r.width);
}

static void cell(Ui *u, int i)
{
    Decor box = { .radius = 6, .hit = ID_ICON, .arg = i, .fill = ui_hot(u, ID_ICON, i) ? T.subtle : BLANK };
    if (i == sel) {
        box.fill = gfx_fade(T.accent, 0.18f);
        box.border = 1;
        box.line = T.accent;
    }
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(CELL_W - 4), FIXED(CELL_H - 4) },
                               .padding = { 4, 4, 10, 0 }, .childGap = 8, .childAlignment.x = CENTER_X },
                   .custom = lay_decor(box) }) {
        lay_paint(FIXED(40), FIXED(40), paint_item, &i, sizeof i);
        lay_label_center(FW_REGULAR, 11, T.text, items[i].label);
    }
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height, inner = fmaxf(100, W - 2 * PAD);
    char title[200], name[160], sub[1300];
    if (install) {
        str_copy(title, sizeof title, _("Add an icon theme"));
        str_copy(sub, sizeof sub, _("Choose a .tar.xz, .tar.gz or .zip archive of an icon theme"));
    } else {
        icons_label(key, name, sizeof name);
        snprintf(title, sizeof title, _("Icon for %s"), name);
        const char *custom = icons_custom(key);
        if (sel >= 0 && sel < nitems && !items[sel].folder) snprintf(sub, sizeof sub, "%s", items[sel].value);
        else if (custom && strcmp(custom, ".directory")) snprintf(sub, sizeof sub, _("Now: %s"), custom);
        else str_copy(sub, sizeof sub, custom ? _("Now: your own choice") : _("Now: the default"));
    }
    bool tabbed = !install;
    float head = PAD + 52 + 10 + 34 + 10 + (tabbed ? 30 + 8 : 20), foot = 64;
    view_h = fmaxf(CELL_H, H - head - foot);
    cols = (int)(inner / CELL_W);
    if (cols < 1) cols = 1;
    if (loading && !--loading) rebuild();
    int rows = (nitems + cols - 1) / cols;
    scroll_max = fmaxf(0, (float)rows * CELL_H - view_h);
    if (smooth_step(&smooth, &scroll, scroll_max)) app_redraw();
    scroll = fmaxf(0, fminf(scroll, scroll_max));

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) }, .padding = { PAD, PAD, PAD, 0 } } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(inner), FIXED(52) }, .childGap = 14, .childAlignment.y = CENTER_Y } }) {
            lay_paint(FIXED(48), FIXED(48), paint_preview, NULL, 0);
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(inner - 62), FIT }, .childGap = 7 } }) {
                lay_label(FW_SEMIBOLD, 17, T.text, title);
                lay_label(FW_REGULAR, 12, T.text2, sub);
            }
        }
        lay_space(FIXED(0), FIXED(10));
        const char *hint = tab == TAB_FILES ? _("Search this folder") : _("Search icons");
        lay_field(inner, 34, ID_FIND, (LayField){ .field = &search, .placeholder = hint, .focused = true,
                                                  .size = 13.5f, .pad = 34, .glyph = "search", .glyph_x = 11 });
        lay_space(FIXED(0), FIXED(10));
        if (tabbed) {
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(inner), FIXED(30) }, .childGap = 2 },
                           .clip = { .horizontal = true } }) {
                for (int t = 0; t < TAB_COUNT; t++) {
                    Decor bg = { .radius = 4, .hit = ID_TAB, .arg = t,
                                 .fill = t == tab ? T.accent : ui_hot(u, ID_TAB, t) ? T.subtle : BLANK };
                    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(gfx_text_w(FW_REGULAR, 12.5f, _(tabs[t].label)) + 20), FIXED(28) },
                                               .childAlignment.y = CENTER_Y },
                                   .custom = lay_decor(bg) }) {
                        lay_label_center(FW_REGULAR, 12.5f, t == tab ? T.on_accent : T.text, _(tabs[t].label));
                    }
                }
            }
            lay_space(FIXED(0), FIXED(8));
        } else {
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(inner), FIXED(20) } }) { lay_label(FW_REGULAR, 12, T.text2, folder); }
        }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(inner), FIXED(view_h) } },
                       .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
            int first = (int)(scroll / CELL_H);
            lay_space(FIXED(0), FIXED(first * CELL_H));
            for (int r = first; r < rows && r * CELL_H - scroll < view_h; r++)
                CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(CELL_H) }, .childGap = 4 } }) {
                    for (int i = r * cols; i < nitems && i < (r + 1) * cols; i++) cell(u, i);
                }
            if (!nitems)
                lay_label_center(FW_REGULAR, 13, T.text2, loading ? _("Loading icons…")
                                                          : tab != TAB_FILES ? _("No icons match")
                                                          : search.text[0] ? _("Nothing here matches your search")
                                                          : install ? _("No theme archives here") : _("No pictures here"));
        }
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(inner), FIXED(foot) }, .childGap = 8, .childAlignment.y = CENTER_Y } }) {
            if (!install && icons_custom(key)) lay_button(fmaxf(130, ceilf(gfx_text_w(FW_MEDIUM, 13, _("Use the default"))) + 24), 32, ID_DEFAULT, 0,
                       _("Use the default"), NULL, false);
            if (tab == TAB_FILES && !install) lay_label(FW_REGULAR, 12, T.text2, folder);
            lay_space(GROW, FIXED(0));
            lay_button(96, 32, ID_DONT, 0, _("Cancel"), NULL, false);
            lay_button(110, 32, ID_APPLY, 0, install ? _("Install") : _("Apply"), NULL, true);
        }
    }
    lay_end();
    ui_scrollbar((Rectangle){ PAD, head, inner + 8, view_h }, (float)rows * CELL_H, scroll);
    if (loading) app_redraw();
}

/* ---------------------------------------------------------------- input */

static void click(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_TAB:
        tab = h->arg;
        rebuild();
        break;
    case ID_ICON:
        sel = h->arg;
        if (e->clicks >= 2) apply();
        break;
    case ID_DEFAULT: choose(NULL); break;
    case ID_DONT: app_quit(); break;
    case ID_APPLY: apply(); break;
    }
}

static bool key_press(const Event *e)
{
    int step = 0;
    switch (e->sym) {
    case XKB_KEY_Escape:
        if (!search.text[0]) app_quit();
        else {
            tf_set(&search, "");
            rebuild();
        }
        return true;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        if (sel < 0 && nitems) sel = 0;
        apply();
        return true;
    case XKB_KEY_Left: step = -1; break;
    case XKB_KEY_Right: step = 1; break;
    case XKB_KEY_Up: step = -cols; break;
    case XKB_KEY_Down: step = cols; break;
    case XKB_KEY_Page_Up: step = -cols * (int)(view_h / CELL_H); break;
    case XKB_KEY_Page_Down: step = cols * (int)(view_h / CELL_H); break;
    case XKB_KEY_BackSpace:
        if (tab == TAB_FILES && !search.text[0] && nitems && items[0].folder && !strcmp(items[0].label, _("Up one folder"))) {
            sel = 0;
            apply();
            return true;
        }
        break;
    }
    if (step) {
        if (nitems) {
            sel = sel < 0 ? 0 : sel + step < 0 ? sel : sel + step >= nitems ? nitems - 1 : sel + step;
            reveal();
        }
        return true;
    }
    char before[sizeof search.text];
    str_copy(before, sizeof before, search.text);
    if (!tf_key(&search, e)) return false;
    if (strcmp(before, search.text)) {
        rebuild();
        sel = nitems && search.text[0] ? 0 : -1;
    }
    return true;
}

static void scroll_view(const Event *e) { smooth_event(&smooth, &scroll, e, scroll_max); }

static void init(int argc, char **argv)
{
    str_copy(key, sizeof key, argc > 0 ? argv[0] : "kind:folder");
    install = !strcmp(key, "theme-file");
    apps_scan(); // names and icons of applications
    const char *kind = !strncmp(key, "kind:", 5) ? key + 5 : NULL;
    bool app_kind = kind && (!strcmp(kind, "files") || !strcmp(kind, "notepad") || !strcmp(kind, "calc") ||
                             !strcmp(kind, "photos") || !strcmp(kind, "settings") || !strcmp(kind, "monitor") ||
                             !strcmp(kind, "terminal") || !strcmp(kind, "app") || !strcmp(kind, "start"));
    if (install) {
        tab = TAB_FILES;
        str_copy(folder, sizeof folder, user_dir("DOWNLOAD"));
        app_set_title(_("Add an icon theme"));
    } else {
        tab = !strncmp(key, "app:", 4) || app_kind ? TAB_APPS
              : !icons_themed()                     ? TAB_BUNDLED
              : kind && !strncmp(kind, "file", 4)   ? TAB_TYPES
                                                    : TAB_PLACES;
        str_copy(folder, sizeof folder, user_dir("PICTURES"));
    }
    if (!dir_exists(folder)) str_copy(folder, sizeof folder, home_dir());
}

const AppDef icons_app = {
    .name = "icons", .title = N_("Change icon"), .shares = "settings", .width = 720, .height = 580, .init = init,
    .draw = draw, .click = click, .key = key_press, .scroll = scroll_view,
};
