#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "config.h"
#include "gfx.h"
#include "i18n.h"
#include "util.h"

Config cfg;

static void defaults(void)
{
    ndisplay_cfgs = 0;
    memset(display_cfgs, 0, sizeof display_cfgs);
    cfg = (Config){
        .dark = false,
        .accent = 0x0078D4, // Windows' default blue
        .center_taskbar = true,
        .floating_taskbar = false,
        .show_widgets = false,
        .show_search = true,
        .show_taskview = true,
        .clock24 = true,
        .clock_seconds = false,
        .clock_date = true,
        .clock_year_offset = 0,
        .clock_show_era = false,
        .desktop_icons = 1,
        .show_desktop = true,
        .show_wallpaper = true,
    };
    str_copy(cfg.icon_theme, sizeof cfg.icon_theme, "winlose");
    str_copy(cfg.language, sizeof cfg.language, "auto");
    str_copy(cfg.wallpaper, sizeof cfg.wallpaper, "auto");
    str_copy(cfg.wallpaper_mode, sizeof cfg.wallpaper_mode, "fill");
    str_copy(cfg.start_pinned, sizeof cfg.start_pinned, "auto");
    str_copy(cfg.start_view, sizeof cfg.start_view, "category");
    str_copy(cfg.start_size, sizeof cfg.start_size, "auto");
    cfg.start_show_pinned = cfg.start_show_recent = cfg.start_show_all = true;
    cfg.start_recent_apps = cfg.start_recent_files = cfg.start_most_used = cfg.start_phone = true;
    str_copy(cfg.start_folders, sizeof cfg.start_folders, "settings,documents,downloads,pictures");
    str_copy(cfg.search_url, sizeof cfg.search_url, "https://duckduckgo.com/?q=%s");
    str_copy(cfg.font_render, sizeof cfg.font_render, "system");
    str_copy(cfg.font_family, sizeof cfg.font_family, "system");
    str_copy(cfg.scroll_mode, sizeof cfg.scroll_mode, "inertia");
    cfg.scroll_force = 42.0f;   // px/s per scroll unit (~630 px/s per notch)
    cfg.scroll_drag = 8.0f;     // 1/s, faster decay
    cfg.scroll_weight = 1.0f;   // mass
    cfg.scroll_smooth = 0.0f;   // force smoothing time (s), 0 = instant
    str_copy(cfg.pinned, sizeof cfg.pinned,
             "winlose-files,winlose-browser,winlose-terminal,winlose-notepad,winlose-calc,winlose-monitor,winlose-settings");
}

void config_path(char *out, size_t n)
{
    snprintf(out, n, "%s/winlose13/settings.ini", xdg_config_home());
}

static long long file_stamp(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long long)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec : 0;
}

long long config_stamp(void)
{
    char path[700];
    config_path(path, sizeof path);
    unsigned long long stamp = (unsigned long long)file_stamp(path);
    snprintf(path, sizeof path, "%s/winlose13/icons.conf", xdg_config_home());
    stamp = stamp * 31 + (unsigned long long)file_stamp(path);
    snprintf(path, sizeof path, "%s/winlose13/open-with.conf", xdg_config_home());
    return (long long)(stamp * 31 + (unsigned long long)file_stamp(path)); // a mix: may wrap
}

static const char *const sizes[] = { "small", "medium", "large" };

static bool parse_bool(const char *v) { return !strcmp(v, "true") || !strcmp(v, "1") || !strcmp(v, "yes"); }

