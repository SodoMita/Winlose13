// File manager: sidebar, breadcrumbs, grid/list views, search, clipboard,
// rename, trash and restore.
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
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "../fileclip.h"
#include "../mimetypes.h"
#include "../pins.h"

#define TRASH "trash:"
#define TOOL_H 50
#define CMD_H 42
#define SIDE_W 188
#define STATUS_H 28

typedef struct {
    char name[256];
    char path[1400];
    char original[1200];    // trash view: where it came from
    long long size, mtime;
    bool is_dir, selected;
    bool kept;              // selected before a Ctrl+drag rectangle
} Entry;

enum {
    ID_BACK = 10, ID_FWD, ID_UP, ID_RELOAD, ID_CRUMB, ID_PATH, ID_SEARCH, ID_NEW, ID_CUT, ID_COPY, ID_PASTE,
    ID_RENAME, ID_DELETE, ID_VIEW, ID_SORT_MENU, ID_RESTORE, ID_EMPTY, ID_PLACE, ID_ITEM, ID_CONTENT, ID_SORT,
    ID_RENAME_FIELD, ID_PICK_CANCEL, ID_PICK_OK, ID_PICK_NAME,
    ID_OW_SCRIM, ID_OW_PANEL, ID_OW_APP, ID_OW_MORE, ID_OW_BROWSE, ID_OW_ONCE, ID_OW_ALWAYS, ID_OW_CANCEL
};

enum {
    M_OPEN = 1, M_TERMINAL, M_EDIT, M_CUT, M_COPY, M_PASTE, M_RENAME, M_TRASH, M_DELETE, M_PROPS, M_NEW_FOLDER,
    M_NEW_FILE, M_SELECT_ALL, M_HIDDEN, M_REFRESH, M_RESTORE, M_EMPTY,
    M_SORT_NAME, M_SORT_DATE, M_SORT_SIZE, M_ICONS, M_DETAILS, M_CHANGE_ICON, M_PIN, M_OPEN_WITH,
    M_OW_APP = 100 // 100..103: quick "Open with <app>" menu entries
};

static Entry *entries;
static int nentries, cap;
static int *shown;          // indices that pass the search filter
static int nshown;

static char cwd[1200];
static char *back[64], *fwd[64];
static int nback, nfwd;

static bool list_view, show_hidden, search_focus;
static TextField search;
static float scroll, scroll_max, side_scroll, side_max;
static Smooth smooth, side_smooth;
static int anchor = -1, cursor = -1; // the fixed and the moving end of a Shift selection
static int cols = 1, sort_key;       // 0 name, 1 date, 2 size
static int directory_watch = -1;
static char typed[64];
static double typed_at;
static bool directory_changed;

static char crumb_paths[16][1200];

static char renaming[256]; // the item being renamed in place
static TextField rename_field;

static struct {
    bool armed, dragging; // the selected items
    bool band;            // or a selection rectangle
    bool copy;            // Ctrl held: drop copies
    int untoggle;         // Ctrl pressed on a selected item: unselect on release
    Vector2 start, at;
    float start_scroll;   // so the rectangle stays put while scrolling
} pull = { .untoggle = -1 };

// File chooser mode (xdg-desktop-portal / file dialogs): pick a path and write it out.
static struct {
    bool active, save, directory, multiple;
    char out[1400];
    TextField name;         // save name
} chooser;
static bool chooser_name_focus;

// Windows 11's "How do you want to open this file?" dialog.
static struct {
    bool active, more;
    char path[1400];
    char ext[32];
    App apps[64];
    int n, sel;
    float scroll, scroll_max;
    Smooth smooth;
} openwith;
static App ow_menu_apps[4];

static void openwith_open(const char *path);
static void openwith_close(void);
static void openwith_choose(bool set_default);
static void openwith_fill(bool more);
static void openwith_custom(const char *cmd);
static void draw_openwith(Ui *u, float W, float H);

static float chooser_bar_h(void) { return chooser.active ? 46 : 0; }

/* ---------------------------------------------------------------- model */

static bool in_trash(void) { return !strcmp(cwd, TRASH); }

static void trash_dirs(char *files, char *info, size_t n)
{
    snprintf(files, n, "%s/Trash/files", xdg_data_home());
    snprintf(info, n, "%s/Trash/info", xdg_data_home());
}

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        unsigned v;
        if (*s == '%' && sscanf(s + 1, "%2x", &v) == 1) {
            *o++ = (char)v;
            s += 2;
        } else
            *o++ = *s;
    }
    *o = 0;
}

static int compare(const void *a, const void *b)
{
    const Entry *x = a, *y = b;
    if (x->is_dir != y->is_dir) return y->is_dir - x->is_dir;
    if (sort_key == 1 && x->mtime != y->mtime) return x->mtime < y->mtime ? 1 : -1;
    if (sort_key == 2 && x->size != y->size) return x->size < y->size ? 1 : -1;
    return strcasecmp(x->name, y->name);
}

static void filter(void)
{
    free(shown);
    shown = malloc(sizeof *shown * (nentries ? nentries : 1));
    nshown = 0;
    for (int i = 0; i < nentries; i++) {
        if (search.text[0] && !str_icontains(entries[i].name, search.text)) {
            entries[i].selected = false;
            continue;
        }
        shown[nshown++] = i;
    }
}

static void scan(void)
{
    // Keep the selection across refreshes.
    char **keep = NULL;
    int nkeep = 0;
    for (int i = 0; i < nentries; i++)
        if (entries[i].selected) {
            keep = realloc(keep, sizeof *keep * (nkeep + 1));
            keep[nkeep++] = strdup(entries[i].name);
        }
    nentries = 0;
    char files[1200], info[1200];
    trash_dirs(files, info, sizeof files);
    const char *dir = in_trash() ? files : cwd;
    if (directory_watch >= 0) close(directory_watch);
    directory_watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB |
                    IN_DELETE_SELF | IN_MOVE_SELF;
    if (directory_watch < 0) {
        fprintf(stderr, "winlose-files: cannot initialize folder watch\n");
    } else if (inotify_add_watch(directory_watch, dir, mask) < 0) {
        fprintf(stderr, "winlose-files: cannot watch folder %s\n", dir);
        close(directory_watch);
        directory_watch = -1;
    }
    if (directory_watch >= 0 && in_trash() && inotify_add_watch(directory_watch, info, mask) < 0)
        fprintf(stderr, "winlose-files: cannot watch trash metadata %s\n", info);
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) && nentries < 5000) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (e->d_name[0] == '.' && !show_hidden && !in_trash()) continue;
            if (nentries == cap) {
                cap = cap ? cap * 2 : 256;
                entries = realloc(entries, sizeof *entries * cap);
            }
            Entry *en = &entries[nentries];
            memset(en, 0, sizeof *en);
            str_copy(en->name, sizeof en->name, e->d_name);
            snprintf(en->path, sizeof en->path, "%s%s%s", dir, !strcmp(dir, "/") ? "" : "/", e->d_name);
            struct stat st;
            if (stat(en->path, &st) && lstat(en->path, &st)) continue;
            en->is_dir = S_ISDIR(st.st_mode);
            en->size = st.st_size;
            en->mtime = st.st_mtime;
            if (in_trash()) {
                char meta[1600], line[1400];
                snprintf(meta, sizeof meta, "%s/%s.trashinfo", info, e->d_name);
                FILE *f = fopen(meta, "r");
                while (f && fgets(line, sizeof line, f))
                    if (!strncmp(line, "Path=", 5)) {
                        line[strcspn(line, "\r\n")] = 0;
                        url_decode(line + 5);
                        str_copy(en->original, sizeof en->original, line + 5);
                        const char *base = strrchr(en->original, '/');
                        if (base) str_copy(en->name, sizeof en->name, base + 1);
                    }
                if (f) fclose(f);
            }
            nentries++;
        }
        closedir(d);
    }
    qsort(entries, nentries, sizeof *entries, compare);
    for (int i = 0; i < nentries; i++)
        for (int k = 0; k < nkeep; k++)
            if (!strcmp(entries[i].name, keep[k])) entries[i].selected = true;
    for (int k = 0; k < nkeep; k++) free(keep[k]);
    free(keep);
    filter();
    app_redraw();
}

