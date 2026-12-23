#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps.h"
#include "config.h"
#include "i18n.h"
#include "pins.h"
#include "util.h"

Pin pins[MAX_PINS];
int npins;

static const char *kind_keys[] = { "app", "path", "url", "set", "folder" };
static const char kinds[] = "apusf";

static void pins_path(char *out, size_t n) { snprintf(out, n, "%s/winlose13/start-pins", xdg_config_home()); }

static void clear(void)
{
    for (int i = 0; i < npins; i++) free(pins[i].kids);
    memset(pins, 0, sizeof pins[0] * npins);
    npins = 0;
}

static PinItem make(char kind, const char *value, const char *label)
{
    PinItem it = { .kind = kind };
    str_copy(it.value, sizeof it.value, value);
    str_copy(it.label, sizeof it.label, label ? label : "");
    return it;
}

static bool add_kid(Pin *p, const PinItem *it)
{
    if (p->nkids >= MAX_KIDS) return false;
    p->kids = realloc(p->kids, (p->nkids + 1) * sizeof *p->kids);
    p->kids[p->nkids++] = *it;
    return true;
}

// A folder left with one pin turns back into that pin; an empty one goes.
static void tidy(int at)
{
    if (at < 0 || at >= npins || pins[at].item.kind != 'f' || pins[at].nkids > 1) return;
    if (pins[at].nkids == 1) {
        PinItem it = pins[at].kids[0];
        free(pins[at].kids);
        pins[at] = (Pin){ .item = it };
    } else
        pins_remove(at, -1);
}

// Winlose13's own apps plus well-known ones when installed; everything else is in All.
static void defaults(void)
{
    static const char *first[] = {
        "winlose-files", "firefox", "firefox-esr", "org.mozilla.firefox", "chromium", "google-chrome",
        "winlose-terminal", "winlose-notepad", "winlose-calc", "winlose-photos", "winlose-monitor", "winlose-settings",
        "thunderbird", "org.mozilla.Thunderbird", "libreoffice-writer", "libreoffice-calc", "code", "codium",
        "vlc", "mpv", "gimp", "org.gimp.GIMP", "inkscape", "org.inkscape.Inkscape", "org.telegram.desktop",
        "discord", "steam", "com.obsproject.Studio",
    };
    for (size_t i = 0; i < sizeof first / sizeof *first; i++) {
        const App *a = apps_find(first[i]);
        if (a && !a->nodisplay) pins_add('a', first[i], NULL);
    }
}

void pins_load(void)
{
    clear();
    if (!apps_count()) apps_scan();
    char path[700], line[1200];
    pins_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) { // never changed: the older list, or the defaults
        if (!strcmp(cfg.start_pinned, "auto") || !cfg.start_pinned[0]) {
            defaults();
            return;
        }
        for (const char *p = cfg.start_pinned; *p;) {
            size_t n = strcspn(p, ",");
            char id[128];
            snprintf(id, sizeof id, "%.*s", (int)n, p);
            if (id[0]) pins_add('a', id, NULL);
            p += n + (p[n] == ',');
        }
        return;
    }
    int folder = -1;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        bool inside = line[0] == ' ' || line[0] == '\t';
        char *key = line + strspn(line, " \t"), *value = strchr(key, '=');
        if (!value) continue;
        *value++ = 0;
        int k = 0;
        while (k < 5 && strcmp(key, kind_keys[k])) k++;
        if (k == 5 || !*value) continue;
        char *label = NULL;
        if (kinds[k] == 'u') {
            label = strchr(value, ' ');
            if (label) *label++ = 0;
        }
        PinItem it = make(kinds[k], value, label);
        if (inside && folder >= 0 && kinds[k] != 'f') add_kid(&pins[folder], &it);
        else if (npins < MAX_PINS) {
            pins[npins] = (Pin){ .item = it };
            folder = kinds[k] == 'f' ? npins : -1;
            npins++;
        }
    }
    fclose(f);
    for (int i = npins - 1; i >= 0; i--) tidy(i);
}

static void write_item(FILE *f, const PinItem *it, const char *indent)
{
    const char *k = strchr(kinds, it->kind);
    if (!k) return;
    fprintf(f, "%s%s=%s%s%s\n", indent, kind_keys[k - kinds], it->value, it->label[0] ? " " : "", it->label);
}

void pins_save(void)
{
    char dir[600], path[700], target[2048];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_config_home());
    mkdir_p(dir);
    pins_path(path, sizeof path);
    FILE *f = file_replace_begin(path, target, sizeof target);
    if (!f) return;
    for (int i = 0; i < npins; i++) {
        write_item(f, &pins[i].item, "");
        for (int k = 0; k < pins[i].nkids; k++) write_item(f, &pins[i].kids[k], " ");
    }
    file_replace_end(f, target);
}

bool pins_shown(const PinItem *it)
{
    if (it->kind == 'a') {
        const App *a = apps_find(it->value);
        return a && !a->nodisplay;
    }
    if (it->kind == 'p') return file_exists(it->value) || dir_exists(it->value);
    return true;
}

