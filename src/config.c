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
        else if (!strcmp(k, "pinned")) str_copy(cfg.pinned, sizeof cfg.pinned, v);
        else if (!strcmp(k, "start_pinned")) str_copy(cfg.start_pinned, sizeof cfg.start_pinned, v);
        else if (!strcmp(k, "start_view")) str_copy(cfg.start_view, sizeof cfg.start_view, v);
        else if (!strcmp(k, "icon_theme")) str_copy(cfg.icon_theme, sizeof cfg.icon_theme, v);
        else if (!strcmp(k, "icon_symbols")) cfg.theme_symbols = !strcmp(v, "theme");
        else if (!strcmp(k, "desktop_icons"))
            cfg.desktop_icons = !strcmp(v, sizes[0]) ? 0 : !strcmp(v, sizes[2]) ? 2 : 1;
    }
    fclose(f);
}

void config_save(void)
{
    char dir[600], path[700], tmp[720];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_config_home());
    mkdir_p(dir);
    config_path(path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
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
    fprintf(f, "pinned=%s\n", cfg.pinned);
    fprintf(f, "start_pinned=%s\n", cfg.start_pinned);
    fprintf(f, "start_view=%s\n", cfg.start_view);
    fprintf(f, "icon_theme=%s\n", cfg.icon_theme);
    fprintf(f, "icon_symbols=%s\n", cfg.theme_symbols ? "theme" : "windows");
    fprintf(f, "desktop_icons=%s\n", sizes[cfg.desktop_icons]);
    fclose(f);
    rename(tmp, path);
}

Color config_accent(void) { return gfx_rgb(cfg.accent); }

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