static const char *place_name(const char *path)
{
    static const struct { const char *key, *name; } dirs[] = {
        { "DESKTOP", N_("Desktop") }, { "DOCUMENTS", N_("Documents") }, { "DOWNLOAD", N_("Downloads") },
        { "PICTURES", N_("Pictures") }, { "MUSIC", N_("Music") }, { "VIDEOS", N_("Videos") },
    };
    if (!strcmp(path, TRASH)) return _("Trash");
    if (!strcmp(path, "/")) return _("Computer");
    if (!strcmp(path, home_dir())) return _("Home");
    for (int i = 0; i < 6; i++)
        if (!strcmp(path, user_dir(dirs[i].key))) return _(dirs[i].name);
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static void retitle(void)
{
    char title[300];
    if (chooser.active)
        str_copy(title, sizeof title, chooser.save ? _("Save File") : chooser.directory ? _("Select Folder") : _("Open File"));
    else
        // i18n: a folder's name in the window title
        snprintf(title, sizeof title, _("%s — Files"), place_name(cwd));
    app_set_title(title);
}

static void show_folder(const char *path)
{
    str_copy(cwd, sizeof cwd, path);
    nentries = 0;
    scroll = 0;
    anchor = cursor = -1;
    tf_set(&search, "");
    search_focus = false;
    renaming[0] = 0;
    retitle();
    scan();
}

static void push(char **stack, int *n, const char *path)
{
    if (*n == 64) {
        free(stack[0]);
        memmove(stack, stack + 1, sizeof *stack * 63);
        (*n)--;
    }
    stack[(*n)++] = strdup(path);
}

static void go(const char *path)
{
    char target[1200];
    str_copy(target, sizeof target, path);
    if (!strcmp(target, cwd)) return;
    if (strcmp(target, TRASH) && !dir_exists(target)) {
        app_alert(_("Folder not found"), target);
        return;
    }
    if (strcmp(target, TRASH) && access(target, R_OK | X_OK)) {
        app_alert(_("Access denied"), _("You don't have permission to open this folder."));
        return;
    }
    if (cwd[0]) push(back, &nback, cwd);
    while (nfwd) free(fwd[--nfwd]);
    show_folder(target);
}

static void history(char **from, int *nfrom, char **to, int *nto)
{
    if (!*nfrom) return;
    char *p = from[--(*nfrom)];
    push(to, nto, cwd);
    show_folder(p);
    free(p);
}

static void go_up(void)
{
    if (in_trash() || !strcmp(cwd, "/")) return;
    char up[1200];
    str_copy(up, sizeof up, cwd);
    char *s = strrchr(up, '/');
    if (!s) return;
    if (s == up) s[1] = 0;
    else *s = 0;
    go(up);
}

static int count_selected(long long *bytes)
{
    int n = 0;
    long long total = 0;
    for (int i = 0; i < nentries; i++)
        if (entries[i].selected) {
            n++;
            if (!entries[i].is_dir) total += entries[i].size;
        }
    if (bytes) *bytes = total;
    return n;
}

static Entry *first_selected(void)
{
    for (int i = 0; i < nshown; i++)
        if (entries[shown[i]].selected) return &entries[shown[i]];
    return NULL;
}

static void select_only(int index)
{
    for (int i = 0; i < nentries; i++) entries[i].selected = i == index;
    anchor = cursor = index;
}

static void select_name(const char *name)
{
    for (int i = 0; i < nentries; i++) entries[i].selected = !strcmp(entries[i].name, name);
    for (int i = 0; i < nshown; i++)
        if (entries[shown[i]].selected) anchor = cursor = shown[i];
}

/* ---------------------------------------------------------------- actions */

static bool valid_name(const char *s);

static void chooser_write(const char *text)
{
    if (chooser.out[0]) {
        FILE *f = fopen(chooser.out, "w");
        if (f) {
            fputs(text ? text : "", f);
            fclose(f);
        }
    }
    app_quit();
}

static void chooser_cancel(void)
{
    chooser_write("");
}

static void chooser_confirm(void)
{
    if (chooser.save) {
        char name[256];
        str_copy(name, sizeof name, chooser.name.text);
        // trim spaces
        while (name[0] && name[strlen(name) - 1] == ' ') name[strlen(name) - 1] = 0;
        if (!name[0] || !valid_name(name)) return;
        char path[1600];
        snprintf(path, sizeof path, "%s/%s", cwd, name);
        chooser_write(path);
        return;
    }

    if (chooser.directory) {
        if (chooser.multiple) {
            char text[8192] = "";
            for (int i = 0; i < nentries; i++)
                if (entries[i].selected && entries[i].is_dir) {
                    size_t len = strlen(text);
                    snprintf(text + len, sizeof text - len, "%s%s", len ? "\n" : "", entries[i].path);
                }
            if (!text[0]) chooser_write(cwd);
            else chooser_write(text);
            return;
        }
        Entry *e = first_selected();
        if (e && e->is_dir) chooser_write(e->path);
        else chooser_write(cwd);
        return;
    }

    // open file(s)
    char text[8192] = "";
    int n = 0;
    for (int i = 0; i < nentries; i++)
        if (entries[i].selected && !entries[i].is_dir) {
            size_t len = strlen(text);
            snprintf(text + len, sizeof text - len, "%s%s", len ? "\n" : "", entries[i].path);
            n++;
            if (!chooser.multiple) break;
        }
    if (n) chooser_write(text);
}

static void open_entry(const Entry *e)
{
    if (in_trash()) {
        app_alert(e->name, _("Restore this item to open it."));
        return;
    }
    if (e->is_dir) {
        go(e->path);
        return;
    }
    if (chooser.active) {
        if (chooser.save) {
            tf_set(&chooser.name, e->name);
            chooser_name_focus = true;
            return;
        } else if (!chooser.directory) {
            select_only((int)(e - entries));
            chooser_confirm();
        }
        return;
    }
    mime_open(e->path, NULL);
}

static void open_selected(void)
{
    Entry *e = first_selected();
    if (!e) {
        if (chooser.active && chooser.directory && !chooser.save) chooser_confirm();
        return;
    }
    open_entry(e);
}

static void clip_set(bool cut)
{
    char *paths[512];
    int n = 0;
    for (int i = 0; i < nentries && n < 512; i++)
        if (entries[i].selected) paths[n++] = entries[i].path;
    if (!n) return;
    fileclip_set(paths, n, cut);
    app_redraw();
}

static void transfer(char *const *paths, int n, const char *dir, bool move)
{
    bool refused = false;
    for (int i = 0; i < n; i++) {
        int r = file_transfer(paths[i], dir, move, NULL, 0);
        if (r < 0) refused = true;
    }
    if (refused)
        app_alert(move ? _("Can't move here") : _("Can't copy here"),
                  _("The destination folder is inside the folder being moved or copied."));
}

static void paste(void)
{
    char *const *paths;
    bool cut;
    int n = fileclip_paste(&paths, &cut), missing = 0;
    if (in_trash() || !n) return;
    struct stat st;
    for (int i = 0; i < n; i++) missing += lstat(paths[i], &st) != 0;
    if (missing == n) {
        app_alert(_("Can't paste"), _("The copied files are no longer there."));
        return;
    }
    transfer(paths, n, cwd, cut);
    if (cut) fileclip_clear(), wl_copy_clear(); // a cut pastes once
    scan();
}

static void trash_selected(void)
{
    int failed = 0;
    for (int i = 0; i < nentries; i++)
        if (entries[i].selected && !move_to_trash(entries[i].path)) failed++;
    scan();
    if (failed) app_alert(_("Couldn't move to Trash"), _("Some items are on another drive or are protected."));
}

static void delete_now(void)
{
    char files[1200], info[1200], meta[1800];
    trash_dirs(files, info, sizeof files);
    for (int i = 0; i < nentries; i++)
        if (entries[i].selected) {
            remove_recursive(entries[i].path);
            if (in_trash()) {
                const char *base = strrchr(entries[i].path, '/');
                snprintf(meta, sizeof meta, "%s/%s.trashinfo", info, base + 1);
                unlink(meta);
            }
        }
    scan();
}

static void delete_selected(bool permanent)
{
    int n = count_selected(NULL);
    if (!n) return;
    if (!permanent && !in_trash()) {
        trash_selected();
        return;
    }
    char msg[400];
    Entry *e = first_selected();
    if (n == 1) snprintf(msg, sizeof msg, _("\"%s\" will be permanently deleted. This can't be undone."), e->name);
    else snprintf(msg, sizeof msg, tr_n("%d item will be permanently deleted. This can't be undone.",
                             "%d items will be permanently deleted. This can't be undone.", n), n);
    app_confirm(_("Delete permanently?"), msg, _("Delete"), true, delete_now);
}

static void restore_selected(void)
{
    char files[1200], info[1200], meta[1800];
    trash_dirs(files, info, sizeof files);
    for (int i = 0; i < nentries; i++)
        if (entries[i].selected && entries[i].original[0]) {
            char parent[1200], dest[1600];
            str_copy(parent, sizeof parent, entries[i].original);
            char *s = strrchr(parent, '/');
            if (!s) continue;
            *s = 0;
            mkdir_p(parent[0] ? parent : "/");
            unique_name(dest, sizeof dest, parent, s + 1, tr_c("file name suffix", "Restored"));
            if (rename(entries[i].path, dest) == 0) {
                const char *base = strrchr(entries[i].path, '/');
                snprintf(meta, sizeof meta, "%s/%s.trashinfo", info, base + 1);
                unlink(meta);
            }
        }
    scan();
}

static void empty_trash(void)
{
    char files[1200], info[1200];
    trash_dirs(files, info, sizeof files);
    remove_recursive(files);
    remove_recursive(info);
    mkdir_p(files);
    mkdir_p(info);
    scan();
}

static void confirm_empty(void)
{
    app_confirm(_("Empty Trash?"), _("All items in the Trash will be permanently deleted."), _("Empty"), true, empty_trash);
}

static bool valid_name(const char *s)
{
    if (!*s || strchr(s, '/') || !strcmp(s, ".") || !strcmp(s, "..")) {
        app_alert(_("Invalid name"), _("Names can't be empty or contain \"/\"."));
        return false;
    }
    return true;
}

static void rename_to(const char *old, const char *name)
{
    if (!strcmp(old, name) || !valid_name(name)) return;
    char from[1600], path[1600];
    snprintf(from, sizeof from, "%s/%s", cwd, old);
    snprintf(path, sizeof path, "%s/%s", cwd, name);
    if (!access(path, F_OK)) app_alert(_("Couldn't rename"), _("An item with that name already exists."));
    else if (rename(from, path)) app_alert(_("Couldn't rename"), strerror(errno));
    scan();
    select_name(name);
}

static void finish_rename(bool commit)
{
    if (!renaming[0]) return;
    char old[256];
    str_copy(old, sizeof old, renaming);
    renaming[0] = 0;
    if (commit) rename_to(old, rename_field.text);
}

static void reveal_cursor(void);

static void start_rename(void)
{
    Entry *e = first_selected();
    if (!e || in_trash()) return;
    search_focus = false;
    str_copy(renaming, sizeof renaming, e->name);
    tf_set(&rename_field, e->name);
    const char *ext = strrchr(e->name, '.'); // like Explorer, keep a file's extension
    if (!e->is_dir && ext && ext != e->name) rename_field.sel_len = rename_field.cursor = (int)(ext - e->name);
    else rename_field.select_all = true;
    anchor = cursor = (int)(e - entries);
    reveal_cursor();
}

// New items appear at once, with their name ready to be typed over.
static void new_item(bool folder)
{
    char path[1600];
    char name[200];
    snprintf(name, sizeof name, "%s%s", folder ? _("New folder") : _("New text document"), folder ? "" : ".txt");
    unique_name(path, sizeof path, cwd, name, NULL);
    if (folder ? mkdir(path, 0755) : 0) {
        app_alert(_("Couldn't create the folder"), strerror(errno));
        return;
    }
    if (!folder) {
        FILE *f = fopen(path, "wx");
        if (!f) {
            app_alert(_("Couldn't create the file"), strerror(errno));
            return;
        }
        fclose(f);
    }
    tf_set(&search, "");
    scan();
    select_name(strrchr(path, '/') + 1);
    start_rename();
}

static void open_terminal(const char *dir)
{
    char q[1600], cmd[1700];
    shell_quote(q, sizeof q, dir);
    snprintf(cmd, sizeof cmd, "cd %s && exec winlose-terminal", q);
    spawn(cmd);
}

static void properties(void)
{
    Entry *e = first_selected();
    char body[800], size[32], when[64];
    int n = count_selected(NULL);
    if (n > 1) {
        long long bytes;
        count_selected(&bytes);
        format_size(bytes, size, sizeof size);
        snprintf(body, sizeof body, tr_n("%d item\nFiles total %s", "%d items\nFiles total %s", n), n, size);
        app_alert(_("Properties"), body);
        return;
    }
    const char *path = e ? (in_trash() ? e->original : e->path) : cwd;
    struct stat st;
    if (stat(e ? e->path : cwd, &st)) return;
    time_t mt = st.st_mtime;
    fmt_date(when, sizeof when, tr_c("file time", "%d.%m.%Y %H:%M"), localtime(&mt));
    if (S_ISDIR(st.st_mode)) {
        int count = 0;
        DIR *d = opendir(e ? e->path : cwd);
        if (d) {
            while (readdir(d)) count++;
            closedir(d);
        }
        int inside = count > 2 ? count - 2 : 0;
        snprintf(size, sizeof size, tr_n("%d item", "%d items", inside), inside);
    } else
        format_size(st.st_size, size, sizeof size);
    int l = snprintf(body, sizeof body, _("Location: %s\nContains: %s\nModified: %s\nPermissions: %o"), path, size, when,
                     (unsigned)(st.st_mode & 0777));
    if (e && !S_ISDIR(st.st_mode) && !in_trash() && l > 0 && l < (int)sizeof body) {
        const char *def = mime_default_name(e->name);
        snprintf(body + l, sizeof body - l, _("\nType: %s\nOpens with: %s"), mime_of_name(e->name),
                 def[0] ? def : _("None"));
    }
    app_alert(e ? e->name : place_name(cwd), body);
}

/* ---------------------------------------------------------------- open with */

static void openwith_fill(bool more)
{
    const char *base = strrchr(openwith.path, '/');
    base = base ? base + 1 : openwith.path;
    App list[80];
    int n = mime_apps_for(base, list, 64);
    if (more) {
        if (!apps_count()) apps_scan();
        for (int i = 0; i < apps_count() && n < 64; i++) {
            const App *a = apps_get(i);
            if (a->nodisplay || !a->exec[0]) continue;
            bool seen = false;
            for (int k = 0; k < n; k++)
                if (!strcmp(list[k].id, a->id)) seen = true;
            if (!seen) list[n++] = *a;
        }
    }
    memcpy(openwith.apps, list, sizeof *list * n);
    openwith.n = n;
    if (openwith.sel >= n) openwith.sel = n > 0 ? 0 : -1;
    if (openwith.sel < 0 && n > 0) openwith.sel = 0;
}

static void openwith_open(const char *path)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    str_copy(openwith.path, sizeof openwith.path, path);
    str_copy(openwith.ext, sizeof openwith.ext, mime_extension(base));
    openwith.active = true;
    openwith.more = false;
    openwith.sel = 0;
    openwith.scroll = 0;
    memset(&openwith.smooth, 0, sizeof openwith.smooth);
    openwith_fill(false);
    const char *def = mime_default_id(base);
    if (def)
        for (int i = 0; i < openwith.n; i++)
            if (!strcasecmp(openwith.apps[i].id, def)) { openwith.sel = i; break; }
    app_redraw();
}

