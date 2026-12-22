// Icons the way KDE handles them. An icon theme (freedesktop Icon Theme
// Specification) covers applications, places, file types and, if wanted, the
// interface symbols; any single item can be given an icon of its own; and the
// bundled Winlose13 art is the default theme and the last resort.
//
// gfx_appicon() and gfx_glyph(), declared in gfx.h, are implemented here too.
#ifndef WINLOSE_ICONS_H
#define WINLOSE_ICONS_H

#include <stdbool.h>
#include <stddef.h>

#include "apps.h"

#define ICONS_BUILTIN "winlose" // the bundled art, as a theme id

void icons_reload(void);         // after the settings, the choices or the themes changed
unsigned icons_generation(void); // counts reloads, for whoever holds on to names
bool icons_themed(void);         // an installed theme is in use

/* ---- drawing: your choice, else the theme's icon, else the bundled one ---- */
void icons_draw_file(const char *path, bool is_dir, float x, float y, float size);
void icons_draw_app(const App *a, const char *fallback, float x, float y, float size);
bool icons_app_known(const App *a); // false: it would get a letter
// A theme icon name, a picture file or "winlose:<art>". False if there is no such thing.
bool icons_draw_named(const char *spec, float x, float y, float size);

/* ---- themes ---- */
typedef struct {
    char id[64], name[64], comment[160];
    bool user; // added by you, so it can be removed
} IconTheme;
int icons_themes(const IconTheme **out); // the first is the bundled one
// What a theme, not necessarily the one in use, shows for a kind such as "folder".
void icons_draw_theme_sample(const char *theme, const char *kind, float x, float y, float size);
// Moves a theme you added to the Trash. System themes are left alone.
bool icons_remove(const char *id);
// Unpacks a theme archive (.tar.* or .zip) into ~/.local/share/icons.
bool icons_install(const char *archive, char *message, size_t n, char *first_id, size_t nid);

/* ---- names, for the chooser ---- */
typedef enum {
    ICON_ALL, ICON_APPS, ICON_PLACES, ICON_DEVICES, ICON_MIMETYPES, ICON_ACTIONS, ICON_STATUS, ICON_OTHER,
    ICON_CONTEXTS
} IconContext;
int icons_names(IconContext context, const char *const **out); // sorted; valid until icons_reload()

/* ---- your choices, in ~/.config/winlose13/icons.conf ---- */
// Keys are "app:<desktop id>", "kind:<kind>" and "folder:<path>". A value is a
// theme icon name, a file path or "winlose:<art>". A folder's icon is kept in
// its .directory file, as KDE does, when the folder is writable.
const char *icons_custom(const char *key);                 // NULL: none
bool icons_set_custom(const char *key, const char *value); // NULL: back to the default
int icons_custom_keys(const char *const **out);            // sorted
void icons_draw_key(const char *key, float x, float y, float size); // what it looks like now
void icons_label(const char *key, char *out, size_t n);    // "This computer", an app's name...
void icons_choose(const char *key);                        // opens the chooser

#endif
