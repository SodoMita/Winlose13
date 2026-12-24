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
    char mimetypes[1024]; // freedesktop MimeType=, ";" separated
    char names[384];     // other names, ";" separated: untranslated or in the keyboard's languages
    char keywords[768];  // GenericName=, Keywords= and the program run, for search
    char cwd[256];       // Path=, where to run it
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

// How often each app has been opened lately, for "Most used" and search.
void apps_uses_load(void);
int apps_uses(const char *id);      // 0 if never
double apps_weight(const char *id); // launches, each worth half as much every two weeks

// The apps the user hid from Start.
void apps_hidden_load(void);
bool apps_hidden(const char *id);
void apps_set_hidden(const char *id, bool hide); // saves
int apps_hidden_count(void);
const char *apps_hidden_id(int i);
void apps_draw_icon(const App *a, const char *fallback, float x, float y, float size);

#endif