static void openwith_close(void)
{
    openwith.active = false;
    app_redraw();
}

static void openwith_choose(bool set_default)
{
    if (openwith.sel < 0 || openwith.sel >= openwith.n) return;
    char id[600], path[1400];
    str_copy(id, sizeof id, openwith.apps[openwith.sel].id);
    str_copy(path, sizeof path, openwith.path);
    openwith.active = false;
    if (set_default) mime_set_default(path, id);
    mime_open(path, id);
    app_redraw();
}

static void openwith_custom(const char *cmd)
{
    if (!cmd || !*cmd) return;
    mime_add_custom_app(cmd);
    openwith_fill(openwith.more);
    char id[128];
    snprintf(id, sizeof id, "cmd:%s", cmd);
    for (int i = 0; i < openwith.n; i++)
        if (!strcmp(openwith.apps[i].id, id)) { openwith.sel = i; break; }
    app_redraw();
}

static void reveal_openwith(void)
{
    if (openwith.sel < 0) return;
    float y = openwith.sel * 42;
    if (y < openwith.scroll) openwith.scroll = y;
    if (y + 42 > openwith.scroll + openwith.scroll_max) openwith.scroll = y + 42 - openwith.scroll_max;
}

static void select_all(void)
{
    for (int i = 0; i < nshown; i++) entries[shown[i]].selected = true;
}

static void ow_menu_icon(int id, float x, float y, float size)
{
    int k = id - M_OW_APP;
    if (k >= 0 && k < 4) icons_draw_app(&ow_menu_apps[k], "file", x, y, size);
}

static void menu_action(int id)
{
    Entry *e = first_selected();
    switch (id) {
    case M_OPEN: open_selected(); break;
    case M_OPEN_WITH:
        if (e && !e->is_dir && !in_trash() && !chooser.active) openwith_open(e->path);
        break;
    case M_TERMINAL: open_terminal(e && e->is_dir ? e->path : cwd); break;
    case M_EDIT:
        if (e) {
            char q[1600], cmd[1700];
            shell_quote(q, sizeof q, e->path);
            snprintf(cmd, sizeof cmd, "exec winlose-app notepad %s", q);
            spawn(cmd);
        }
        break;
    case M_CUT: clip_set(true); break;
    case M_COPY: clip_set(false); break;
    case M_PASTE: paste(); break;
    case M_RENAME: start_rename(); break;
    case M_TRASH: delete_selected(false); break;
    case M_DELETE: delete_selected(true); break;
    case M_PROPS: properties(); break;
    case M_PIN:
        if (e) {
            pins_load();
            PinItem it = pins_item_for_path(e->path);
            int kid, at = pins_find(it.kind, it.value, &kid);
            if (at >= 0) pins_remove(at, kid);
            else pins_add(it.kind, it.value, NULL);
            pins_save();
        }
        break;
    case M_CHANGE_ICON:
        if (e && e->is_dir) {
            char key[1500];
            snprintf(key, sizeof key, "folder:%s", e->path);
            icons_choose(key);
        }
        break;
    case M_NEW_FOLDER: new_item(true); break;
    case M_NEW_FILE: new_item(false); break;
    case M_SELECT_ALL: select_all(); break;
    case M_HIDDEN:
        show_hidden = !show_hidden;
        scan();
        break;
    case M_REFRESH: scan(); break;
    case M_RESTORE: restore_selected(); break;
    case M_EMPTY: confirm_empty(); break;
    case M_SORT_NAME:
    case M_SORT_DATE:
    case M_SORT_SIZE:
        sort_key = id - M_SORT_NAME;
        scan();
        break;
    case M_ICONS:
    case M_DETAILS:
        list_view = id == M_DETAILS;
        scroll = 0;
        break;
    default:
        if (id >= M_OW_APP && id < M_OW_APP + 4 && e && !e->is_dir)
            mime_open(e->path, ow_menu_apps[id - M_OW_APP].id);
        break;
    }
}

/* ---------------------------------------------------------------- drawing */

static const struct { const char *glyph, *key; unsigned color; } places[] = {
    { "home", NULL, 0xD9822B }, { "monitor", "DESKTOP", 0x0078D4 }, { "document", "DOCUMENTS", 0x5C7CA6 },
    { "download", "DOWNLOAD", 0x0F8A6A }, { "image", "PICTURES", 0x2B88D8 }, { "music", "MUSIC", 0xD9534F },
    { "video", "VIDEOS", 0x8661C5 }, { "drive", "/", 0x5C6E85 }, { "trash", TRASH, 0x3A8FD6 },
};

static const char *place_path(int i)
{
    if (!places[i].key) return home_dir();
    if (!strcmp(places[i].key, "/") || !strcmp(places[i].key, TRASH)) return places[i].key;
    return user_dir(places[i].key);
}

// The place's symbol or, with an icon theme in use, its icon as in Dolphin.
static const char *place_symbol(int i, char *buf, size_t n)
{
    if (!icons_themed()) return places[i].glyph;
    const char *p = place_path(i);
    if (!strcmp(p, TRASH)) return "@trash";
    if (!strcmp(p, "/")) return "@drive";
    snprintf(buf, n, "@%s", p);
    return buf;
}

static void space(float w) { lay_space(FIXED(w), FIXED(0)); }

// The folder path as buttons, after the icon of its root, trimmed from the left when too long.
static void path_bar(Ui *u, float width)
{
    int n = 0, root = 7; // index into places: the drive, unless in the Trash or the home folder
    if (in_trash()) root = 8;
    if (in_trash() || !strcmp(cwd, "/")) {
        str_copy(crumb_paths[n++], sizeof crumb_paths[0], cwd);
    } else {
        const char *home = home_dir();
        size_t hl = strlen(home);
        const char *rest = cwd;
        if (!strncmp(cwd, home, hl) && (cwd[hl] == '/' || !cwd[hl])) {
            str_copy(crumb_paths[n++], sizeof crumb_paths[0], home);
            rest = cwd + hl;
            root = 0;
        } else {
            str_copy(crumb_paths[n++], sizeof crumb_paths[0], "/");
            rest = cwd;
        }
        while (*rest) {
            const char *slash = strchr(rest + 1, '/');
            int len = slash ? (int)(slash - cwd) : (int)strlen(cwd);
            if (n == 16) n--;
            snprintf(crumb_paths[n++], sizeof crumb_paths[0], "%.*s", len, cwd);
            if (!slash) break;
            rest = slash;
        }
    }
    float widths[16], total = 0;
    for (int i = 0; i < n; i++) {
        widths[i] = fminf(gfx_text_w(FW_REGULAR, 13, place_name(crumb_paths[i])), 160) + 16;
        total += widths[i] + (i ? 16 : 0);
    }
    int first = 0;
    while (first < n - 1 && total > width - 58) total -= widths[first++] + 16;

    Decor box = { .radius = 4, .fill = T.field, .border = 1, .line = T.stroke, .hit = ID_PATH };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(32) }, .padding = { 8, 0, 3, 0 } },
                   .clip = { .horizontal = true }, .custom = lay_decor(box) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(18), FIXED(26) }, .padding = { 2, 0, 5, 0 } } }) {
            char symbol[1300];
            app_symbol(place_symbol(root, symbol, sizeof symbol), 16, T.text2);
        }
        CLAY_AUTO_ID({ .layout.padding = { 2, 2, 7, 0 } }) { lay_glyph("chevron-right", 12, T.text3); }
        for (int i = first; i < n; i++) {
            if (i > first) CLAY_AUTO_ID({ .layout.padding = { 2, 2, 7, 0 } }) {
                    lay_glyph("chevron-right", 12, T.text3);
                }
            Decor crumb = { .radius = 5, .fill = ui_hot(u, ID_CRUMB, i) ? T.card_hover : BLANK,
                            .hit = ID_CRUMB, .arg = i };
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(fminf(widths[i], width - 16)), FIXED(26) },
                                       .padding = { 8, 4, 7, 0 } },
                           .custom = lay_decor(crumb) }) {
                lay_label(FW_REGULAR, 13, i == n - 1 ? T.text : T.text2, place_name(crumb_paths[i]));
            }
        }
    }
}