void config_load(void)
{
    defaults();
    char path[700], line[2200];
    config_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "theme")) cfg.dark = strcmp(v, "light") != 0;
        else if (!strcmp(k, "language")) str_copy(cfg.language, sizeof cfg.language, v);
        else if (!strcmp(k, "accent")) cfg.accent = (unsigned)strtoul(v[0] == '#' ? v + 1 : v, NULL, 16);
        else if (!strcmp(k, "wallpaper")) str_copy(cfg.wallpaper, sizeof cfg.wallpaper, v);
        else if (!strcmp(k, "wallpaper_mode")) str_copy(cfg.wallpaper_mode, sizeof cfg.wallpaper_mode, v);
        else if (!strcmp(k, "show_desktop")) cfg.show_desktop = parse_bool(v);
        else if (!strcmp(k, "show_wallpaper")) cfg.show_wallpaper = parse_bool(v);
        else if (!strcmp(k, "taskbar_align")) cfg.center_taskbar = strcmp(v, "left") != 0;
        else if (!strcmp(k, "taskbar_floating")) cfg.floating_taskbar = parse_bool(v);
        else if (!strcmp(k, "show_widgets")) cfg.show_widgets = parse_bool(v);
        else if (!strcmp(k, "show_search")) cfg.show_search = parse_bool(v);
        else if (!strcmp(k, "show_taskview")) cfg.show_taskview = parse_bool(v);
        else if (!strcmp(k, "clock24")) cfg.clock24 = parse_bool(v);
        else if (!strcmp(k, "clock_seconds")) cfg.clock_seconds = parse_bool(v);
        else if (!strcmp(k, "clock_date")) cfg.clock_date = parse_bool(v);
        else if (!strcmp(k, "clock_date_format")) str_copy(cfg.clock_date_format, sizeof cfg.clock_date_format, v);
        else if (!strcmp(k, "clock_year_offset")) cfg.clock_year_offset = strtoll(v, NULL, 10);
        else if (!strcmp(k, "clock_era")) str_copy(cfg.clock_era, sizeof cfg.clock_era, v);
        else if (!strcmp(k, "clock_show_era")) cfg.clock_show_era = parse_bool(v);
        else if (!strcmp(k, "dnd")) cfg.dnd = parse_bool(v);
        else if (!strcmp(k, "night_light")) cfg.night_light = parse_bool(v);
        else if (!strcmp(k, "volume_boost")) cfg.volume_boost = parse_bool(v);
        else if (!strcmp(k, "pinned")) str_copy(cfg.pinned, sizeof cfg.pinned, v);
        else if (!strcmp(k, "start_pinned")) str_copy(cfg.start_pinned, sizeof cfg.start_pinned, v);
        else if (!strcmp(k, "start_view")) str_copy(cfg.start_view, sizeof cfg.start_view, v);
        else if (!strcmp(k, "start_size")) str_copy(cfg.start_size, sizeof cfg.start_size, v);
        else if (!strcmp(k, "start_show_pinned")) cfg.start_show_pinned = parse_bool(v);
        else if (!strcmp(k, "start_show_recent")) cfg.start_show_recent = parse_bool(v);
        else if (!strcmp(k, "start_show_all")) cfg.start_show_all = parse_bool(v);
        else if (!strcmp(k, "start_recent_apps")) cfg.start_recent_apps = parse_bool(v);
        else if (!strcmp(k, "start_recent_files")) cfg.start_recent_files = parse_bool(v);
        else if (!strcmp(k, "start_most_used")) cfg.start_most_used = parse_bool(v);
        else if (!strcmp(k, "start_hide_account")) cfg.start_hide_account = parse_bool(v);
        else if (!strcmp(k, "start_phone")) cfg.start_phone = parse_bool(v);
        else if (!strcmp(k, "start_pins_all")) cfg.start_pins_all = parse_bool(v);
        else if (!strcmp(k, "start_folders")) str_copy(cfg.start_folders, sizeof cfg.start_folders, v);
        else if (!strcmp(k, "search_url")) str_copy(cfg.search_url, sizeof cfg.search_url, v);
        else if (!strcmp(k, "icon_theme")) str_copy(cfg.icon_theme, sizeof cfg.icon_theme, v);
        else if (!strcmp(k, "icon_symbols")) cfg.theme_symbols = !strcmp(v, "theme");
        else if (!strcmp(k, "desktop_icons"))
            cfg.desktop_icons = !strcmp(v, sizes[0]) ? 0 : !strcmp(v, sizes[2]) ? 2 : 1;
        else if (!strcmp(k, "font_render")) str_copy(cfg.font_render, sizeof cfg.font_render, v);
        else if (!strcmp(k, "font_family")) str_copy(cfg.font_family, sizeof cfg.font_family, v);
        else if (!strcmp(k, "scroll_mode")) str_copy(cfg.scroll_mode, sizeof cfg.scroll_mode, v);
        else if (!strcmp(k, "scroll_force")) cfg.scroll_force = (float)atof(v);
        else if (!strcmp(k, "scroll_drag")) cfg.scroll_drag = (float)atof(v);
        else if (!strcmp(k, "scroll_weight")) cfg.scroll_weight = (float)atof(v);
        else if (!strcmp(k, "scroll_smooth")) cfg.scroll_smooth = (float)atof(v);
        else if (!strncmp(k, "display.", 8)) {
            int idx = atoi(k + 8);
            const char *field = strchr(k + 8, '.');
            if (idx >= 0 && idx < MAX_DISPLAY_CFG && field) {
                field++;
                if (idx >= ndisplay_cfgs) ndisplay_cfgs = idx + 1;
                DisplayCfg *d = &display_cfgs[idx];
                if (!d->show_wallpaper[0]) str_copy(d->show_wallpaper, sizeof d->show_wallpaper, "default");
                if (!strcmp(field, "name")) str_copy(d->name, sizeof d->name, v);
                else if (!strcmp(field, "wallpaper")) str_copy(d->wallpaper, sizeof d->wallpaper, v);
                else if (!strcmp(field, "wallpaper_mode")) str_copy(d->wallpaper_mode, sizeof d->wallpaper_mode, v);
                else if (!strcmp(field, "show_wallpaper")) str_copy(d->show_wallpaper, sizeof d->show_wallpaper, v);
            }
        }
    }
    fclose(f);
}

