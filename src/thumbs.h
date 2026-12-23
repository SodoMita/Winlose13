// Previews of our own windows for the taskbar, Task View and Snap Assist.
// labwc cannot capture single windows, so each app publishes a small copy of
// itself in XDG_RUNTIME_DIR; other programs' windows show their icon instead.
#ifndef WINLOSE_THUMBS_H
#define WINLOSE_THUMBS_H

#include "raylib.h"

#define THUMB_W 400
#define THUMB_H 260

void thumb_publish(const char *app_id, const char *title, Image *img); // shrinks img
void thumb_unpublish(void);
// The preview of the window with this app_id and title, or NULL.
const Texture2D *thumb_find(const char *app_id, const char *title);

#endif