static void toolbar(Ui *u, float W)
{
    // A narrow window keeps only Back and Up, and folds the search box into a button.
    bool narrow = W < 560, searching = search_focus || search.text[0];
    float nav_end = 8 + (narrow ? 2 : 4) * 34 + 6; // where the path starts
    float sw = fminf(230, W * 0.28f), path_w = W - nav_end - sw - 20;
    if (narrow) path_w = searching ? 0 : W - nav_end - 50;
    LayField field = { .field = &search, .placeholder = _("Search this folder"), .focused = search_focus, .size = 13,
                       .pad = 34, .glyph = "search", .glyph_x = 11 };

    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(W), FIXED(TOOL_H) }, .padding = { 8, 10, 9, 0 } },
                   .custom = lay_decor((Decor){ .fill = T.sidebar }) }) {
        lay_icon_button(32, 32, ID_BACK, 0, "chevron-left", 16, nback > 0);
        space(2);
        if (!narrow) {
            lay_icon_button(32, 32, ID_FWD, 0, "chevron-right", 16, nfwd > 0);
            space(2);
        }
        lay_icon_button(32, 32, ID_UP, 0, "arrow-up", 16, !in_trash() && strcmp(cwd, "/"));
        space(2);
        if (!narrow) {
            lay_icon_button(32, 32, ID_RELOAD, 0, "refresh", 15, true);
            space(2);
        }
        space(6);
        if (path_w > 0) path_bar(u, path_w);
        lay_space(GROW, FIXED(0));
        if (!narrow) lay_field(sw, 32, ID_SEARCH, field);
        else if (searching) lay_field(W - nav_end - 10, 32, ID_SEARCH, field);
        else lay_icon_button(32, 32, ID_SEARCH, 0, "search", 16, true);
    }
}

static void command_divider(void)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(9), FIXED(30) }, .padding = { 4, 4, 6, 0 } } }) {
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(1), FIXED(18) },
                       .custom = lay_decor((Decor){ .fill = T.stroke_strong }) }) {}
    }
}

static void commands(Ui *u, float W)
{
    bool sel = count_selected(NULL) > 0, trash = in_trash();
    // Labels are dropped before the buttons would run out of the bar.
    float first = trash ? app_command_width(_("Restore"), false) + app_command_width(_("Delete"), false) +
                              app_command_width(_("Empty Trash"), false) + 8
                        : app_command_width(_("New"), true) + 13 + 5 * 36;
    bool labels = 10 + first + 13 + app_command_width(_("Sort"), true) + 4 + app_command_width(_("View"), true) + 10 <= W;

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(CMD_H) } },
                   .custom = lay_decor((Decor){ .fill = T.sidebar }) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(CMD_H - 1) }, .padding = { 10, 10, 6, 0 },
                                   .childGap = 4 } }) {
            if (trash) {
                app_command(u, ID_RESTORE, "restart", labels ? _("Restore") : NULL, false, sel);
                app_command(u, ID_DELETE, "trash", labels ? _("Delete") : NULL, false, sel);
                app_command(u, ID_EMPTY, "close", labels ? _("Empty Trash") : NULL, false, nentries > 0);
            } else {
                app_command(u, ID_NEW, "plus", labels ? _("New") : NULL, true, true);
                command_divider();
                // Forced below the minimum size, buttons give way; all are in the context menu too.
                float used = 10 + app_command_width(labels ? _("New") : NULL, true) + 17 + 13 + 2 * 46 + 4 + 10;
                int fit = (int)((W - used) / 36);
                app_command(u, ID_CUT, "cut", NULL, false, sel);
                app_command(u, ID_COPY, "copy", NULL, false, sel);
                if (fit >= 4) app_command(u, ID_PASTE, "paste", NULL, false, fileclip_ready());
                if (fit >= 5) app_command(u, ID_RENAME, "rename", NULL, false, sel);
                if (fit >= 3) app_command(u, ID_DELETE, "trash", NULL, false, sel);
            }
            command_divider();
            app_command(u, ID_SORT_MENU, "sort", labels ? _("Sort") : NULL, true, true);
            app_command(u, ID_VIEW, list_view ? "list" : "grid", labels ? _("View") : NULL, true, true);
        }
        lay_line();
    }
}

// The places bar shows icons only in narrow windows, and scrolls in short ones.
static float side_width(float W) { return W < 600 ? 52 : SIDE_W; }

static bool place_shown(int i)
{
    const char *p = place_path(i);
    return !strcmp(p, TRASH) || dir_exists(p);
}

static void sidebar(Ui *u, float W, float height)
{
    float sw = side_width(W);
    int count = 0;
    for (int i = 0; i < (int)(sizeof places / sizeof *places); i++) count += place_shown(i);
    side_max = fmaxf(0, 28 + 34 * count - height);
    if (smooth_step(&side_smooth, &side_scroll, side_max)) app_redraw();
    side_scroll = fminf(side_scroll, side_max);

    CLAY(CLAY_ID("places"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(sw), FIXED(height) },
                                          .padding = { 8, 8, 10, 10 }, .childGap = 2 },
                              .clip = { .vertical = true, .childOffset = { 0, -side_scroll } },
                              .custom = lay_decor((Decor){ .fill = T.layer }) }) {
        for (int i = 0; i < (int)(sizeof places / sizeof *places); i++) {
            if (!place_shown(i)) continue;
            const char *p = place_path(i);
            if (i == 7) // drives and Trash are set apart
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(sw - 16), FIXED(8) }, .padding = { 8, 8, 4, 0 } } }) {
                    lay_line();
                }
            char symbol[1300];
            app_nav_item(u, sw - 16, 32, ID_PLACE, i, place_symbol(i, symbol, sizeof symbol),
                         sw == SIDE_W ? place_name(p) : NULL, !strcmp(cwd, p), places[i].color);
        }
    }
}

static void draw_name_lines(const char *name, Rectangle r)
{
    char one[260];
    int rest = gfx_break_name(FW_REGULAR, 12, name, r.width, one, sizeof one);
    gfx_text_center(FW_REGULAR, 12, (Rectangle){ r.x, r.y, r.width, 14 }, T.text, one);
    if (name[rest]) gfx_text_center(FW_REGULAR, 12, (Rectangle){ r.x, r.y + 15, r.width, 14 }, T.text, name + rest);
}

static void paint_name(Rectangle r, const void *data) { draw_name_lines(data, r); }

static const char *type_name(const Entry *e, char *buf, size_t n)
{
    if (e->is_dir) return tr_c("kind", "Folder");
    const char *mime = mime_of_name(e->name);
    if (!strcmp(mime, "text/plain")) return _("Text document");
    const char *kind = mime_kind(e->name), *ext = mime_extension(e->name);
    if (!strcmp(kind, "file") || !*ext) return tr_c("kind", "File");
    char upper[24];
    str_copy(upper, sizeof upper, ext + 1);
    for (char *p = upper; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p -= 32;
    // i18n: a file type, such as "PDF file"
    snprintf(buf, n, _("%s file"), upper);
    return buf;
}

static Decor item_decor(Ui *u, int i)
{
    Decor d = { .radius = 4, .hit = ID_ITEM, .arg = i };
    if (entries[i].selected) {
        d.fill = T.accent_soft;
        d.border = 1;
        d.line = gfx_fade(T.accent, 0.7f);
    } else if (ui_hot(u, ID_ITEM, i))
        d.fill = T.card_hover;
    return d;
}

// The list view's columns, for a row w wide: Type and then Modified give way.
typedef struct {
    float w, name, date, type; // name width; date and type x, or -1
} Columns;

static Columns columns(float w)
{
    Columns c = { .w = w, .type = w >= 480 ? w - 160 : -1, .date = w >= 480 ? w - 290 : w >= 360 ? w - 200 : -1 };
    c.name = c.date > 0 ? c.date : w - 82;
    return c;
}

static void text_cell(float width, int top, FontWeight weight, Color c, const char *s)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIT }, .padding = { 0, 0, top, 0 } } }) {
        lay_label(weight, 12, c, s);
    }
}

static void list_row(Ui *u, int i, const Columns *c)
{
    const Entry *e = &entries[i];
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(c->w), FIXED(30) }, .custom = lay_decor(item_decor(u, i)) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(c->name), GROW }, .padding = { 10, 12, 5, 0 }, .childGap = 10 } }) {
            lay_file_alpha(e->path, e->is_dir, 20, fileclip_is_cut(e->path) ? 0.5f : 1);
            if (!strcmp(e->name, renaming))
                lay_field(fminf(360, c->name - 52), 22, ID_RENAME_FIELD,
                          (LayField){ .field = &rename_field, .focused = true, .size = 13, .pad = 5 });
            else
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 0, 0, 4, 0 } } }) {
                    lay_label(FW_REGULAR, 13, T.text, e->name);
                }
        }
        char buf[64];
        time_t mt = (time_t)e->mtime;
        fmt_date(buf, sizeof buf, tr_c("file time", "%d.%m.%Y %H:%M"), localtime(&mt));
        if (c->date > 0) text_cell(c->type > 0 ? c->type - c->date : 120, 9, FW_REGULAR, T.text2, buf);
        if (c->type > 0) text_cell(80, 9, FW_REGULAR, T.text2, type_name(e, buf, sizeof buf));
        lay_space(GROW, FIXED(0));
        if (!e->is_dir) {
            format_size(e->size, buf, sizeof buf);
            CLAY_AUTO_ID({ .layout.padding = { 0, 12, 9, 0 } }) { lay_text(FW_REGULAR, 12, T.text2, buf); }
        }
    }
}

