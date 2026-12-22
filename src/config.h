#ifndef WINLOSE_CONFIG_H
#define WINLOSE_CONFIG_H

#include <stdbool.h>
#include "raylib.h"

typedef struct {
    bool dark;
    unsigned accent;            // 0xRRGGBB
    char wallpaper[512];        // "auto" or a file path / bundled name
    bool center_taskbar;
    bool floating_taskbar;
    bool show_widgets;
    bool show_search;
    bool show_taskview;
    bool clock24;
    bool dnd;
    bool night_light;
    char pinned[1024];          // comma separated desktop ids
    char start_pinned[2048];    // the same for Start, or "auto"
    char start_view[16];        // Start's All apps: "category", "grid" or "list"
    char icon_theme[64];        // "winlose" (built in) or an installed theme's folder name
    bool theme_symbols;         // interface symbols from the icon theme too
    int desktop_icons;          // 0 small, 1 medium, 2 large
} Config;

extern Config cfg;

void config_load(void);
void config_save(void);
void config_path(char *out, size_t n);
long long config_stamp(void);   // changes whenever the settings or chosen icons do
Color config_accent(void);
void config_wallpaper_path(char *out, size_t n);
bool config_is_pinned(const char *id);
void config_set_pinned(const char *id, bool pinned);

#endif