void config_save(void)
{
    char dir[600], path[700], target[2048];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_config_home());
    mkdir_p(dir);
    config_path(path, sizeof path);
    FILE *f = file_replace_begin(path, target, sizeof target);
    if (!f) return;
    fprintf(f, "# Winlose13 settings\n");
    fprintf(f, "theme=%s\n", cfg.dark ? "dark" : "light");
    fprintf(f, "accent=#%06X\n", cfg.accent);
    fprintf(f, "language=%s\n", cfg.language);
    fprintf(f, "wallpaper=%s\n", cfg.wallpaper);
    fprintf(f, "wallpaper_mode=%s\n", cfg.wallpaper_mode);
    fprintf(f, "show_desktop=%s\n", cfg.show_desktop ? "true" : "false");
    fprintf(f, "show_wallpaper=%s\n", cfg.show_wallpaper ? "true" : "false");
    fprintf(f, "taskbar_align=%s\n", cfg.center_taskbar ? "center" : "left");
    fprintf(f, "taskbar_floating=%s\n", cfg.floating_taskbar ? "true" : "false");
    fprintf(f, "show_widgets=%s\n", cfg.show_widgets ? "true" : "false");
    fprintf(f, "show_search=%s\n", cfg.show_search ? "true" : "false");
    fprintf(f, "show_taskview=%s\n", cfg.show_taskview ? "true" : "false");
    fprintf(f, "clock24=%s\n", cfg.clock24 ? "true" : "false");
    fprintf(f, "clock_seconds=%s\n", cfg.clock_seconds ? "true" : "false");
    fprintf(f, "clock_date=%s\n", cfg.clock_date ? "true" : "false");
    fprintf(f, "clock_date_format=%s\n", cfg.clock_date_format);
    fprintf(f, "clock_year_offset=%lld\n", cfg.clock_year_offset);
    fprintf(f, "clock_era=%s\n", cfg.clock_era);
    fprintf(f, "clock_show_era=%s\n", cfg.clock_show_era ? "true" : "false");
    fprintf(f, "dnd=%s\n", cfg.dnd ? "true" : "false");
    fprintf(f, "night_light=%s\n", cfg.night_light ? "true" : "false");
    fprintf(f, "volume_boost=%s\n", cfg.volume_boost ? "true" : "false");
    fprintf(f, "pinned=%s\n", cfg.pinned);
    fprintf(f, "start_pinned=%s\n", cfg.start_pinned);
    fprintf(f, "start_view=%s\n", cfg.start_view);
    fprintf(f, "start_size=%s\n", cfg.start_size);
    static const char *const yes[] = { "false", "true" };
    fprintf(f, "start_show_pinned=%s\nstart_show_recent=%s\nstart_show_all=%s\n", yes[cfg.start_show_pinned],
            yes[cfg.start_show_recent], yes[cfg.start_show_all]);
    fprintf(f, "start_recent_apps=%s\nstart_recent_files=%s\nstart_most_used=%s\n", yes[cfg.start_recent_apps],
            yes[cfg.start_recent_files], yes[cfg.start_most_used]);
    fprintf(f, "start_hide_account=%s\nstart_phone=%s\nstart_pins_all=%s\n", yes[cfg.start_hide_account],
            yes[cfg.start_phone], yes[cfg.start_pins_all]);
    fprintf(f, "start_folders=%s\n", cfg.start_folders);
    fprintf(f, "search_url=%s\n", cfg.search_url);
    fprintf(f, "icon_theme=%s\n", cfg.icon_theme);
    fprintf(f, "icon_symbols=%s\n", cfg.theme_symbols ? "theme" : "windows");
    fprintf(f, "desktop_icons=%s\n", sizes[cfg.desktop_icons]);
    fprintf(f, "font_render=%s\n", cfg.font_render);
    fprintf(f, "font_family=%s\n", cfg.font_family);
    fprintf(f, "scroll_mode=%s\n", cfg.scroll_mode);
    fprintf(f, "scroll_force=%.6g\n", cfg.scroll_force);
    fprintf(f, "scroll_drag=%.6g\n", cfg.scroll_drag);
    fprintf(f, "scroll_weight=%.6g\n", cfg.scroll_weight);
    fprintf(f, "scroll_smooth=%.6g\n", cfg.scroll_smooth);
    for (int i = 0; i < ndisplay_cfgs; i++) {
        DisplayCfg *d = &display_cfgs[i];
        if (!d->name[0]) continue;
        fprintf(f, "display.%d.name=%s\n", i, d->name);
        fprintf(f, "display.%d.wallpaper=%s\n", i, d->wallpaper);
        fprintf(f, "display.%d.wallpaper_mode=%s\n", i, d->wallpaper_mode);
        fprintf(f, "display.%d.show_wallpaper=%s\n", i, d->show_wallpaper[0] ? d->show_wallpaper : "default");
    }
    file_replace_end(f, target);
}