static void list_header(const Columns *c)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(c->w + 8), FIT }, .padding = { 8, 0, 0, 0 } } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(c->name), FIXED(26) }, .padding = { 40, 0, 7, 0 } },
                       .custom = lay_decor((Decor){ .hit = ID_SORT, .arg = 0 }) }) {
            lay_text(FW_MEDIUM, 12, T.text2, sort_key == 0 ? TextFormat("%s ↑", tr_c("column", "Name")) : tr_c("column", "Name"));
        }
        if (c->date > 0)
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(c->type > 0 ? c->type - c->date : 120), FIXED(26) },
                                       .padding = { 0, 0, 7, 0 } },
                           .custom = lay_decor((Decor){ .hit = ID_SORT, .arg = 1 }) }) {
                lay_text(FW_MEDIUM, 12, T.text2, sort_key == 1 ? TextFormat("%s ↓", tr_c("column", "Modified")) : tr_c("column", "Modified"));
            }
        if (c->type > 0) text_cell(80, 7, FW_MEDIUM, T.text2, tr_c("column", "Type"));
        lay_space(GROW, FIXED(0));
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(72), FIXED(26) }, .padding = { 0, 12, 7, 0 } },
                       .custom = lay_decor((Decor){ .hit = ID_SORT, .arg = 2 }) }) {
            lay_text_right(GROW, FW_MEDIUM, 12, T.text2, sort_key == 2 ? TextFormat("%s ↓", tr_c("column", "Size")) : tr_c("column", "Size"));
        }
    }
}

static void empty_message(float width)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(20) }, .childAlignment.y = CENTER_Y } }) {
        lay_label_center(FW_REGULAR, 13, T.text3,
                         search.text[0] ? _("No items match your search")
                         : in_trash()   ? _("Trash is empty")
                                        : _("This folder is empty"));
    }
}

#define LIST_TOP 34
#define ROW_H 32
#define CELL 108

// Only what is in view is declared: a folder can hold thousands of files.
static void content(Ui *u, float width, float height)
{
    Columns c = columns(width - 16);
    float view_h = list_view ? height - LIST_TOP : height;
    cols = list_view ? 1 : (int)((width - 16) / CELL);
    if (cols < 1) cols = 1;
    float total = list_view ? nshown * ROW_H + 8 : (float)((nshown + cols - 1) / cols) * CELL + 16;
    scroll_max = fmaxf(0, total - view_h);
    if (smooth_step(&smooth, &scroll, scroll_max)) app_redraw();
    scroll = fminf(scroll, scroll_max);

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIXED(height) } },
                   .custom = lay_decor((Decor){ .hit = ID_CONTENT, .fill = T.layer }) }) {
        if (list_view) {
            lay_space(FIXED(0), FIXED(4));
            list_header(&c);
            lay_space(FIXED(0), FIXED(1));
            CLAY_AUTO_ID({ .layout.padding = { 8, 0, 0, 0 } }) {
                CLAY_AUTO_ID({ .layout.sizing = { FIXED(c.w), FIT } }) { lay_line(); }
            }
            lay_space(FIXED(0), FIXED(2));
        }
        CLAY(CLAY_ID("items"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIXED(view_h) },
                                             .padding = { 8, 0, list_view ? 0 : 8, 0 } },
                                 .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
            if (!nshown) {
                lay_space(FIXED(0), FIXED(list_view ? 40 : 32));
                empty_message(width - 16);
            } else if (list_view) {
                int first = (int)(scroll / ROW_H);
                lay_space(FIXED(0), FIXED(first * ROW_H));
                for (int k = first; k < nshown && k * ROW_H - scroll <= view_h; k++)
                    CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(ROW_H) }, .padding = { 0, 0, 1, 0 } } }) {
                        list_row(u, shown[k], &c);
                    }
            } else {
                int rows = (nshown + cols - 1) / cols, first = (int)fmaxf(0, scroll / CELL - 1);
                lay_space(FIXED(0), FIXED(first * CELL));
                for (int row = first; row < rows && 8 + row * CELL - scroll <= view_h; row++)
                    CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(CELL) }, .childGap = 4 } }) {
                        for (int k = row * cols; k < nshown && k < (row + 1) * cols; k++) {
                            const Entry *e = &entries[shown[k]];
                            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB,
                                                       .sizing = { FIXED(CELL - 4), FIXED(CELL - 4) },
                                                       .padding = { 0, 0, 8, 0 }, .childAlignment.x = CENTER_X },
                                           .custom = lay_decor(item_decor(u, shown[k])) }) {
                                lay_file_alpha(e->path, e->is_dir, 52, fileclip_is_cut(e->path) ? 0.5f : 1);
                                lay_space(FIXED(0), FIXED(8));
                                if (!strcmp(e->name, renaming))
                                    lay_field(CELL - 10, 22, ID_RENAME_FIELD, (LayField){ .field = &rename_field,
                                              .focused = true, .size = 12, .pad = 4 });
                                else
                                    lay_paint(FIXED(CELL - 16), FIXED(30), paint_name, e->name, strlen(e->name) + 1);
                            }
                        }
                    }
            }
        }
    }
}

static void status_bar(float width)
{
    char text[200], size[32], free_text[96] = "";
    long long bytes;
    int sel = count_selected(&bytes);
    format_size(bytes, size, sizeof size);
    int l = snprintf(text, sizeof text, tr_n("%d item", "%d items", nshown), nshown);
    if (sel && l < (int)sizeof text) {
        l += snprintf(text + l, sizeof text - l, "     ");
        l += snprintf(text + l, sizeof text - l, _("%d selected"), sel);
        if (bytes && l < (int)sizeof text) snprintf(text + l, sizeof text - l, " · %s", size);
    }
    struct statvfs sv;
    if (!in_trash() && statvfs(cwd, &sv) == 0) {
        format_size((long long)sv.f_bavail * (long long)sv.f_frsize, size, sizeof size);
        snprintf(free_text, sizeof free_text, _("%s free"), size);
        if (12 + gfx_text_w(FW_REGULAR, 12, text) + 16 + gfx_text_w(FW_REGULAR, 12, free_text) + 12 > width)
            free_text[0] = 0;
    }

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIXED(STATUS_H) } },
                   .custom = lay_decor((Decor){ .fill = T.layer }) }) {
        lay_line();
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 12, 12, 7, 0 } } }) {
            lay_text(FW_REGULAR, 12, T.text2, text);
            lay_space(GROW, FIXED(0));
            if (free_text[0]) lay_text(FW_REGULAR, 12, T.text3, free_text);
        }
    }
}

/* ---------------------------------------------------------------- dragging */

// Where the k-th item shown is on screen, as content() lays it out.
static Rectangle item_rect(int k)
{
    float W = (float)app_win->width, side = side_width(W);
    if (list_view)
        return (Rectangle){ side + 8, TOOL_H + CMD_H + LIST_TOP + 1 + k * ROW_H - scroll, columns(W - side - 16).w, 30 };
    return (Rectangle){ side + 8 + (k % cols) * CELL, TOOL_H + CMD_H + 8 + (float)(k / cols) * CELL - scroll,
                        CELL - 4, CELL - 4 };
}

static Rectangle content_view(void)
{
    float W = (float)app_win->width, side = side_width(W), top = TOOL_H + CMD_H + (list_view ? LIST_TOP : 0);
    return (Rectangle){ side, top, W - side, app_win->height - STATUS_H - chooser_bar_h() - top };
}

static Rectangle band_rect(void)
{
    float y0 = pull.start.y - (scroll - pull.start_scroll);
    return (Rectangle){ fminf(pull.start.x, pull.at.x), fminf(y0, pull.at.y), fabsf(pull.at.x - pull.start.x),
                        fabsf(pull.at.y - y0) };
}

static void band_select(void)
{
    Rectangle view = content_view();
    if (pull.at.y > view.y + view.height) scroll = fminf(scroll_max, scroll + 24);
    if (pull.at.y < view.y) scroll = fmaxf(0, scroll - 24);
    Rectangle b = band_rect();
    for (int k = 0; k < nshown; k++) {
        Entry *e = &entries[shown[k]];
        bool in = (b.width > 3 || b.height > 3) && CheckCollisionRecs(b, item_rect(k));
        e->selected = in ? !e->kept : e->kept;
    }
}

static void drag_items(const Hit *h, const Event *e)
{
    if (e->type != EV_MOTION && e->type != EV_ENTER) return;
    pull.at = (Vector2){ e->x, e->y };
    pull.copy = e->mods & MOD_CTRL;
    if (pull.armed && !pull.dragging && hypotf(e->x - pull.start.x, e->y - pull.start.y) > 5) pull.dragging = true;
    if (pull.band) band_select();
}

// The folder under the dragged items that would take them.
static const Hit *drop_target(Ui *u)
{
    const Hit *h = ui_find(u, pull.at.x, pull.at.y);
    if (!h) return NULL;
    if (h->id == ID_ITEM && h->arg < nentries && entries[h->arg].is_dir && !entries[h->arg].selected) return h;
    if (h->id == ID_PLACE && strcmp(place_path(h->arg), cwd)) return h;
    if (h->id == ID_CRUMB && strcmp(crumb_paths[h->arg], cwd)) return h;
    return NULL;
}

static const char *target_path(const Hit *t)
{
    return t->id == ID_ITEM ? entries[t->arg].path : t->id == ID_PLACE ? place_path(t->arg) : crumb_paths[t->arg];
}

