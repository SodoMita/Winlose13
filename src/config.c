#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "config.h"
#include "gfx.h"
#include "util.h"

Config cfg;

static void defaults(void)
{
    cfg = (Config){
        .dark = false,
        .accent = 0x0078D4, // Windows' default blue
        .center_taskbar = true,
        .floating_taskbar = false,
        .show_widgets = false,
        .show_search = true,
        .show_taskview = true,
        .clock24 = true,
        .desktop_icons = 1,
    };
    str_copy(cfg.icon_theme, sizeof cfg.icon_theme, "winlose");
    str_copy(cfg.wallpaper, sizeof cfg.wallpaper, "auto");
    str_copy(cfg.start_pinned, sizeof cfg.start_pinned, "auto");
    str_copy(cfg.start_view, sizeof cfg.start_view, "category");
    str_copy(cfg.start_size, sizeof cfg.start_size, "auto");
    cfg.start_show_pinned = cfg.start_show_recent = cfg.start_show_all = true;
    cfg.start_recent_apps = cfg.start_recent_files = cfg.start_most_used = cfg.start_phone = true;
    str_copy(cfg.start_folders, sizeof cfg.start_folders, "settings,documents,downloads,pictures");
    str_copy(cfg.search_url, sizeof cfg.search_url, "https://duckduckgo.com/?q=%s");
    str_copy(cfg.font_render, sizeof cfg.font_render, "system");
    str_copy(cfg.font_family, sizeof cfg.font_family, "system");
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
        else if (!strcmp(k, "accent")) cfg.accent = (unsigned)strtoul(v[0] == '#' ? v + 1 : v, NULL, 16);
        else if (!strcmp(k, "wallpaper")) str_copy(cfg.wallpaper, sizeof cfg.wallpaper, v);
        else if (!strcmp(k, "taskbar_align")) cfg.center_taskbar = strcmp(v, "left") != 0;
        else if (!strcmp(k, "taskbar_floating")) cfg.floating_taskbar = parse_bool(v);
        else if (!strcmp(k, "show_widgets")) cfg.show_widgets = parse_bool(v);
        else if (!strcmp(k, "show_search")) cfg.show_search = parse_bool(v);
        else if (!strcmp(k, "show_taskview")) cfg.show_taskview = parse_bool(v);
        else if (!strcmp(k, "clock24")) cfg.clock24 = parse_bool(v);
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
    fprintf(f, "wallpaper=%s\n", cfg.wallpaper);
    fprintf(f, "taskbar_align=%s\n", cfg.center_taskbar ? "center" : "left");
    fprintf(f, "taskbar_floating=%s\n", cfg.floating_taskbar ? "true" : "false");
    fprintf(f, "show_widgets=%s\n", cfg.show_widgets ? "true" : "false");
    fprintf(f, "show_search=%s\n", cfg.show_search ? "true" : "false");
    fprintf(f, "show_taskview=%s\n", cfg.show_taskview ? "true" : "false");
    fprintf(f, "clock24=%s\n", cfg.clock24 ? "true" : "false");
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
    file_replace_end(f, target);
}

Color config_accent(void) { return gfx_rgb(cfg.accent); }

const StartPlace start_places[NPLACES] = {
    { "settings", "Settings", "gear", NULL },
    { "files", "File Explorer", "folder", NULL },
    { "documents", "Documents", "document", "DOCUMENTS" },
    { "downloads", "Downloads", "download", "DOWNLOAD" },
    { "music", "Music", "music", "MUSIC" },
    { "pictures", "Pictures", "image", "PICTURES" },
    { "videos", "Videos", "video", "VIDEOS" },
    { "network", "Network", "ethernet", NULL },
    { "home", "Personal folder", "home", NULL },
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
    const char *w = cfg.wallpaper;
    if (!w[0] || !strcmp(w, "auto")) w = cfg.dark ? "bloom-dark.webp" : "bloom-light.webp";
    if (w[0] == '/') str_copy(out, n, w);
    else snprintf(out, n, "%s/wallpapers/%s", asset_dir(), w);
    if (!file_exists(out)) snprintf(out, n, "%s/wallpapers/bloom-light.webp", asset_dir());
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