DisplayCfg display_cfgs[MAX_DISPLAY_CFG];
int ndisplay_cfgs;

Color config_accent(void) { return gfx_rgb(cfg.accent); }

DisplayCfg *config_display_get(const char *name, bool create)
{
    if (!name || !*name) return NULL;
    for (int i = 0; i < ndisplay_cfgs; i++)
        if (!strcmp(display_cfgs[i].name, name)) return &display_cfgs[i];
    if (!create || ndisplay_cfgs >= MAX_DISPLAY_CFG) return NULL;
    DisplayCfg *d = &display_cfgs[ndisplay_cfgs++];
    memset(d, 0, sizeof *d);
    str_copy(d->name, sizeof d->name, name);
    str_copy(d->show_wallpaper, sizeof d->show_wallpaper, "default");
    return d;
}

const char *config_wallpaper_mode_for(const char *output_name)
{
    DisplayCfg *d = config_display_get(output_name, false);
    if (d && d->wallpaper_mode[0]) return d->wallpaper_mode;
    return cfg.wallpaper_mode[0] ? cfg.wallpaper_mode : "fill";
}

bool config_show_wallpaper_for(const char *output_name)
{
    DisplayCfg *d = config_display_get(output_name, false);
    if (d && d->show_wallpaper[0] && strcmp(d->show_wallpaper, "default")) return parse_bool(d->show_wallpaper);
    return cfg.show_wallpaper;
}