static bool drop(Ui *u, const Event *e)
{
    bool dragged = pull.dragging;
    pull.armed = pull.dragging = pull.band = false;
    int off = pull.untoggle;
    pull.untoggle = -1;
    if (!dragged) {
        if (off >= 0 && off < nentries) entries[off].selected = false;
        return false;
    }
    pull.at = (Vector2){ e->x, e->y };
    const Hit *t = drop_target(u);
    if (!t) return true;
    char dir[1400];
    str_copy(dir, sizeof dir, target_path(t));
    if (!strcmp(dir, TRASH)) {
        trash_selected();
        return true;
    }
    char *paths[512] = { 0 };
    int n = 0;
    for (int i = 0; i < nentries && n < 512; i++)
        if (entries[i].selected) paths[n++] = strdup(entries[i].path);
    transfer(paths, n, dir, !(e->mods & MOD_CTRL));
    for (int i = 0; i < n; i++) free(paths[i]);
    scan();
    return true;
}

// The items being dragged follow the pointer, with where they would go.
static void draw_drag(Ui *u)
{
    const Hit *t = drop_target(u);
    if (t) gfx_box(t->r, 4, gfx_fade(T.accent, 0.16f), 1, T.accent);
    int count = 0;
    const Entry *first[3];
    for (int i = 0; i < nentries; i++)
        if (entries[i].selected) {
            if (count < 3) first[count] = &entries[i];
            count++;
        }
    if (!count) return;
    float x = pull.at.x - 24, y = pull.at.y - 34, a = gfx_alpha;
    gfx_alpha *= 0.75f;
    for (int k = (count < 3 ? count : 3) - 1; k >= 0; k--)
        icons_draw_file(first[k]->path, first[k]->is_dir, x + k * 6, y - k * 4, 48);
    gfx_alpha = a;
    if (count > 1) {
        gfx_circle(x + 46, y + 40, 10, T.accent);
        gfx_text_center(FW_SEMIBOLD, 11, (Rectangle){ x + 36, y + 30, 20, 20 }, T.on_accent,
                        TextFormat("%d", count > 99 ? 99 : count));
    }
    if (!t) return;
    const char *dir = target_path(t);
    char label[300];
    snprintf(label, sizeof label, !strcmp(dir, TRASH) || !pull.copy ? _("→ Move to %s") : _("+ Copy to %s"),
             place_name(dir));
    float w = fminf(gfx_text_w(FW_REGULAR, 12, label) + 20, 260);
    Rectangle tip = { fminf(pull.at.x + 14, app_win->width - w - 4), pull.at.y + 18, w, 26 };
    gfx_shadow(tip, 4, 8, 2, gfx_fade(T.shadow, 0.6f));
    gfx_box(tip, 4, T.window, 1, T.stroke_strong);
    gfx_text_fit(FW_REGULAR, 12, tip.x + 10, tip.y + 7, w - 18, T.text, label);
}

static void chooser_bar(Ui *u, float width)
{
    (void)u;
    const char *ok = chooser.save ? _("Save") : chooser.directory ? _("Select Folder") : _("Open");

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(width), FIXED(chooser_bar_h()) } },
                   .custom = lay_decor((Decor){ .fill = T.layer }) }) {
        lay_line();
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 12, 12, 8, 8 }, .childGap = 8,
                                   .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } } }) {
            if (chooser.save) {
                lay_text(FW_REGULAR, 12, T.text2, _("File name:"));
                lay_field(fmaxf(120, width - 320), 28, ID_PICK_NAME,
                          (LayField){ .field = &chooser.name, .focused = chooser_name_focus, .size = 12, .pad = 6 });
            } else {
                const char *hint = chooser.directory ? _("Choose a folder, or select one and press Select Folder.")
                                                    : _("Select a file to open.");
                lay_text(FW_REGULAR, 12, T.text3, hint);
            }
            lay_space(GROW, FIXED(0));
            lay_button(90, 30, ID_PICK_CANCEL, 0, _("Cancel"), NULL, false);
            lay_button(chooser.directory ? 120 : 90, 30, ID_PICK_OK, 0, ok, NULL, true);
        }
    }
}

#define OW_ROW 42

static void draw_openwith(Ui *u, float W, float H)
{
    const char *base = strrchr(openwith.path, '/');
    base = base ? base + 1 : openwith.path;
    const char *def = mime_default_id(base);
    float pw = fminf(440, W - 24);
    float max_list = H - 20 - 118;
    if (max_list < 42) max_list = 42;
    float list_h = fminf((openwith.n + 2) * OW_ROW + 16, fminf(420, max_list));
    float ph = 118 + list_h;
    float content_h = (openwith.n + 2) * OW_ROW + 8;
    openwith.scroll_max = fmaxf(0, content_h - list_h);
    if (smooth_step(&openwith.smooth, &openwith.scroll, openwith.scroll_max)) app_redraw();
    openwith.scroll = fminf(openwith.scroll, openwith.scroll_max);

    CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(H) },
                   .custom = lay_decor((Decor){ .fill = gfx_rgba(0x000000, T.dark ? 120 : 70),
                                                .hit = ID_OW_SCRIM }) }) {}

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) }, .padding = { 20, 20, 16, 0 } },
                   .floating = AT(roundf((W - pw) / 2), roundf((H - ph) / 2)),
                   .custom = lay_decor((Decor){ .radius = 12, .shadow = 30, .shadow_dy = 10,
                                                .fill = T.dark ? gfx_rgb(0x2B2B2B) : WHITE,
                                                .border = 1, .line = T.stroke_strong, .hit = ID_OW_PANEL }) }) {
        lay_label(FW_SEMIBOLD, 16, T.text, _("How do you want to open this file?"));
        lay_space(GROW, FIXED(4));
        char sub[300];
        if (openwith.ext[0])
            // i18n: %s is a file extension, such as ".png"
            snprintf(sub, sizeof sub, _("Choose an app to open your %s file"), openwith.ext);
        else
            str_copy(sub, sizeof sub, _("Choose an app to open this file"));
        lay_label(FW_REGULAR, 12, T.text2, sub);
        lay_space(GROW, FIXED(14));
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw - 40), FIXED(list_h) } },
                       .clip = { .vertical = true, .childOffset = { 0, -openwith.scroll } },
                       .custom = lay_decor((Decor){ .radius = 8, .fill = T.layer, .border = 1, .line = T.stroke }) }) {
            for (int i = 0; i < openwith.n; i++) {
                const App *a = &openwith.apps[i];
                bool chosen = i == openwith.sel, is_default = def && !strcasecmp(a->id, def);
                Color fg = chosen ? T.text : T.text2;
                Decor d = { .radius = 6, .hit = ID_OW_APP, .arg = i,
                            .fill = chosen ? T.accent_soft : ui_hot(u, ID_OW_APP, i) ? T.card_hover : BLANK };
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(OW_ROW) }, .padding = { 10, 10, 0, 0 },
                                           .childGap = 10, .childAlignment.y = CENTER_Y },
                               .custom = lay_decor(d) }) {
                    lay_app(a, "file", 20);
                    lay_label(FW_REGULAR, 13, fg, a->name);
                    if (is_default) {
                        lay_space(GROW, FIXED(0));
                        lay_text(FW_REGULAR, 11, T.accent, _("Default"));
                    }
                }
            }
            Decor btn = { .radius = 6, .hit = ID_OW_MORE,
                          .fill = ui_hot(u, ID_OW_MORE, 0) ? T.card_hover : BLANK };
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(OW_ROW) }, .padding = { 10, 10, 0, 0 },
                                       .childGap = 10, .childAlignment.y = CENTER_Y },
                           .custom = lay_decor(btn) }) {
                lay_glyph(openwith.more ? "chevron-up" : "chevron-down", 14, T.text3);
                lay_label(FW_REGULAR, 13, T.text2, openwith.more ? _("Fewer apps") : _("More apps"));
            }
            Decor browse = { .radius = 6, .hit = ID_OW_BROWSE,
                             .fill = ui_hot(u, ID_OW_BROWSE, 0) ? T.card_hover : BLANK };
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(OW_ROW) }, .padding = { 10, 10, 0, 0 },
                                       .childGap = 10, .childAlignment.y = CENTER_Y },
                           .custom = lay_decor(browse) }) {
                lay_glyph("plus", 14, T.text3);
                lay_label(FW_REGULAR, 13, T.text2, _("Look for another app…"));
            }
        }
        lay_space(GROW, FIXED(14));
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(34) }, .childGap = 8,
                                   .childAlignment.x = CLAY_ALIGN_X_RIGHT } }) {
            lay_button(100, 34, ID_OW_CANCEL, 0, _("Cancel"), NULL, false);
            lay_button(110, 34, ID_OW_ONCE, 0, _("Just once"), NULL, false);
            lay_button(100, 34, ID_OW_ALWAYS, 0, _("Always"), NULL, true);
        }
    }
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height;
    float side = side_width(W), body = H - TOOL_H - CMD_H;
    float pick = chooser_bar_h();

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) } } }) {
        toolbar(u, W);
        commands(u, W);
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(body) } }) {
            sidebar(u, W, body);
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W - side), FIXED(body) } } }) {
                content(u, W - side, body - STATUS_H - pick);
                if (chooser.active) chooser_bar(u, W - side);
                status_bar(W - side);
            }
        }
    }
    lay_end();

    ui_scrollbar((Rectangle){ 0, TOOL_H + CMD_H, side, body }, side_max + body, side_scroll);
    float top = TOOL_H + CMD_H + (list_view ? LIST_TOP : 0);
    float view_h = body - STATUS_H - pick - (list_view ? LIST_TOP : 0);
    ui_scrollbar((Rectangle){ side, top, W - side, view_h }, scroll_max + view_h, scroll);
    if (pull.band) {
        gfx_push_clip(content_view());
        gfx_box(band_rect(), 0, gfx_fade(T.accent, 0.18f), 1, T.accent);
        gfx_pop_clip();
    }
    if (pull.dragging) draw_drag(u);
    if (openwith.active) {
        lay_begin(u, W, H);
        draw_openwith(u, W, H);
        lay_end();
    }
}

/* ---------------------------------------------------------------- input */

