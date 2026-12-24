// Winlose13's own MIME type list and "Open with" associations.
// File types come from this table, never from the system's shared-mime-info
// database; installed .desktop files only supply the apps that can open them.
#ifndef WINLOSE_MIMETYPES_H
#define WINLOSE_MIMETYPES_H

#include <stdbool.h>

#include "apps.h"

// Extension (case-insensitive) -> MIME type and built-in icon kind.
const char *mime_of_name(const char *name);     // "image/png", or "application/octet-stream"
const char *mime_kind(const char *name);        // "file-image", "file-text", ...
const char *mime_extension(const char *name);   // lowercase ".png" or ".tar.gz"; "" if none
const char *mime_generic_icon(const char *mime); // themed icon name for the type

// Saved defaults ("<ext>=<app id>" or "<mime>=<app id>" in open-with.conf).
// An id is a .desktop id, a bundled "winlose-*" app, or "cmd:<command>".
const char *mime_default_id(const char *name);   // NULL when there is no saved default
const char *mime_default_name(const char *name); // display name of the default app
void mime_set_default(const char *name, const char *id); // NULL clears the association
void mime_reload(void);

// Apps offered by "Open with", with the default first.
int mime_apps_for(const char *name, App *out, int max);
bool mime_app_by_id(const char *id, App *out);
void mime_add_custom_app(const char *cmd); // a typed-in command for "Open with"

// Opens a regular file with `id` (NULL: the default app).
void mime_open(const char *path, const char *id);

#endif
