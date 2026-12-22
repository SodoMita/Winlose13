#ifndef WINLOSE_APPS_H
#define WINLOSE_APPS_H

#include <stdbool.h>

typedef struct {
    char id[128];        // desktop file name without ".desktop"
    char name[128];
    char exec[512];
    char icon[256];
    char wmclass[128];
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
bool apps_read(const char *path, App *out);    // one .desktop file, such as a shortcut

// The "tasks" of a .desktop file's Actions=, shown in jump lists.
typedef struct {
    char name[96];
    char exec[512];
} AppAction;
int apps_actions(const App *a, AppAction *out, int max);
void apps_run(const App *a, const char *exec); // an action's command line
void apps_open(const App *a, const char *path); // the app with a file

// How often each app has been opened, for "Most used".
void apps_uses_load(void);
int apps_uses(const char *id);
void apps_draw_icon(const App *a, const char *fallback, float x, float y, float size);

#endif