static void press(Ui *u, const Hit *h, const Event *e)
{
    if (openwith.active) return;
    if (renaming[0]) {
        if (h->id == ID_RENAME_FIELD) return;
        finish_rename(true);
    }
    search_focus = h->id == ID_SEARCH;
    chooser_name_focus = (chooser.active && h->id == ID_PICK_NAME);
    pull.armed = pull.band = pull.dragging = false;
    pull.untoggle = -1;
    pull.start = pull.at = (Vector2){ e->x, e->y };
    pull.start_scroll = scroll;
    if (chooser.active && (h->id == ID_PICK_NAME || h->id == ID_PICK_OK || h->id == ID_PICK_CANCEL)) return;
    if (h->id == ID_ITEM && h->arg < nentries) {
        int i = h->arg;
        if (e->mods & MOD_CTRL) {
            // Unselecting waits for the release, so Ctrl can drag a copy.
            if (entries[i].selected) pull.untoggle = i;
            else entries[i].selected = true;
            anchor = cursor = i;
        } else if ((e->mods & MOD_SHIFT) && anchor >= 0) {
            int a = -1, b = -1;
            for (int k = 0; k < nshown; k++) {
                if (shown[k] == anchor) a = k;
                if (shown[k] == i) b = k;
            }
            if (a < 0) a = b;
            for (int k = 0; k < nshown; k++)
                entries[shown[k]].selected = k >= (a < b ? a : b) && k <= (a < b ? b : a);
            cursor = i;
        } else if (!entries[i].selected) {
            select_only(i);
        }
        pull.armed = !(e->mods & MOD_SHIFT) && !in_trash() && entries[i].selected;
    } else if (h->id == ID_CONTENT) {
        if (!(e->mods & MOD_CTRL)) {
            for (int i = 0; i < nentries; i++) entries[i].selected = false;
            anchor = cursor = -1;
        }
        for (int i = 0; i < nentries; i++) entries[i].kept = entries[i].selected;
        pull.band = true;
    }
}

static void click(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_BACK: history(back, &nback, fwd, &nfwd); break;
    case ID_FWD: history(fwd, &nfwd, back, &nback); break;
    case ID_UP: go_up(); break;
    case ID_RELOAD: scan(); break;
    case ID_CRUMB: go(crumb_paths[h->arg]); break;
    case ID_PATH:
        if (!in_trash()) app_prompt(_("Go to folder"), cwd, _("Go"), go);
        break;
    case ID_NEW: {
        MenuItem m[] = { { _("Folder"), "folder", NULL, M_NEW_FOLDER }, { _("Text document"), "document", NULL, M_NEW_FILE } };
        app_menu(h->r.x, h->r.y + h->r.height + 2, m, 2, menu_action);
        break;
    }
    case ID_CUT: clip_set(true); break;
    case ID_COPY: clip_set(false); break;
    case ID_PASTE: paste(); break;
    case ID_RENAME: start_rename(); break;
    case ID_DELETE: delete_selected(false); break;
    case ID_SORT_MENU: {
        MenuItem m[] = {
            { _("Name"), sort_key == 0 ? "check" : NULL, NULL, M_SORT_NAME },
            { _("Date modified"), sort_key == 1 ? "check" : NULL, NULL, M_SORT_DATE },
            { _("Size"), sort_key == 2 ? "check" : NULL, NULL, M_SORT_SIZE },
        };
        app_menu(h->r.x, h->r.y + h->r.height + 2, m, 3, menu_action);
        break;
    }
    case ID_VIEW: {
        MenuItem m[] = {
            { _("Icons"), list_view ? "grid" : "check", NULL, M_ICONS },
            { _("Details"), list_view ? "check" : "list", NULL, M_DETAILS },
            { .separator = true },
            { _("Show hidden items"), show_hidden ? "check" : "eye", NULL, M_HIDDEN },
        };
        app_menu(h->r.x, h->r.y + h->r.height + 2, m, 4, menu_action);
        break;
    }
    case ID_RESTORE: restore_selected(); break;
    case ID_EMPTY: confirm_empty(); break;
    case ID_PLACE: go(place_path(h->arg)); break;
    case ID_SORT:
        sort_key = h->arg;
        scan();
        break;
    case ID_PICK_CANCEL: chooser_cancel(); break;
    case ID_PICK_OK: chooser_confirm(); break;
    case ID_OW_SCRIM: openwith_close(); break;
    case ID_OW_PANEL: break;
    case ID_OW_APP:
        openwith.sel = h->arg;
        if (e->clicks >= 2) openwith_choose(false);
        break;
    case ID_OW_MORE:
        openwith.more = !openwith.more;
        openwith.scroll = 0;
        memset(&openwith.smooth, 0, sizeof openwith.smooth);
        openwith_fill(openwith.more);
        break;
    case ID_OW_BROWSE: app_prompt(_("App command"), "", _("Add"), openwith_custom); break;
    case ID_OW_ONCE: openwith_choose(false); break;
    case ID_OW_ALWAYS: openwith_choose(true); break;
    case ID_OW_CANCEL: openwith_close(); break;
    case ID_ITEM:
        if (!(e->mods & (MOD_CTRL | MOD_SHIFT))) {
            select_only(h->arg);
            if (chooser.active && chooser.save && !entries[h->arg].is_dir)
                tf_set(&chooser.name, entries[h->arg].name);
            if (e->clicks >= 2) open_entry(&entries[h->arg]);
        }
        break;
    }
}

static void context(Ui *u, const Hit *h, const Event *e)
{
    if (openwith.active) return;
    if (h->id == ID_ITEM) {
        Entry *en = &entries[h->arg];
        if (!en->selected) select_only(h->arg);
        if (in_trash()) {
            MenuItem m[] = {
                { _("Restore"), "restart", NULL, M_RESTORE },
                { _("Delete permanently"), "trash", NULL, M_DELETE, .danger = true },
                { .separator = true },
                { _("Properties"), "info", NULL, M_PROPS },
            };
            app_menu(e->x, e->y, m, 4, menu_action);
            return;
        }
        MenuItem m[20];
        int n = 0;
        const char *def_name = !chooser.active && !en->is_dir ? mime_default_name(en->name) : NULL;
        const char *def_id = !chooser.active && !en->is_dir ? mime_default_id(en->name) : NULL;
        m[n++] = (MenuItem){ _("Open"), "external", def_name && def_name[0] ? def_name : NULL, M_OPEN };
        if (!chooser.active && !en->is_dir) {
            int nc = mime_apps_for(en->name, ow_menu_apps, 4);
            for (int k = 0; k < nc; k++)
                m[n++] = (MenuItem){ ow_menu_apps[k].name, NULL,
                                     def_id && !strcasecmp(ow_menu_apps[k].id, def_id) ? _("Default") : NULL,
                                     M_OW_APP + k, .icon = ow_menu_icon };
            m[n++] = (MenuItem){ _("Choose another app…"), "external", NULL, M_OPEN_WITH };
            m[n++] = (MenuItem){ .separator = true };
        }
        if (en->is_dir) m[n++] = (MenuItem){ _("Open in Terminal"), "terminal", NULL, M_TERMINAL };
        else m[n++] = (MenuItem){ _("Edit in Notepad"), "rename", NULL, M_EDIT };
        m[n++] = (MenuItem){ .separator = true };
        m[n++] = (MenuItem){ _("Cut"), "cut", NULL, M_CUT };
        m[n++] = (MenuItem){ _("Copy"), "copy", NULL, M_COPY };
        m[n++] = (MenuItem){ .separator = true };
        m[n++] = (MenuItem){ _("Rename"), "rename", NULL, M_RENAME };
        m[n++] = (MenuItem){ _("Move to Trash"), "trash", NULL, M_TRASH, .danger = true };
        m[n++] = (MenuItem){ .separator = true };
        pins_load();
        PinItem it = pins_item_for_path(en->path);
        m[n++] = pins_find(it.kind, it.value, NULL) >= 0 ? (MenuItem){ _("Unpin from Start"), "unpin", NULL, M_PIN }
                                                         : (MenuItem){ _("Pin to Start"), "pin", NULL, M_PIN };
        if (en->is_dir) m[n++] = (MenuItem){ _("Change icon…"), "image", NULL, M_CHANGE_ICON };
        m[n++] = (MenuItem){ _("Properties"), "info", NULL, M_PROPS };
        app_menu(e->x, e->y, m, n, menu_action);
    } else if (h->id == ID_CONTENT) {
        for (int i = 0; i < nentries; i++) entries[i].selected = false;
        if (in_trash()) {
            MenuItem m[] = { { _("Empty Trash"), "trash", NULL, M_EMPTY, .danger = true },
                             { _("Refresh"), "refresh", NULL, M_REFRESH } };
            app_menu(e->x, e->y, m, 2, menu_action);
            return;
        }
        MenuItem m[] = {
            { _("New folder"), "folder", NULL, M_NEW_FOLDER },
            { _("New text document"), "document", NULL, M_NEW_FILE },
            { .separator = true },
            { _("Paste"), "paste", NULL, M_PASTE, .disabled = !fileclip_ready() },
            { _("Select all"), "check", NULL, M_SELECT_ALL },
            { .separator = true },
            { show_hidden ? _("Hide hidden items") : _("Show hidden items"), "eye", NULL, M_HIDDEN },
            { _("Refresh"), "refresh", NULL, M_REFRESH },
            { _("Open in Terminal"), "terminal", NULL, M_TERMINAL },
            { _("Properties"), "info", NULL, M_PROPS },
        };
        app_menu(e->x, e->y, m, 10, menu_action);
    }
}

static void move_selection(int by, bool extend)
{
    if (!nshown) return;
    int k = -1, a = -1;
    for (int i = 0; i < nshown; i++) {
        if (shown[i] == cursor) k = i;
        if (shown[i] == anchor) a = i;
    }
    k = k < 0 ? (by >= 100000 ? nshown - 1 : 0) : k + by; // End with nothing selected
    if (k < 0) k = 0;
    if (k >= nshown) k = nshown - 1;
    if (extend && a >= 0) {
        for (int i = 0; i < nshown; i++) entries[shown[i]].selected = i >= (a < k ? a : k) && i <= (a < k ? k : a);
        cursor = shown[k];
    } else
        select_only(shown[k]);
    reveal_cursor();
}

static void reveal_cursor(void)
{
    int k = 0;
    while (k < nshown && shown[k] != cursor) k++;
    if (k == nshown) return;
    float rh = list_view ? ROW_H : CELL;
    float y = (list_view ? k : k / cols) * rh;
    if (y < scroll) scroll = y;
    float view = app_win->height - TOOL_H - CMD_H - STATUS_H - (list_view ? LIST_TOP : 16);
    if (y + rh > scroll + view) scroll = y + rh - view;
}