const char *pins_name(const PinItem *it)
{
    if (it->kind == 'a') {
        const App *a = apps_find(it->value);
        return a ? a->name : it->value;
    }
    if (it->kind == 'p') {
        if (!strcmp(it->value, home_dir())) return user_name();
        if (!strcmp(it->value, "/")) return _("Computer");
        const char *s = strrchr(it->value, '/');
        return s && s[1] ? s + 1 : it->value;
    }
    if (it->kind == 'u') return it->label[0] ? it->label : it->value;
    if (it->kind == 's') return _(it->value); // a command, stored by its English name
    return it->value;
}

PinItem pins_item_for_path(const char *path)
{
    App a;
    if (is_shortcut(path) && apps_read(path, &a)) {
        const App *installed = apps_find(a.id);
        if (installed && !strcmp(installed->exec, a.exec)) return make('a', a.id, NULL);
    }
    return make('p', path, NULL);
}

static bool same(const PinItem *it, char kind, const char *value) { return it->kind == kind && !strcmp(it->value, value); }

int pins_find(char kind, const char *value, int *kid)
{
    if (kid) *kid = -1;
    for (int i = 0; i < npins; i++) {
        if (same(&pins[i].item, kind, value)) return i;
        for (int k = 0; k < pins[i].nkids; k++)
            if (same(&pins[i].kids[k], kind, value)) {
                if (kid) *kid = k;
                return i;
            }
    }
    return -1;
}

void pins_insert(const PinItem *it, int at)
{
    if (npins >= MAX_PINS) return;
    at = at < 0 || at > npins ? npins : at;
    memmove(&pins[at + 1], &pins[at], sizeof *pins * (npins - at));
    pins[at] = (Pin){ .item = *it };
    npins++;
}

bool pins_add(char kind, const char *value, const char *label)
{
    if (npins >= MAX_PINS || strchr(value, '\n') || pins_find(kind, value, NULL) >= 0) return false;
    PinItem it = make(kind, value, label);
    pins_insert(&it, npins);
    return true;
}

void pins_remove(int at, int kid)
{
    if (at < 0 || at >= npins) return;
    if (kid >= 0) {
        Pin *p = &pins[at];
        if (kid >= p->nkids) return;
        memmove(&p->kids[kid], &p->kids[kid + 1], sizeof *p->kids * (p->nkids - kid - 1));
        p->nkids--;
        tidy(at);
        return;
    }
    free(pins[at].kids);
    memmove(&pins[at], &pins[at + 1], sizeof *pins * (npins - at - 1));
    npins--;
    memset(&pins[npins], 0, sizeof *pins);
}

void pins_move(int from, int to)
{
    if (from < 0 || from >= npins || to < 0 || to >= npins || from == to) return;
    Pin p = pins[from];
    if (from < to) memmove(&pins[from], &pins[from + 1], sizeof *pins * (to - from));
    else memmove(&pins[to + 1], &pins[to], sizeof *pins * (from - to));
    pins[to] = p;
}

void pins_move_kid(int at, int from, int to)
{
    if (at < 0 || at >= npins) return;
    Pin *p = &pins[at];
    if (from < 0 || from >= p->nkids || to < 0 || to >= p->nkids || from == to) return;
    PinItem it = p->kids[from];
    if (from < to) memmove(&p->kids[from], &p->kids[from + 1], sizeof it * (to - from));
    else memmove(&p->kids[to + 1], &p->kids[to], sizeof it * (from - to));
    p->kids[to] = it;
}

// Makes the pin at `at` a folder (holding itself) if it is not one yet.
static void to_folder(int at)
{
    Pin *p = &pins[at];
    if (p->item.kind == 'f') return;
    PinItem first = p->item;
    p->item = make('f', _("Folder"), NULL);
    p->nkids = 0;
    p->kids = NULL;
    add_kid(p, &first);
}

void pins_put_in(const PinItem *it, int onto)
{
    if (onto < 0 || onto >= npins || it->kind == 'f') return;
    to_folder(onto);
    add_kid(&pins[onto], it);
}

void pins_merge(int from, int onto)
{
    if (from < 0 || from >= npins || onto < 0 || onto >= npins || from == onto || pins[from].item.kind == 'f') return;
    PinItem it = pins[from].item;
    to_folder(onto);
    if (!add_kid(&pins[onto], &it)) return;
    pins_remove(from, -1);
}

void pins_take_out(int at, int kid, int to)
{
    if (at < 0 || at >= npins || kid < 0 || kid >= pins[at].nkids || npins >= MAX_PINS) return;
    PinItem it = pins[at].kids[kid];
    int before = npins;
    pins_remove(at, kid);
    if (npins < before && to > at) to--; // the folder went away
    pins_insert(&it, to);
}

void pins_ungroup(int at)
{
    if (at < 0 || at >= npins || pins[at].item.kind != 'f') return;
    PinItem *kids = pins[at].kids;
    int n = pins[at].nkids;
    pins[at].kids = NULL;
    pins_remove(at, -1);
    for (int k = 0; k < n; k++) pins_insert(&kids[k], at + k);
    free(kids);
}

void pins_rename(int at, const char *name)
{
    if (at < 0 || at >= npins || pins[at].item.kind != 'f') return;
    str_copy(pins[at].item.value, sizeof pins[at].item.value, name[0] ? name : _("Folder"));
}