static void wallpaper_path_from(const char *w, char *out, size_t n)
{
    if (!w || !w[0] || !strcmp(w, "auto")) w = cfg.dark ? "bloom-dark.webp" : "bloom-light.webp";
    if (w[0] == '/') str_copy(out, n, w);
    else snprintf(out, n, "%s/wallpapers/%s", asset_dir(), w);
    if (!file_exists(out)) snprintf(out, n, "%s/wallpapers/bloom-light.webp", asset_dir());
}

void config_wallpaper_path_for(const char *output_name, char *out, size_t n)
{
    DisplayCfg *d = config_display_get(output_name, false);
    const char *w = (d && d->wallpaper[0]) ? d->wallpaper : cfg.wallpaper;
    wallpaper_path_from(w, out, n);
}

const StartPlace start_places[NPLACES] = {
    { "settings", N_("Settings"), "gear", NULL },
    { "files", N_("File Explorer"), "folder", NULL },
    { "documents", N_("Documents"), "document", "DOCUMENTS" },
    { "downloads", N_("Downloads"), "download", "DOWNLOAD" },
    { "music", N_("Music"), "music", "MUSIC" },
    { "pictures", N_("Pictures"), "image", "PICTURES" },
    { "videos", N_("Videos"), "video", "VIDEOS" },
    { "network", N_("Network"), "ethernet", NULL },
    { "home", N_("Personal folder"), "home", NULL },
};

bool config_has_place(const char *key)
{
    size_t l = strlen(key);
    for (const char *p = cfg.start_folders; *p;) {
        size_t n = strcspn(p, ",");
        if (n == l && !strncmp(p, key, n)) return true;
        p += n + (p[n] == ',');
    }
    return false;
}

void config_set_place(const char *key, bool shown)
{
    char out[sizeof cfg.start_folders] = "";
    size_t len = 0;
    for (int i = 0; i < NPLACES; i++) {
        const char *k = start_places[i].key;
        bool on = !strcmp(k, key) ? shown : config_has_place(k);
        if (on) len += snprintf(out + len, sizeof out - len, "%s%s", len ? "," : "", k);
    }
    str_copy(cfg.start_folders, sizeof cfg.start_folders, out);
}

void config_wallpaper_path(char *out, size_t n)
{
    wallpaper_path_from(cfg.wallpaper, out, n);
}

bool config_is_pinned(const char *id)
{
    size_t l = strlen(id);
    const char *p = cfg.pinned;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == l && !strncmp(p, id, l)) return true;
        p += n + (e ? 1 : 0);
    }
    return false;
}

void config_set_pinned(const char *id, bool pinned)
{
    char out[1024] = "";
    const char *p = cfg.pinned;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n && !(n == strlen(id) && !strncmp(p, id, n))) {
            size_t len = strlen(out);
            snprintf(out + len, sizeof out - len, "%s%.*s", len ? "," : "", (int)n, p);
        }
        p += n + (e ? 1 : 0);
    }
    if (pinned) {
        size_t len = strlen(out);
        snprintf(out + len, sizeof out - len, "%s%s", len ? "," : "", id);
    }
    str_copy(cfg.pinned, sizeof cfg.pinned, out);
}