static void new_window(void)
{
    char q[1600], cmd[1700];
    shell_quote(q, sizeof q, cwd);
    snprintf(cmd, sizeof cmd, "exec winlose-app files %s", q);
    spawn(cmd);
}

static void copy_paths(void)
{
    char text[8192] = "";
    for (int i = 0; i < nentries; i++)
        if (entries[i].selected) {
            size_t len = strlen(text);
            snprintf(text + len, sizeof text - len, "%s%s", len ? "\n" : "", entries[i].path);
        }
    wl_copy(text[0] ? text : cwd);
}

// Menu or Shift+F10: the context menu of the selection, or of the folder.
static bool keyboard_menu(Ui *u)
{
    if (search_focus || openwith.active) return false;
    int i = cursor >= 0 && cursor < nentries && entries[cursor].selected ? cursor : -1;
    for (int k = 0; i < 0 && k < nshown; k++)
        if (entries[shown[k]].selected) i = shown[k];
    const Hit *at = i >= 0 ? ui_hit_of(u, ID_ITEM, i) : NULL;
    if (!at) at = ui_hit_of(u, ID_CONTENT, 0);
    if (!at || at->r.width <= 0) return false;
    Hit h = *at;
    bool item = h.id == ID_ITEM;
    Event ev = { .type = EV_RELEASE, .button = MOUSE_BTN_RIGHT,
                 .x = item ? h.r.x + h.r.width / 2 : h.r.x + 24, .y = item ? h.r.y + h.r.height / 2 : h.r.y + 24 };
    context(u, &h, &ev);
    return true;
}

static void go_to_folder(void)
{
    if (!in_trash()) app_prompt(_("Go to folder"), cwd, _("Go"), go);
}

static bool key(const Event *e)
{
    if (openwith.active) {
        if (e->sym == XKB_KEY_Escape) openwith_close();
        else if (e->sym == XKB_KEY_Up) {
            openwith.sel = openwith.sel > 0 ? openwith.sel - 1 : openwith.n - 1;
            reveal_openwith();
        } else if (e->sym == XKB_KEY_Down) {
            openwith.sel = openwith.sel < openwith.n - 1 ? openwith.sel + 1 : 0;
            reveal_openwith();
        } else if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter)
            openwith_choose((e->mods & MOD_SHIFT) != 0);
        return true;
    }
    bool ctrl = e->mods & MOD_CTRL, alt = e->mods & MOD_ALT, shift = e->mods & MOD_SHIFT;
    if (renaming[0]) {
        if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter || e->sym == XKB_KEY_Tab) finish_rename(true);
        else if (e->sym == XKB_KEY_Escape) finish_rename(false);
        else tf_key(&rename_field, e);
        return true;
    }
    if ((pull.dragging || pull.band) && e->sym == XKB_KEY_Escape) {
        pull.armed = pull.dragging = pull.band = false;
        return true;
    }
    if (search_focus) {
        if (e->sym == XKB_KEY_Escape) {
            tf_set(&search, "");
            search_focus = false;
            filter();
            return true;
        }
        if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_Down) {
            search_focus = false;
            if (nshown) select_only(shown[0]);
            return true;
        }
        bool used = tf_key(&search, e);
        if (used) {
            scroll = 0;
            filter();
        }
        return used;
    }
    if (chooser.active && chooser_name_focus) {
        if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) { chooser_confirm(); return true; }
        if (e->sym == XKB_KEY_Escape) { chooser_name_focus = false; return true; }
        if (tf_key(&chooser.name, e)) return true;
    }
    if (ctrl) {
        switch (e->sym) {
        case XKB_KEY_c:
            if (shift) copy_paths();
            else clip_set(false);
            return true;
        case XKB_KEY_x: clip_set(true); return true;
        case XKB_KEY_v: paste(); return true;
        case XKB_KEY_a: select_all(); return true;
        case XKB_KEY_h: show_hidden = !show_hidden; scan(); return true;
        case XKB_KEY_l: go_to_folder(); return true;
        case XKB_KEY_e:
        case XKB_KEY_f: search_focus = true; return true;
        case XKB_KEY_n:
            if (!shift) new_window();
            else if (!in_trash()) new_item(true);
            return true;
        case XKB_KEY_2:
        case XKB_KEY_6: // Explorer's large icons and details
            if (!shift) return false;
            menu_action(e->sym == XKB_KEY_6 ? M_DETAILS : M_ICONS);
            return true;
        default: return false;
        }
    }
    if (alt) {
        if (e->sym == XKB_KEY_Left) history(back, &nback, fwd, &nfwd);
        else if (e->sym == XKB_KEY_Right) history(fwd, &nfwd, back, &nback);
        else if (e->sym == XKB_KEY_Up) go_up();
        else if (e->sym == XKB_KEY_Return) properties();
        else if (e->sym == XKB_KEY_d) go_to_folder();
        else return false;
        return true;
    }
    switch (e->sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: open_selected(); return true;
    case XKB_KEY_BackSpace: history(back, &nback, fwd, &nfwd); return true;
    case XKB_KEY_F2: start_rename(); return true;
    case XKB_KEY_F3: search_focus = true; return true;
    case XKB_KEY_F4: go_to_folder(); return true;
    case XKB_KEY_F5: scan(); return true;
    case XKB_KEY_Delete: delete_selected(shift); return true;
    case XKB_KEY_Left: move_selection(-1, shift); return true;
    case XKB_KEY_Right: move_selection(1, shift); return true;
    case XKB_KEY_Up: move_selection(-cols, shift); return true;
    case XKB_KEY_Down: move_selection(cols, shift); return true;
    case XKB_KEY_Home: move_selection(-100000, shift); return true;
    case XKB_KEY_End: move_selection(100000, shift); return true;
    case XKB_KEY_Escape:
        for (int i = 0; i < nentries; i++) entries[i].selected = false;
        return true;
    }
    if (e->text[0]) { // type to select by prefix
        double now = now_s();
        if (now - typed_at > 1.0) typed[0] = 0;
        typed_at = now;
        size_t len = strlen(typed);
        snprintf(typed + len, sizeof typed - len, "%s", e->text);
        for (int k = 0; k < nshown; k++)
            if (!strncasecmp(entries[shown[k]].name, typed, strlen(typed))) {
                anchor = cursor = shown[k];
                move_selection(0, false);
                break;
            }
        return true;
    }
    return false;
}

static void scroll_view(const Event *e)
{
    if (openwith.active) {
        smooth_event(&openwith.smooth, &openwith.scroll, e, openwith.scroll_max);
        return;
    }
    if (e->x < side_width(app_win->width) && e->y > TOOL_H + CMD_H) {
        smooth_event(&side_smooth, &side_scroll, e, side_max);
        return;
    }
    smooth_event(&smooth, &scroll, e, scroll_max);
}

static int watch_fd(void) { return directory_watch; }

static void watch_pump(void)
{
    if (directory_watch < 0) return;
    char events[4096];
    for (;;) {
        ssize_t n = read(directory_watch, events, sizeof events);
        if (n > 0) {
            directory_changed = true;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN) {
            fprintf(stderr, "winlose-files: folder watch failed\n");
            close(directory_watch);
            directory_watch = -1;
        }
        break;
    }
    if (directory_changed && !renaming[0]) {
        directory_changed = false;
        scan();
    }
}

static void init(int argc, char **argv)
{
    char path[1200] = "", suggest[256] = "";
    str_copy(path, sizeof path, home_dir());

    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--chooser") && i + 1 < argc) {
            chooser.active = true;
            str_copy(chooser.out, sizeof chooser.out, argv[++i]);
        } else if (!strcmp(a, "--save")) {
            chooser.active = true;
            chooser.save = true;
            if (i + 1 < argc && (argv[i + 1][0] == '0' || argv[i + 1][0] == '1') && !argv[i + 1][1])
                chooser.save = argv[++i][0] == '1';
        } else if (!strcmp(a, "--directory")) {
            chooser.active = true;
            chooser.directory = true;
            if (i + 1 < argc && (argv[i + 1][0] == '0' || argv[i + 1][0] == '1') && !argv[i + 1][1])
                chooser.directory = argv[++i][0] == '1';
        } else if (!strcmp(a, "--multiple")) {
            chooser.active = true;
            chooser.multiple = true;
            if (i + 1 < argc && (argv[i + 1][0] == '0' || argv[i + 1][0] == '1') && !argv[i + 1][1])
                chooser.multiple = argv[++i][0] == '1';
        } else if (!strcmp(a, "--name") && i + 1 < argc) {
            str_copy(suggest, sizeof suggest, argv[++i]);
        } else if (!strcmp(a, "--path") && i + 1 < argc) {
            str_copy(path, sizeof path, argv[++i]);
        } else if (a[0] != '-') {
            str_copy(path, sizeof path, a);
        }
    }

    if (!strncmp(path, "file://", 7)) memmove(path, path + 7, strlen(path + 7) + 1);
    if (strcmp(path, TRASH) && !dir_exists(path)) {
        // for save dialogs the path may be a suggested file name
        if (chooser.save) {
            char *slash = strrchr(path, '/');
            if (slash && slash[1]) {
                if (!suggest[0]) str_copy(suggest, sizeof suggest, slash + 1);
                *slash = 0;
                if (!path[0]) str_copy(path, sizeof path, "/");
            }
        }
        if (strcmp(path, TRASH) && !dir_exists(path)) str_copy(path, sizeof path, home_dir());
    }
    if (strcmp(path, TRASH)) {
        char *real = realpath(path, NULL);
        if (real) {
            str_copy(path, sizeof path, real);
            free(real);
        }
    }
    if (chooser.save) tf_set(&chooser.name, suggest);
    chooser_name_focus = chooser.save;
    show_folder(path);
}

const AppDef files_app = {
    .name = "files", .title = N_("Files"), .retitle = retitle, .width = 900, .height = 560, .init = init, .draw = draw, .press = press,
    .click = click, .context = context, .key = key, .scroll = scroll_view, .drag = drag_items,
    .release = drop,
    .watch_fd = watch_fd, .watch_pump = watch_pump,
    .keyboard_menu = keyboard_menu,
};
