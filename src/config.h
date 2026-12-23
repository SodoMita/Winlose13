#ifndef WINLOSE_CONFIG_H
#define WINLOSE_CONFIG_H

#include <stdbool.h>
#include "raylib.h"

typedef struct {
    bool dark;
    char language[16];          // "auto" (the system's) or a catalog such as "ru"
    unsigned accent;            // 0xRRGGBB
    char wallpaper[512];        // "auto" or a file path / bundled name
    char wallpaper_mode[16];    // "fill", "fit", "crop-h" (crop left/right), "crop-v" (crop top/bottom)
    bool show_desktop;          // show desktop icons layer
    bool show_wallpaper;        // draw wallpaper background
    bool center_taskbar;
    bool floating_taskbar;
    bool show_widgets;
    bool show_search;
    bool show_taskview;
    bool clock24;
    bool clock_seconds;
    bool clock_date;
    char clock_date_format[64]; // strftime format; empty = default
    long long clock_year_offset; // added to displayed year
    char clock_era[32];         // label shown after year, e.g. "AD"
    bool clock_show_era;
    bool dnd;
    bool night_light;
    bool volume_boost;          // allow volume above 100%
    char pinned[1024];          // comma separated desktop ids
    char start_pinned[2048];    // the same for Start, or "auto"
    char start_view[16];        // Start's All apps: "category", "grid" or "list"
    // Start, as in Settings > Start
    char start_size[8];         // "auto", "small" or "large"
    bool start_show_pinned, start_show_recent, start_show_all;
    bool start_recent_apps;     // Recent lists newly installed apps,
    bool start_recent_files;    // and recent files, as do jump lists
    bool start_most_used;       // All starts with the most used apps
    bool start_hide_account;    // no name and picture in the footer
    bool start_phone;           // the linked phone's button (KDE Connect)
    bool start_pins_all;        // Pinned was left expanded
    char start_folders[160];    // folders next to power, comma separated
    char search_url[256];       // Start's web search, %s is the query
    char icon_theme[64];        // "winlose" (built in) or an installed theme's folder name
    bool theme_symbols;         // interface symbols from the icon theme too
    int desktop_icons;          // 0 small, 1 medium, 2 large
    char font_render[16];       // "system", "sharp", or "smooth" (SDF-like)
    char font_family[16];       // "system", "segoe", or "inter"
    char scroll_mode[16];       // "inertia" or "smooth"
    float scroll_force;         // wheel impulse: added px/s per scroll unit
    float scroll_drag;          // exponential decay (1/s), FPS-independent
    float scroll_weight;        // mass: impulse is divided by this
    float scroll_smooth;        // force smoothing amount (s), 0 = instant
} Config;

typedef struct {
    char name[64];          // output name/model (matches ShellOutput.name)
    char wallpaper[512];    // empty = use global default
    char wallpaper_mode[16]; // empty = use global default
    char show_wallpaper[8];  // "default", "true", "false"
} DisplayCfg;

#define MAX_DISPLAY_CFG 8
extern DisplayCfg display_cfgs[MAX_DISPLAY_CFG];
extern int ndisplay_cfgs;

extern Config cfg;

void config_load(void);
void config_save(void);
void config_path(char *out, size_t n);
long long config_stamp(void);   // changes whenever the settings or chosen icons do
Color config_accent(void);
void config_wallpaper_path(char *out, size_t n);
void config_wallpaper_path_for(const char *output_name, char *out, size_t n);
const char *config_wallpaper_mode_for(const char *output_name);
bool config_show_wallpaper_for(const char *output_name);
DisplayCfg *config_display_get(const char *name, bool create);
bool config_is_pinned(const char *id);
void config_set_pinned(const char *id, bool pinned);

// The folders Start can show next to the power button, in Windows' order.
typedef struct {
    const char *key, *label, *glyph;
    const char *dir; // for user_dir(), or NULL
} StartPlace;

#define NPLACES 9
extern const StartPlace start_places[NPLACES];
bool config_has_place(const char *key);
void config_set_place(const char *key, bool shown);

#endif
