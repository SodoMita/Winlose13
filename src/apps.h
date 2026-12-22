#ifndef WINLOSE_APPS_H
#define WINLOSE_APPS_H

#include <stdbool.h>

typedef struct {
    char id[128];        // desktop file name without ".desktop"
    char name[128];
    char exec[512];
    char icon[256];
    char wmclass[128];
    char icon_file[600]; // resolved PNG or WebP, "" if none
    char builtin[64];    // bundled icon name, "" if none
    char categories[256]; // freedesktop Categories=
    char keywords[256];  // GenericName= and Keywords=, for search
    char path[600];      // the .desktop file
    bool terminal, nodisplay;
} App;

void apps_scan(void);
int apps_count(void);
const App *apps_get(int i);
const App *apps_find(const char *id);
const App *apps_match(const char *app_id);    // match a window's app_id
void apps_launch(const App *a);
void apps_launch_id(const char *id);
void apps_draw_icon(const App *a, const char *fallback, float x, float y, float size);

#endif
