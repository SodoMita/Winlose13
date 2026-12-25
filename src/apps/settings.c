// Settings: display & sound, personalization, icons, taskbar, Start,
// notifications, about.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "app.h"
#include "font.h"

#define SIDE 220

enum { PAGE_SYSTEM, PAGE_PERSONAL, PAGE_ICONS, PAGE_TASKBAR, PAGE_START, PAGE_NOTIFY, PAGE_LANGUAGE, PAGE_ABOUT, PAGE_COUNT };
enum {
    ID_NAV = 10, ID_VOL, ID_MUTE, ID_BRIGHT, ID_WIFI, ID_BT, ID_NIGHT, ID_THEME, ID_ACCENT, ID_WALL, ID_BROWSE,
    ID_ALIGN, ID_FLOAT, ID_SEARCH, ID_TASKVIEW, ID_WIDGETS, ID_CLOCK, ID_CLOCK_SECONDS, ID_CLOCK_DATE, ID_CLOCK_ERA, ID_CLOCK_FORMAT, ID_DND, ID_TEST, ID_PINS, ID_FIND,
    ID_ICONTHEME, ID_REMOVETHEME, ID_GETTHEME, ID_SYMBOLS, ID_DESKSIZE, ID_SHOW_DESKTOP, ID_SHOW_WALLPAPER, ID_WALL_MODE, ID_WALL_DISPLAY, ID_ICON, ID_RESET, ID_RESETALL, ID_START_SIZE, ID_START_PINNED, ID_START_RECENT, ID_START_APPS, ID_START_FILES,
    ID_START_ALL, ID_START_MOST, ID_START_PHONE, ID_START_HIDE, ID_ENGINE, ID_UNHIDE, ID_FONT_RENDER, ID_FONT_FAMILY,
    ID_SCROLL_MODE, ID_SCROLL_FORCE, ID_SCROLL_DRAG, ID_SCROLL_WEIGHT, ID_SCROLL_SMOOTH, ID_LANGUAGE,
    ID_START_FOLDER // + the place
};

// keywords: what "Find a setting" matches besides the page name.
static const struct { const char *glyph, *label, *arg; unsigned color; const char *keywords; } pages[PAGE_COUNT] = {
    { "monitor", N_("System"), "system", 0x0078D4,
      N_("display resolution scale brightness night light sound volume mute network wi-fi bluetooth devices") },
    { "palette", N_("Personalization"), "personalization", 0xCA5010,
      N_("theme mode dark light accent color colour background wallpaper picture font text hinting sharp smooth rendering") },
    { "grid", N_("Icons"), "icons", 0x8764B8,
      N_("icon theme kde breeze papirus adwaita install symbols desktop size change custom start button folder trash") },
    { "taskbar", N_("Taskbar"), "taskbar", 0x038387,
      N_("alignment start center left floating search box task view widgets clock 24-hour seconds date format era") },
    { "list", N_("Start"), "start", 0x0067C0,
      N_("menu size small large pinned recent recommended files apps all most used folders power phone account name picture "
      "web search engine") },
    { "bell", N_("Notifications"), "notifications", 0xC19C00, N_("do not disturb focus alerts test") },
    { "clock", N_("Time & language"), "language", 0x744DA9, N_("display language translation locale region english") },
    { "info", N_("About"), "about", 0x5C6E85,
      N_("device name operating system kernel processor memory storage session version") },
};

static const unsigned accents[] = { 0x0078D4, 0x8E8CD8, 0x00B7C3, 0x107C10, 0xF7630C, 0xD13438, 0xE3008C, 0x744DA9, 0x69797E };

static int page;
static double refresh_at;
static float scroll, scroll_max;
static Smooth smooth;
static Rectangle vol_rect, bright_rect;
static TextField find; // "Find a setting"
static bool find_focus;
static TextField scroll_force_field, scroll_drag_field, scroll_weight_field, scroll_smooth_field;
static bool scroll_force_focus, scroll_drag_focus, scroll_weight_focus, scroll_smooth_focus;
static TextField clock_fmt_field;
static bool clock_fmt_focus;

typedef struct {
    char path[700];
    char value[512];    // what goes into cfg.wallpaper
    Texture2D thumb;
} Wall;

static Wall walls[12];
static int nwalls;
static int selected_display = -1; /* -1 = all displays (global default) */

static void detect_displays(void)
{
    FILE *f = popen("wlr-randr 2>/dev/null | awk '/^[^ ]+ \"[^\"]+\"/{print $1}'", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0]) config_display_get(line, true);
        }
        pclose(f);
    }
    f = popen("xrandr --query 2>/dev/null | awk '/ connected/{print $1}'", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0]) config_display_get(line, true);
        }
        pclose(f);
    }
}

static void save(void)
{
    config_save();
    theme_set(cfg.dark, config_accent());
    shell_send("reload");
}

static void add_wall(const char *value, const char *path)
{
    if (nwalls >= 12 || !file_exists(path)) return;
    Image img = gfx_load_image(path);
    if (!img.data) return;
    Wall *w = &walls[nwalls++];
    str_copy(w->value, sizeof w->value, value);
    str_copy(w->path, sizeof w->path, path);
    gfx_crop_cover(&img, 16, 9);
    ImageResize(&img, 320, 180);
    w->thumb = LoadTextureFromImage(img);
    SetTextureFilter(w->thumb, TEXTURE_FILTER_BILINEAR);
    SetTextureWrap(w->thumb, TEXTURE_WRAP_CLAMP);
    UnloadImage(img);
}

static void load_walls(void)
{
    for (int i = 0; i < nwalls; i++) UnloadTexture(walls[i].thumb);
    nwalls = 0;
    char path[900];
    const char *bundled[] = { "bloom-light.webp", "bloom-dark.webp", "morning-glass.webp", "night-glass.webp" };
    for (int i = 0; i < 4; i++) {
        snprintf(path, sizeof path, "%s/wallpapers/%s", asset_dir(), bundled[i]);
        add_wall(bundled[i], path);
    }
    if (cfg.wallpaper[0] == '/') add_wall(cfg.wallpaper, cfg.wallpaper);
    DIR *d = opendir(user_dir("PICTURES"));
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) && nwalls < 9) {
            const char *dot = strrchr(e->d_name, '.');
            if (!dot || (strcasecmp(dot, ".webp") && strcasecmp(dot, ".png") && strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg"))) continue;
            snprintf(path, sizeof path, "%s/%s", user_dir("PICTURES"), e->d_name);
            if (strcmp(path, cfg.wallpaper)) add_wall(path, path);
        }
        closedir(d);
    }
}

static void use_wallpaper_path(const char *p)
{
    if (!file_exists(p)) {
        app_alert(_("Picture not found"), p);
        return;
    }
    if (selected_display >= 0 && selected_display < ndisplay_cfgs)
        str_copy(display_cfgs[selected_display].wallpaper, sizeof display_cfgs[selected_display].wallpaper, p);
    else
        str_copy(cfg.wallpaper, sizeof cfg.wallpaper, p);
    save();
    load_walls();
}

/* ---------------------------------------------------------------- layout */

typedef struct {
    Ui *u;
    float w; // content width
} Flow;

static void space(float w, float h) { lay_space(FIXED(w), FIXED(h)); }

static void heading(const char *text)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(30) }, .padding = { 2, 0, 6, 0 } } }) {
        lay_text(FW_SEMIBOLD, 14, T.text, text);
    }
}

// What goes in a row's control slot, which is `width` × 32.
typedef void (*Control)(float width, const void *data);

static void control_slot(float width, float top, Control control, const void *data)
{
    CLAY_AUTO_ID({ .layout.padding = { 0, 0, (uint16_t)top, 0 } }) {
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(width), FIXED(32) } }) { control(width, data); }
    }
}

static void paint_sub(Rectangle r, const void *data)
{
    gfx_text_wrap(FW_REGULAR, 12, r.x, r.y, r.width, 3, T.text2, data);
}

// A card with glyph, title and subtitle. The control goes right of the text,
// or on its own line under it when the card is too narrow for both. The
// subtitle wraps, and very narrow cards drop the glyph.
static void row(Flow *f, const char *glyph, const char *title, const char *sub, float control_w, Control control,
                const void *data)
{
    bool tight = f->w < 300;
    float tx = tight ? 16 : 52;
    bool below = control_w > 0 && f->w - tx - control_w - 30 < 110;
    float text_w = f->w - tx - (below || !control_w ? 16 : control_w + 30);
    int lines = sub ? gfx_text_wrap(FW_REGULAR, 12, 0, 0, text_w, 3, BLANK, sub) : 0;
    float text_h = 58 + (lines > 1 ? (lines - 1) * 16 : 0);
    float title_y = sub ? 14 : text_h / 2 - 7;

    Decor card = { .radius = 4, .fill = T.card, .border = 1, .line = T.stroke };
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(f->w), FIXED(text_h + (below ? 36 : 0)) } },
                   .custom = lay_decor(card) }) {
        CLAY_AUTO_ID({ .layout.sizing = { GROW, FIXED(below ? text_h - 6 : text_h) } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(tx), FIT },
                                       .padding = { 18, 0, (uint16_t)(text_h / 2 - 9), 0 } } }) {
                if (!tight) lay_glyph(glyph, 18, T.text);
            }
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(text_w), FIT },
                                       .padding = { 0, 0, (uint16_t)title_y, 0 } } }) {
                lay_label(FW_REGULAR, 14, T.text, title);
                if (sub) {
                    space(0, 5.5f);
                    lay_paint(FIXED(text_w), FIXED(lines * 16), paint_sub, sub, strlen(sub) + 1);
                }
            }
            if (control_w && !below) {
                lay_space(GROW, FIXED(0));
                control_slot(control_w, (text_h - 32) / 2, control, data);
                space(14, 0);
            }
        }
        if (below) CLAY_AUTO_ID({ .layout.padding = { (uint16_t)tx, 0, 0, 0 } }) {
                control_slot(fminf(control_w, f->w - tx - 14), 0, control, data);
            }
    }
    space(0, 5);
}

static void right_note(float width, const char *text)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width - 4), FIT }, .padding = { 0, 0, 10, 0 } } }) {
        lay_text_right(GROW, FW_REGULAR, 12.5f, T.text3, text);
    }
}

typedef struct {
    int id;
    bool on;
} Toggle;

static void switch_control(float width, const void *data)
{
    const Toggle *t = data;
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width - 54), FIT }, .padding = { 0, 0, 10, 0 } } }) {
        lay_text_right(GROW, FW_REGULAR, 12.5f, T.text2, t->on ? _("On") : _("Off"));
    }
    CLAY_AUTO_ID({ .layout.padding = { 10, 0, 6, 0 } }) { lay_switch(t->id, 0, t->on); }
}

static void unavailable_control(float width, const void *data)
{
    (void)data;
    right_note(width, _("Not available"));
}

static void toggle_row(Flow *f, const char *glyph, const char *title, const char *sub, int id, bool on, bool enabled)
{
    Toggle t = { id, on };
    row(f, glyph, title, sub, enabled ? 72 : 84, enabled ? switch_control : unavailable_control, &t);
}

static void brightness_control(float width, const void *data)
{
    (void)data;
    CLAY_AUTO_ID({ .layout.padding = { 0, 0, 1, 0 } }) {
        lay_slider(width, 30, ID_BRIGHT, 0, sys.brightness, true, &bright_rect);
    }
}

static void volume_control(float width, const void *data)
{
    (void)data;
    lay_icon_button(32, 32, ID_MUTE, 0, sys.muted ? "volume-mute" : "volume", 16, true);
    CLAY_AUTO_ID({ .layout.padding = { 8, 0, 1, 0 } }) {
        lay_slider(width - 40, 30, ID_VOL, 0, sys.volume, true, &vol_rect);
    }
}

static void page_system(Flow *f)
{
    heading(_("Display"));
    for (int i = 0; i < 4; i++) {
        int w, h, hz, scale;
        const char *model = wl_output_describe(i, &w, &h, &hz, &scale);
        if (!model) break;
        char title[64], sub[128];
        snprintf(title, sizeof title, _("Display %d"), i + 1);
        char rate[24] = "";
        if (hz > 0) snprintf(rate, sizeof rate, _(", %d Hz"), hz);
        snprintf(sub, sizeof sub, _("%d × %d%s, scale %d00%%%s%s"), w, h, rate, scale, *model ? " · " : "", model);
        row(f, "monitor", title, sub, 0, NULL, NULL);
    }
    row(f, "brightness", _("Brightness"), sys.has_brightness ? _("Built-in display") : _("No backlight control"),
        sys.has_brightness ? 240 : 0, brightness_control, NULL);
    toggle_row(f, "night", _("Night light"), _("Warmer colors that are easier on the eyes"), ID_NIGHT, cfg.night_light,
               sys.has_night_light);

    space(0, 8);
    heading(_("Sound"));
    row(f, sys.muted || !sys.has_volume ? "volume-mute" : "volume", _("Volume"),
        sys.has_volume ? TextFormat(_("Default output · %s"), sys.audio) : sys.audio[0] ? sys.audio : _("No audio device found"),
        sys.has_volume ? 280 : 0, volume_control, NULL);

    space(0, 8);
    heading(_("Network & devices"));
    char net[128];
    if (sys.net) snprintf(net, sizeof net, _("Connected · %s"), sys.net_name);
    else snprintf(net, sizeof net, _("Not connected"));
    row(f, sys.net == 2 ? "wifi" : sys.net == 1 ? "ethernet" : "wifi-off", _("Network"), net, 0, NULL, NULL);
    toggle_row(f, "wifi", _("Wi-Fi"), _("Wireless networking"), ID_WIFI, sys.wifi_on, sys.has_wifi);
    toggle_row(f, "bluetooth", _("Bluetooth"), _("Wireless devices"), ID_BT, sys.bt_on, sys.has_bt);
}

// A miniature desktop in light or dark mode.
static void paint_mode(Rectangle r, const void *data)
{
    bool dark = *(const bool *)data, selected = cfg.dark == dark, hot = ui_hot(lay_ui(), ID_THEME, dark);
    gfx_box(r, 10, dark ? gfx_rgb(0x0A1E46) : gfx_rgb(0xD6E8F9), selected ? 2.5f : 1,
            selected ? T.accent : hot ? T.text3 : T.stroke_strong);
    Rectangle w = { r.x + 22, r.y + 14, r.width - 44, r.height - 34 };
    gfx_rect(w, 6, dark ? gfx_rgb(0x2B2B2B) : WHITE);
    gfx_rect((Rectangle){ w.x + 8, w.y + 8, w.width * 0.4f, 6 }, 3, dark ? gfx_rgb(0x9D9D9D) : gfx_rgb(0x8A8A8A));
    gfx_rect((Rectangle){ w.x + 8, w.y + 20, w.width * 0.7f, 5 }, 2.5f, dark ? gfx_rgb(0x4D4D4D) : gfx_rgb(0xD6D6D6));
    gfx_rect((Rectangle){ w.x + w.width - 42, w.y + w.height - 16, 34, 9 }, 4.5f, T.accent);
    gfx_rect((Rectangle){ r.x + r.width / 2 - 26, r.y + r.height - 13, 52, 7 }, 3.5f,
             dark ? gfx_rgb(0x2B2B2B) : WHITE);
}

static void paint_accent(Rectangle r, const void *data)
{
    int i = *(const int *)data;
    float cx = r.x + 18, cy = r.y + 18;
    Ui *u = lay_ui();
    if (cfg.accent == accents[i]) gfx_box((Rectangle){ cx - 18, cy - 18, 36, 36 }, 18, BLANK, 2, T.text);
    else if (ui_hot(u, ID_ACCENT, i)) gfx_box((Rectangle){ cx - 18, cy - 18, 36, 36 }, 18, BLANK, 1.5f, T.text3);
    gfx_circle(cx, cy, 13, gfx_rgb(accents[i]));
    if (cfg.accent == accents[i]) gfx_glyph("check", cx - 7, cy - 7, 14, WHITE);
    ui_hit(u, (Rectangle){ cx - 19, cy - 19, 38, 38 }, ID_ACCENT, i);
}

static void paint_wall(Rectangle r, const void *data)
{
    int i = *(const int *)data;
    char current[700];
    if (selected_display >= 0 && selected_display < ndisplay_cfgs)
        config_wallpaper_path_for(display_cfgs[selected_display].name, current, sizeof current);
    else
        config_wallpaper_path(current, sizeof current);
    gfx_image(walls[i].thumb, (Rectangle){ 0, 0, 320, 180 }, r, 9, WHITE);
    bool sel = !strcmp(current, walls[i].path);
    gfx_box(r, 9, BLANK, sel ? 2.5f : 1, sel ? T.accent : ui_hot(lay_ui(), ID_WALL, i) ? T.text2 : T.stroke_strong);
}

static void browse_control(float width, const void *data)
{
    (void)data;
    lay_button(width, 32, ID_BROWSE, 0, _("Browse…"), NULL, false);
}

static const char *wall_mode_cur(void)
{
    if (selected_display >= 0 && selected_display < ndisplay_cfgs) {
        const char *m = display_cfgs[selected_display].wallpaper_mode;
        return m[0] ? m : (cfg.wallpaper_mode[0] ? cfg.wallpaper_mode : "fill");
    }
    return cfg.wallpaper_mode[0] ? cfg.wallpaper_mode : "fill";
}

static bool wall_show_cur(void)
{
    if (selected_display >= 0 && selected_display < ndisplay_cfgs) {
        const char *v = display_cfgs[selected_display].show_wallpaper;
        if (v[0] && strcmp(v, "default"))
            return !strcmp(v, "true") || !strcmp(v, "1") || !strcmp(v, "yes");
    }
    return cfg.show_wallpaper;
}

// Segmented choices: each button as wide as its translated label needs.
static const char *const wall_mode_labels[] = { N_("Fill"), N_("Fit"), N_("Crop H"), N_("Crop V") };
static const char *const scroll_labels[] = { N_("Inertia"), N_("Smooth") };
static const char *const size_labels[] = { N_("Small"), N_("Medium"), N_("Large") };
static const char *const start_size_labels[] = { N_("Automatic"), N_("Small"), N_("Large") };
static const char *const align_labels[] = { N_("Left"), N_("Center") };

static const char *render_label(int i)
{
    return i == 0 ? tr_c("font rendering", "System") : i == 1 ? _("Sharp") : _("Smooth");
}

static float segment(const char *label, float min) { return fmaxf(min, ceilf(gfx_text_w(FW_MEDIUM, 13, label)) + 24); }

static float segments(const char *const *labels, int n, float min)
{
    float w = 4.0f * (n - 1);
    for (int i = 0; i < n; i++) w += segment(_(labels[i]), min);
    return w;
}

static void wall_display_control(float width, const void *data)
{
    (void)width, (void)data;
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        lay_button(segment(_("All displays"), 96), 30, ID_WALL_DISPLAY, -1, _("All displays"), NULL, selected_display < 0);
        for (int i = 0; i < ndisplay_cfgs && i < 6; i++) {
            if (!display_cfgs[i].name[0]) continue;
            float bw = fmaxf(72, gfx_text_w(FW_REGULAR, 12, display_cfgs[i].name) + 20);
            lay_button(bw, 30, ID_WALL_DISPLAY, i, display_cfgs[i].name, NULL, selected_display == i);
        }
    }
}

static void wall_mode_control(float width, const void *data)
{
    (void)width, (void)data;
    static const char *const values[] = { "fill", "fit", "crop-h", "crop-v" };
    const char *cur = wall_mode_cur();
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < 4; i++)
            lay_button(segment(_(wall_mode_labels[i]), i < 2 ? 56 : 72), 30, ID_WALL_MODE, i, _(wall_mode_labels[i]), NULL,
                       !strcmp(cur, values[i]));
    }
}

static void font_render_control(float width, const void *data)
{
    (void)width, (void)data;
    static const char *const values[] = { "system", "sharp", "smooth" };
    const char *cur = cfg.font_render[0] ? cfg.font_render : "system";
    if (!strcmp(cur, "sdf")) cur = "smooth";
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < 3; i++)
            lay_button(segment(render_label(i), 72), 30, ID_FONT_RENDER, i, render_label(i), NULL,
                       !strcmp(cur, values[i]));
    }
}

static void font_family_control(float width, const void *data)
{
    (void)width; (void)data;
    const char *name = (!cfg.font_family[0] || !strcmp(cfg.font_family, "system")) ? _("System default")
                     : !strcmp(cfg.font_family, "segoe") ? "Segoe UI"
                     : !strcmp(cfg.font_family, "inter") ? "Inter" : cfg.font_family;
    char label[128];
    snprintf(label, sizeof label, "%s…", name);
    lay_button(width, 32, ID_FONT_FAMILY, 0, label, NULL, false);
}

static void scroll_mode_control(float width, const void *data)
{
    (void)width; (void)data;
    static const char *const values[] = { "inertia", "smooth" };
    const char *cur = cfg.scroll_mode[0] ? cfg.scroll_mode : "inertia";
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < 2; i++)
            lay_button(segment(_(scroll_labels[i]), 72), 30, ID_SCROLL_MODE, i, _(scroll_labels[i]), NULL,
                       !strcmp(cur, values[i]));
    }
}

static void scroll_force_control(float width, const void *data)
{
    (void)data;
    if (!scroll_force_focus) {
        char buf[32];
        snprintf(buf, sizeof buf, "%g", (double)cfg.scroll_force);
        if (strcmp(scroll_force_field.text, buf) != 0) tf_set(&scroll_force_field, buf);
    }
    LayField field = { .field = &scroll_force_field, .placeholder = "42", .focused = scroll_force_focus,
                       .size = 13, .pad = 10 };
    lay_field(fminf(width, 120), 32, ID_SCROLL_FORCE, field);
}

static void scroll_drag_control(float width, const void *data)
{
    (void)data;
    if (!scroll_drag_focus) {
        char buf[32];
        snprintf(buf, sizeof buf, "%g", (double)cfg.scroll_drag);
        if (strcmp(scroll_drag_field.text, buf) != 0) tf_set(&scroll_drag_field, buf);
    }
    LayField field = { .field = &scroll_drag_field, .placeholder = "8", .focused = scroll_drag_focus,
                       .size = 13, .pad = 10 };
    lay_field(fminf(width, 120), 32, ID_SCROLL_DRAG, field);
}

static void scroll_weight_control(float width, const void *data)
{
    (void)data;
    if (!scroll_weight_focus) {
        char buf[32];
        snprintf(buf, sizeof buf, "%g", (double)cfg.scroll_weight);
        if (strcmp(scroll_weight_field.text, buf) != 0) tf_set(&scroll_weight_field, buf);
    }
    LayField field = { .field = &scroll_weight_field, .placeholder = "1", .focused = scroll_weight_focus,
                       .size = 13, .pad = 10 };
    lay_field(fminf(width, 120), 32, ID_SCROLL_WEIGHT, field);
}

static void scroll_smooth_control(float width, const void *data)
{
    (void)data;
    if (!scroll_smooth_focus) {
        char buf[32];
        snprintf(buf, sizeof buf, "%g", (double)cfg.scroll_smooth);
        if (strcmp(scroll_smooth_field.text, buf) != 0) tf_set(&scroll_smooth_field, buf);
    }
    LayField field = { .field = &scroll_smooth_field, .placeholder = "0", .focused = scroll_smooth_focus,
                       .size = 13, .pad = 10 };
    lay_field(fminf(width, 120), 32, ID_SCROLL_SMOOTH, field);
}

static void apply_scroll_field(TextField *f, float *dst)
{
    char *end = NULL;
    double v = strtod(f->text, &end);
    if (end != f->text) *dst = (float)v;
}

static void page_personal(Flow *f)
{
    heading(_("Mode"));
    float mw = fminf(160, (f->w - 12) / 2), mh = mw * 0.6f;
    CLAY_AUTO_ID({ .layout.childGap = 12 }) {
        for (int i = 0; i < 2; i++) {
            bool dark = i == 1;
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(mw), FIT } } }) {
                Decor mode = { .hit = ID_THEME, .arg = i, .paint = paint_mode, .data = lay_copy(&dark, sizeof dark) };
                CLAY_AUTO_ID({ .layout.sizing = { FIXED(mw), FIXED(mh) }, .custom = lay_decor(mode) }) {}
                space(0, 6);
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(16) }, .childAlignment.y = CENTER_Y } }) {
                    lay_label_center(FW_REGULAR, 12.5f, T.text, dark ? _("Dark") : _("Light"));
                }
            }
        }
    }
    space(0, 12);

    heading(_("Accent color"));
    int count = (int)(sizeof accents / sizeof *accents), per = (int)((f->w + 6) / 44);
    if (per < 1) per = 1;
    for (int first = 0; first < count; first += per)
        CLAY_AUTO_ID({ .layout.sizing = { FIT, FIXED(44) } }) {
            for (int i = first; i < first + per && i < count; i++)
                lay_paint(FIXED(44), FIXED(44), paint_accent, &i, sizeof i);
        }
    space(0, 8);

    heading(_("Text"));
    row(f, "file-text", _("Font family"),
        _("System uses your desktop font. Segoe UI and Inter are the built-in choices."), 230,
        font_family_control, NULL);
    row(f, "file-text", _("Font rendering"),
        _("System follows your font settings and hinting. Sharp has no hinting; Smooth is SDF-like."),
        segment(render_label(0), 72) + segment(render_label(1), 72) + segment(render_label(2), 72) + 8,
        font_render_control, NULL);
    row(f, "list", _("Scrolling"),
        _("Inertia coasts after a wheel scroll. Smooth eases to a stop."), segments(scroll_labels, 2, 72) + 12,
        scroll_mode_control, NULL);
    row(f, "list", _("Scroll force"),
        _("Impulse per wheel unit (px/s)."), 140,
        scroll_force_control, NULL);
    row(f, "list", _("Scroll drag"),
        _("Exponential decay rate (1/s). Higher = stops sooner."), 140,
        scroll_drag_control, NULL);
    row(f, "list", _("Scroll weight"),
        _("Mass. Higher = more resistance to force."), 140,
        scroll_weight_control, NULL);
    row(f, "list", _("Scroll smoothing"),
        _("Force smoothing time (s). 0 = instant, higher = smoother."), 140,
        scroll_smooth_control, NULL);

    space(0, 8);

    heading(_("Background"));
    row(f, "monitor", _("Display"), _("Choose which display to configure. \"All displays\" sets the default."), 520, wall_display_control, NULL);
    per = (int)((f->w + 12) / 172);
    if (per < 2) per = 2;
    float tw = fminf(160, (f->w - (per - 1) * 12) / per), th = tw * 9 / 16;
    for (int first = 0; first < nwalls; first += per) {
        CLAY_AUTO_ID({ .layout.childGap = 12 }) {
            for (int i = first; i < first + per && i < nwalls; i++) {
                Decor wall = { .hit = ID_WALL, .arg = i, .paint = paint_wall, .data = lay_copy(&i, sizeof i) };
                CLAY_AUTO_ID({ .layout.sizing = { FIXED(tw), FIXED(th) }, .custom = lay_decor(wall) }) {}
            }
        }
        space(0, 14);
    }
    space(0, 4);
    row(f, "image", _("Choose a picture"), _("WebP, PNG or JPEG — also picks up files in Pictures"), 108, browse_control,
        NULL);
    row(f, "image", _("Wallpaper fit"), _("Fill crops to cover. Fit shows the whole image. Crop H crops left/right, Crop V crops top/bottom."), segments(wall_mode_labels, 2, 56) + segments(wall_mode_labels + 2, 2, 72) + 4,
        wall_mode_control, NULL);
    toggle_row(f, "image", _("Show wallpaper"), _("Display the wallpaper background"), ID_SHOW_WALLPAPER, wall_show_cur(), true);
}

static void align_control(float width, const void *data)
{
    (void)width, (void)data;
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < 2; i++)
            lay_button(segment(_(align_labels[i]), 76), 30, ID_ALIGN, i, _(align_labels[i]), NULL,
                       cfg.center_taskbar == (i == 1));
    }
}

/* ------------------------------------------------------------------ icons */

// The single icons offered here; any other is changed by right-clicking it.
static const char *const fixed_icons[] = {
    "kind:start", "kind:computer", "kind:home", "kind:trash", "kind:trash-full", "kind:folder", "app:winlose-files",
    "app:winlose-notepad", "app:winlose-calc", "app:winlose-photos", "app:winlose-settings", "app:winlose-monitor",
    "app:winlose-terminal",
};

// Themes previewed so far: one more each frame, as reading a theme from disk
// for the first time can take a while and the page should appear at once.
static int previews;

static void paint_samples(Rectangle r, const void *data)
{
    const IconTheme *t;
    int i = *(const int *)data;
    if (i >= icons_themes(&t) || i >= previews) return;
    static const char *const kinds[] = { "folder", "home", "trash-full", "file-text", "settings" };
    int n = (int)((r.width + 8) / 40);
    for (int k = 0; k < n && k < 5; k++) icons_draw_theme_sample(t[i].id, kinds[k], r.x + k * 40, r.y, 32);
}

static void paint_radio(Rectangle r, const void *data)
{
    bool on = *(const bool *)data;
    float cx = r.x + r.width / 2, cy = r.y + r.height / 2;
    gfx_circle(cx, cy, 10, on ? T.accent : T.text3);
    gfx_circle(cx, cy, on ? 4.5f : 8.8f, on ? T.on_accent : T.card);
}

static void theme_card(Flow *f, int i, const IconTheme *t)
{
    bool on = !strcmp(t->id, icons_themed() ? cfg.icon_theme : ICONS_BUILTIN);
    bool below = f->w < 480; // the samples go under the name
    float side = t->user ? 40 : 0; // the remove button
    float sample_w = below ? fminf(192, f->w - 62 - side) : 192;
    float text_w = f->w - 62 - side - (below ? 0 : sample_w + 16);
    Decor card = { .radius = 4, .hit = ID_ICONTHEME, .arg = i, .border = 1, .line = on ? T.accent : T.stroke,
                   .fill = ui_hot(f->u, ID_ICONTHEME, i) ? T.card_hover : T.card };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(f->w), FIXED(below ? 100 : 62) } }, .custom = lay_decor(card) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(48), FIXED(62) }, .padding = { 16, 0, 20, 0 } } }) {
            lay_paint(FIXED(22), FIXED(22), paint_radio, &on, sizeof on);
        }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(text_w), FIT },
                                   .padding = { 0, 0, t->comment[0] ? 14 : 24, 0 } } }) {
            lay_label(FW_REGULAR, 14, T.text, t->name);
            if (t->comment[0]) {
                space(0, 5.5f);
                lay_label(FW_REGULAR, 12, T.text2, t->comment);
            }
            if (below) {
                space(0, 8);
                lay_paint(FIXED(sample_w), FIXED(32), paint_samples, &i, sizeof i);
            }
        }
        if (!below) {
            lay_space(GROW, FIXED(0));
            CLAY_AUTO_ID({ .layout.padding = { 0, 16, 15, 0 } }) {
                lay_paint(FIXED(sample_w), FIXED(32), paint_samples, &i, sizeof i);
            }
        }
        if (t->user) {
            if (below) lay_space(GROW, FIXED(0));
            CLAY_AUTO_ID({ .layout.padding = { 0, 8, 15, 0 } }) {
                lay_icon_button(32, 32, ID_REMOVETHEME, i, "trash", 15, true);
            }
        }
    }
    space(0, 5);
}

static char doomed[64]; // the theme the dialog asks about

static void remove_theme(void)
{
    bool in_use = icons_themed() && !strcmp(cfg.icon_theme, doomed);
    if (!icons_remove(doomed)) {
        app_alert(_("Could not remove the theme"), _("Its folder could not be moved to the Trash."));
        return;
    }
    if (in_use) str_copy(cfg.icon_theme, sizeof cfg.icon_theme, ICONS_BUILTIN);
    previews = 0;
    save();
}

static void ask_remove_theme(const IconTheme *t)
{
    char title[96];
    snprintf(title, sizeof title, _("Remove %.80s?"), t->name);
    str_copy(doomed, sizeof doomed, t->id);
    app_confirm(title, icons_themed() && !strcmp(cfg.icon_theme, t->id)
                           ? _("The theme is moved to the Trash, and the built-in icons are used instead.")
                           : _("The theme is moved to the Trash."),
                _("Remove"), true, remove_theme);
}

static void get_theme_control(float width, const void *data)
{
    (void)data;
    lay_button(width, 32, ID_GETTHEME, 0, _("Browse…"), NULL, false);
}

static void desk_size_control(float width, const void *data)
{
    (void)width, (void)data;
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < 3; i++)
            lay_button(segment(_(size_labels[i]), 72), 30, ID_DESKSIZE, i, _(size_labels[i]), NULL, cfg.desktop_icons == i);
    }
}

static void paint_key(Rectangle r, const void *data)
{
    icons_draw_key(data, r.x, r.y, r.width);
}

static void icon_tile(Flow *f, int i)
{
    const char *key = fixed_icons[i];
    char label[96];
    icons_label(key, label, sizeof label);
    Decor box = { .radius = 6, .hit = ID_ICON, .arg = i, .fill = ui_hot(f->u, ID_ICON, i) ? T.card_hover : T.card,
                  .border = 1, .line = icons_custom(key) ? T.accent : T.stroke };
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(96), FIXED(84) }, .padding = { 4, 4, 12, 0 },
                               .childGap = 9, .childAlignment.x = CENTER_X },
                   .custom = lay_decor(box) }) {
        lay_paint(FIXED(36), FIXED(36), paint_key, key, strlen(key) + 1);
        lay_label_center(FW_REGULAR, 11.5f, T.text, label);
    }
}

static void custom_row(Flow *f, int i, const char *key)
{
    char label[96];
    icons_label(key, label, sizeof label);
    const char *value = icons_custom(key);
    const char *shown = !strncmp(key, "folder:", 7)     ? key + 7
                        : !value                        ? ""
                        : !strncmp(value, "winlose:", 8) ? _("Built-in art")
                                                         : value;
    Decor card = { .radius = 4, .fill = T.card, .border = 1, .line = T.stroke };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(f->w), FIXED(54) }, .childAlignment.y = CENTER_Y },
                   .custom = lay_decor(card) }) {
        CLAY_AUTO_ID({ .layout.padding = { 14, 14, 0, 0 } }) { lay_paint(FIXED(28), FIXED(28), paint_key, key, strlen(key) + 1); }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(f->w - 160), FIT }, .childGap = 6 } }) {
            lay_label(FW_REGULAR, 13.5f, T.text, label);
            lay_label(FW_REGULAR, 11.5f, T.text2, shown);
        }
        lay_space(GROW, FIXED(0));
        lay_button(80, 30, ID_RESET, i, _("Reset"), NULL, false);
        space(12, 0);
    }
    space(0, 5);
}

static void page_icons(Flow *f)
{
    heading(_("Icon theme"));
    const IconTheme *themes;
    int n = icons_themes(&themes);
    for (int i = 0; i < n; i++) theme_card(f, i, &themes[i]);
    row(f, "download", _("Add a theme"), _("Install a .tar.xz, .tar.gz or .zip file, such as one from the KDE Store"), 108,
        get_theme_control, NULL);

    space(0, 8);
    heading(_("Options"));
    toggle_row(f, "palette", _("Theme icons in menus and toolbars"),
               icons_themed() ? _("The taskbar, menus and toolbars use the theme's symbols") : _("Choose an icon theme first"),
               ID_SYMBOLS, cfg.theme_symbols && icons_themed(), icons_themed());
    toggle_row(f, "monitor", _("Show desktop icons"), _("Show icons and folders on the desktop"), ID_SHOW_DESKTOP, cfg.show_desktop, true);
    row(f, "monitor", _("Desktop icon size"), NULL, segments(size_labels, 3, 72), desk_size_control, NULL);

    space(0, 8);
    heading(_("Single icons"));
    int per = (int)((f->w + 8) / 104), count = (int)(sizeof fixed_icons / sizeof *fixed_icons);
    if (per < 1) per = 1;
    for (int first = 0; first < count; first += per) {
        CLAY_AUTO_ID({ .layout.childGap = 8 }) {
            for (int i = first; i < first + per && i < count; i++) icon_tile(f, i);
        }
        space(0, 8);
    }
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(f->w), FIT } }) {
        lay_paint(FIXED(f->w), FIXED(34), paint_sub,
                  _("For any other app or folder, right-click it and choose Change icon."), 68);
    }

    const char *const *keys;
    int nk = icons_custom_keys(&keys);
    if (nk) {
        space(0, 4);
        heading(_("Your icons"));
        for (int i = 0; i < nk; i++) custom_row(f, i, keys[i]);
        CLAY_AUTO_ID({ .layout.padding = { 0, 0, 4, 0 } }) { lay_button(110, 32, ID_RESETALL, 0, _("Reset all"), NULL, false); }
    }
    space(0, 8);
}

static void reset_all(void)
{
    const char *const *keys;
    int n = icons_custom_keys(&keys);
    char **copy = calloc(n, sizeof *copy); // each reset changes the list
    for (int i = 0; i < n; i++) copy[i] = strdup(keys[i]);
    for (int i = 0; i < n; i++) {
        icons_set_custom(copy[i], NULL);
        free(copy[i]);
    }
    free(copy);
    shell_send("reload");
}

static void clock_format_control(float width, const void *data)
{
    (void)data;
    if (!clock_fmt_focus) {
        if (strcmp(clock_fmt_field.text, cfg.clock_date_format) != 0) tf_set(&clock_fmt_field, cfg.clock_date_format);
    }
    LayField field = { .field = &clock_fmt_field, .placeholder = "%d.%m.%Y", .focused = clock_fmt_focus,
                       .size = 13, .pad = 10 };
    lay_field(fminf(width, 220), 32, ID_CLOCK_FORMAT, field);
}

static void page_taskbar(Flow *f)
{
    heading(_("Layout"));
    row(f, "taskbar", _("Taskbar alignment"), _("Where Start and your apps sit"), segments(align_labels, 2, 76), align_control, NULL);
    toggle_row(f, "widgets", _("Floating taskbar"), _("Rounded islands instead of an edge-to-edge bar"), ID_FLOAT,
               cfg.floating_taskbar, true);

    space(0, 8);
    heading(_("Items"));
    toggle_row(f, "search", _("Search"), _("Search box next to Start"), ID_SEARCH, cfg.show_search, true);
    toggle_row(f, "taskview", _("Task view"), _("Overview button (Super+Tab)"), ID_TASKVIEW, cfg.show_taskview, true);
    toggle_row(f, "widgets", _("Widgets"), _("Live system stats (Super+W)"), ID_WIDGETS, cfg.show_widgets, true);
    toggle_row(f, "clock", _("24-hour clock"), NULL, ID_CLOCK, cfg.clock24, true);
    toggle_row(f, "clock", _("Show seconds"), _("Display seconds in the taskbar clock"), ID_CLOCK_SECONDS, cfg.clock_seconds, true);
    toggle_row(f, "clock", _("Show date"), _("Display the date under the clock in the taskbar"), ID_CLOCK_DATE, cfg.clock_date, true);
    toggle_row(f, "clock", _("Show era label"), TextFormat(_("Year offset %+lld%s%s"), cfg.clock_year_offset,
               cfg.clock_era[0] ? ", " : "", cfg.clock_era[0] ? cfg.clock_era : ""), ID_CLOCK_ERA, cfg.clock_show_era, true);
    row(f, "edit", _("Date format"), _("strftime format, e.g. %d.%m.%Y (empty = default)"), 240, clock_format_control, NULL);
}

/* ------------------------------------------------------------------ start */

static const struct {
    const char *label, *url;
} engines[] = {
    { "DuckDuckGo", "https://duckduckgo.com/?q=%s" },
    { "Google", "https://www.google.com/search?q=%s" },
    { "Bing", "https://www.bing.com/search?q=%s" },
    { "Yandex", "https://yandex.com/search/?text=%s" },
};
#define NENGINES (int)(sizeof engines / sizeof *engines)

static void start_size_control(float width, const void *data)
{
    (void)width, (void)data;
    bool small = !strcmp(cfg.start_size, "small"), large = !strcmp(cfg.start_size, "large");
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < 3; i++)
            lay_button(segment(_(start_size_labels[i]), i ? 72 : 90), 30, ID_START_SIZE, i, _(start_size_labels[i]), NULL,
                       i == 0 ? !small && !large : i == 1 ? small : large);
    }
}

static void engine_control(float width, const void *data)
{
    (void)data;
    float w = floorf((width - 4 * (NENGINES - 1)) / NENGINES);
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < NENGINES; i++)
            lay_button(w, 30, ID_ENGINE, i, engines[i].label, NULL, !strcmp(cfg.search_url, engines[i].url));
    }
}

static void unhide_control(float width, const void *data)
{
    lay_button(width, 32, ID_UNHIDE, (int)(intptr_t)data, _("Show"), NULL, false);
}

// The apps hidden with "Hide from Start", so that they can be shown again.
static void hidden_apps(Flow *f)
{
    static double scanned;
    if (!apps_count() || now_s() - scanned > 10) {
        apps_scan();
        scanned = now_s();
    }
    apps_hidden_load();
    if (!apps_hidden_count()) return;
    space(0, 8);
    heading(_("Hidden from Start"));
    for (int i = 0; i < apps_hidden_count(); i++) {
        const App *a = apps_find(apps_hidden_id(i));
        row(f, "eye-off", a ? a->name : apps_hidden_id(i), a ? NULL : _("Not installed"), 72, unhide_control,
            (const void *)(intptr_t)i);
    }
}

static void page_start(Flow *f)
{
    heading(_("Layout"));
    row(f, "list", _("Start size"), _("Automatic follows the screen: Large from 1440 x 900"), segments(start_size_labels, 3, 72) + 18,
        start_size_control, NULL);

    space(0, 8);
    heading(_("Sections"));
    toggle_row(f, "pin", _("Show pinned"), NULL, ID_START_PINNED, cfg.start_show_pinned, true);
    toggle_row(f, "clock", _("Show recent"), NULL, ID_START_RECENT, cfg.start_show_recent, true);
    toggle_row(f, "download", _("Recently added apps"), _("In Recent, for a week after they are installed"), ID_START_APPS,
               cfg.start_recent_apps, true);
    toggle_row(f, "document", _("Recent files"), _("In Recent, and in apps' jump lists on Start"), ID_START_FILES,
               cfg.start_recent_files, true);
    toggle_row(f, "grid", _("Show all"), NULL, ID_START_ALL, cfg.start_show_all, true);
    toggle_row(f, "widgets", _("Show most used apps"), _("Atop All in Grid and List; by category, they come first"), ID_START_MOST,
               cfg.start_most_used, true);

    space(0, 8);
    heading(_("Phone and account"));
    toggle_row(f, "phone", _("Show mobile device in Start"),
               have_cmd("kdeconnect-cli") ? _("A phone paired with KDE Connect") : _("Install KDE Connect to link a phone"),
               ID_START_PHONE, cfg.start_phone, true);
    toggle_row(f, "user", _("Hide your name and picture"), NULL, ID_START_HIDE, cfg.start_hide_account, true);

    space(0, 8);
    heading(_("Folders next to the power button"));
    for (int i = 0; i < NPLACES; i++)
        toggle_row(f, start_places[i].glyph, start_places[i].label, NULL, ID_START_FOLDER + i,
                   config_has_place(start_places[i].key), true);

    space(0, 8);
    heading(_("Search"));
    row(f, "globe", _("Web search"), _("What Start's Web results open"), 368, engine_control, NULL);
    hidden_apps(f);
    space(0, 8);
}

static void test_control(float width, const void *data)
{
    (void)data;
    if (have_cmd("notify-send")) lay_button(width, 32, ID_TEST, 0, _("Send"), NULL, true);
    else right_note(width, _("notify-send not installed"));
}

static void page_notify(Flow *f)
{
    heading(_("Notifications"));
    toggle_row(f, "focus", _("Do not disturb"), _("Keep alerts in the notification center without pop-ups"), ID_DND, cfg.dnd,
               true);
    row(f, "bell", _("Test notification"), "Sends one through the desktop notification service",
        have_cmd("notify-send") ? 108 : 150, test_control, NULL);
}

static void paint_about(Rectangle r, const void *data)
{
    gfx_text_wrap(FW_REGULAR, 12.5f, r.x, r.y, r.width, 4, T.text2, data);
}

static void page_about(Flow *f)
{
    static char host[128], os[128], kernel[160], cpu[160], session[64];
    if (!host[0]) {
        gethostname(host, sizeof host - 1);
        read_key("/etc/os-release", "PRETTY_NAME", os, sizeof os);
        struct utsname un;
        if (uname(&un) == 0) snprintf(kernel, sizeof kernel, "%s %s (%s)", un.sysname, un.release, un.machine);
        read_key("/proc/cpuinfo", "model name", cpu, sizeof cpu);
        const char *ver = getenv("LABWC_VER");
        snprintf(session, sizeof session, "labwc%s%s · Wayland", ver && *ver ? " " : "", ver ? ver : "");
    }
    const char *about = _("A desktop drawn with raylib on Wayland");
    int lines = gfx_text_wrap(FW_REGULAR, 12.5f, 0, 0, f->w - 108, 4, BLANK, about);
    Decor head = { .radius = 4, .fill = T.card, .border = 1, .line = T.stroke };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(f->w), FIXED(fmaxf(92, 66 + lines * 17.5f)) }, .childGap = 16 },
                   .custom = lay_decor(head) }) {
        CLAY_AUTO_ID({ .layout.padding = { 20, 0, 18, 0 } }) { lay_appicon("winlose", 56); }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(f->w - 104), FIT },
                                   .padding = { 0, 0, 22, 0 } } }) {
            lay_label(FW_DISPLAY, 24, T.text, "Winlose13");
            space(0, 10);
            lay_paint(FIXED(f->w - 108), FIXED(lines * 17.5f), paint_about, about, strlen(about) + 1);
        }
    }
    space(0, 10);
    heading(_("Device"));
    char mem[64], disk[64];
    char total[16], used[16];
    fmt_number(total, sizeof total, 1, sys.mem_total_gb);
    snprintf(mem, sizeof mem, _("%s GB"), total);
    fmt_number(total, sizeof total, 0, sys.disk_total_gb);
    fmt_number(used, sizeof used, 0, sys.disk_used_gb);
    snprintf(disk, sizeof disk, _("%s GB, %s GB used"), total, used);
    const struct { const char *k, *v; } rows[] = {
        { _("Device name"), host }, { _("Operating system"), os }, { _("Kernel"), kernel }, { _("Processor"), cpu },
        { _("Memory"), mem }, { _("Storage"), disk }, { _("Session"), session },
    };
    float names = 142; // the column of labels, as wide as the longest translation
    for (int i = 0; i < 7; i++) names = fmaxf(names, ceilf(gfx_text_w(FW_REGULAR, 12.5f, rows[i].k)) + 16);
    bool stacked = f->w < names + 278; // labels above their values
    float step = stacked ? 42 : 30;
    Decor card = { .radius = 4, .fill = T.card, .border = 1, .line = T.stroke };
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(f->w), FIXED(14 + 7 * step) },
                               .padding = { 18, 16, stacked ? 12 : 16, 0 } },
                   .custom = lay_decor(card) }) {
        for (int i = 0; i < 7; i++) {
            const char *value = rows[i].v[0] ? rows[i].v : _("Unknown");
            CLAY_AUTO_ID({ .layout = { .layoutDirection = stacked ? TTB : CLAY_LEFT_TO_RIGHT,
                                       .sizing = { GROW, FIXED(step) } } }) {
                if (stacked) {
                    lay_text(FW_REGULAR, 11.5f, T.text2, rows[i].k);
                    space(0, 5.5f);
                } else
                    CLAY_AUTO_ID({ .layout.sizing = { FIXED(names), FIT } }) {
                        lay_text(FW_REGULAR, 12.5f, T.text2, rows[i].k);
                    }
                lay_label(FW_REGULAR, 12.5f, T.text, value);
            }
        }
    }
    space(0, 8);
}

static bool page_matches(int i)
{
    // By its translated name and keywords, or the English ones.
    return !find.text[0] || str_match_score(_(pages[i].label), find.text) ||
           str_match_score(_(pages[i].keywords), find.text) || str_match_score(pages[i].label, find.text) ||
           str_match_score(pages[i].keywords, find.text);
}

// The account badge, "Find a setting" and the page list.
static void sidebar(Ui *u, float side, float H)
{
    bool short_window = H < 340; // no room for the account badge
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(side), FIXED(H) } },
                   .custom = lay_decor((Decor){ .fill = T.sidebar }) }) {
        if (short_window) space(0, 8);
        else
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(72) },
                                       .padding = { side < SIDE ? (uint16_t)((side - 48) / 2) : 14, 0, 10, 0 },
                                       .childGap = 12 } }) {
                char initial[8];
                snprintf(initial, sizeof initial, "%.*s", utf8_next(user_name(), 0), user_name());
                Decor badge = { .radius = 24, .fill = T.accent };
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(48), FIXED(48) }, .childAlignment.y = CENTER_Y },
                               .custom = lay_decor(badge) }) {
                    lay_label_center(FW_SEMIBOLD, 18, T.on_accent, initial);
                }
                if (side == SIDE)
                    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(SIDE - 88), FIT },
                                               .padding = { 0, 0, 8, 0 } } }) {
                        lay_label(FW_SEMIBOLD, 14, T.text, user_name());
                        space(0, 5);
                        lay_text(FW_REGULAR, 12, T.text2, _("Local account"));
                    }
            }
        if (side == SIDE && !short_window)
            CLAY_AUTO_ID({ .layout.padding = { 8, 8, 4, 8 } }) {
                LayField field = { .field = &find, .placeholder = _("Find a setting"), .focused = find_focus, .size = 14,
                                   .pad = 34, .glyph = "search", .glyph_x = 11 };
                lay_field(side - 16, 32, ID_FIND, field);
            }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { 8, 8, 0, 0 }, .childGap = 4 } }) {
            for (int i = 0; i < PAGE_COUNT; i++)
                if (page_matches(i))
                    app_nav_item(u, side - 16, 36, ID_NAV, i, pages[i].glyph, side == SIDE ? _(pages[i].label) : NULL,
                                 page == i, pages[i].color);
        }
    }
}

static Language languages[32];
static int nlanguages;

// A radio card, as the icon theme list has.
static void choice_card(Flow *f, int id, int arg, bool on, const char *title, const char *sub)
{
    Decor card = { .radius = 4, .hit = id, .arg = arg, .border = 1, .line = on ? T.accent : T.stroke,
                   .fill = ui_hot(f->u, id, arg) ? T.card_hover : T.card };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(f->w), FIXED(sub ? 62 : 48) } }, .custom = lay_decor(card) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(48), FIXED(sub ? 62 : 48) },
                                   .padding = { 16, 0, sub ? 20 : 13, 0 } } }) {
            lay_paint(FIXED(22), FIXED(22), paint_radio, &on, sizeof on);
        }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(f->w - 62), FIT },
                                   .padding = { 0, 0, sub ? 14 : 17, 0 } } }) {
            lay_label(FW_REGULAR, 14, T.text, title);
            if (sub) {
                space(0, 5.5f);
                lay_label(FW_REGULAR, 12, T.text2, sub);
            }
        }
    }
    space(0, 5);
}

static void page_language(Flow *f)
{
    heading(_("Display language"));
    const char *system = i18n_system_language(), *name = system;
    for (int i = 0; i < nlanguages; i++)
        if (!strcmp(languages[i].code, system)) name = languages[i].name;
    choice_card(f, ID_LANGUAGE, -1, !strcmp(cfg.language, "auto"), _("Use the system language"), name);
    for (int i = 0; i < nlanguages; i++)
        choice_card(f, ID_LANGUAGE, i, !strcmp(cfg.language, languages[i].code), languages[i].name, NULL);
    // i18n: apps outside Winlose13 follow the language too
    lay_paint(FIXED(f->w), FIXED(34), paint_sub, _("Other apps started from the desktop use this language too."),
              strlen(_("Other apps started from the desktop use this language too.")) + 1);
}

static void open_page(int i)
{
    page = i;
    scroll = 0;
    if (page == PAGE_LANGUAGE) nlanguages = i18n_languages(languages, 32);
    if (page == PAGE_PERSONAL) { detect_displays(); load_walls(); }
}

static void apply_clock_format(void)
{
    str_copy(cfg.clock_date_format, sizeof cfg.clock_date_format, clock_fmt_field.text);
    save();
}

static bool key(const Event *e)
{
    if (clock_fmt_focus) {
        if (e->sym == XKB_KEY_Escape || e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) {
            apply_clock_format();
            clock_fmt_focus = false;
            return true;
        }
        if (tf_key(&clock_fmt_field, e)) return true;
    }
    if (scroll_force_focus || scroll_drag_focus || scroll_weight_focus || scroll_smooth_focus) {
        TextField *f = scroll_force_focus ? &scroll_force_field
                     : scroll_drag_focus ? &scroll_drag_field
                     : scroll_weight_focus ? &scroll_weight_field : &scroll_smooth_field;
        if (e->sym == XKB_KEY_Escape || e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) {
            apply_scroll_field(&scroll_force_field, &cfg.scroll_force);
            apply_scroll_field(&scroll_drag_field, &cfg.scroll_drag);
            apply_scroll_field(&scroll_weight_field, &cfg.scroll_weight);
            apply_scroll_field(&scroll_smooth_field, &cfg.scroll_smooth);
            scroll_force_focus = scroll_drag_focus = scroll_weight_focus = scroll_smooth_focus = false;
            save();
            return true;
        }
        return tf_key(f, e);
    }
    if (!find_focus) {
        if ((e->mods & MOD_CTRL) && e->sym == XKB_KEY_f) return find_focus = true;
        return false;
    }
    if (e->sym == XKB_KEY_Escape) {
        tf_set(&find, "");
        find_focus = false;
        return true;
    }
    if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) {
        for (int i = 0; i < PAGE_COUNT; i++)
            if (page_matches(i)) {
                open_page(i);
                tf_set(&find, "");
                find_focus = false;
                break;
            }
        return true;
    }
    return tf_key(&find, e);
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height;
    float side = W < 720 ? 64 : SIDE; // icon-only when the window is narrow
    Rectangle view = { side, 56, W - side, H - 56 };
    float margin = view.width < 460 ? 12 : 28;
    float cw = fminf(view.width - margin * 2, 720);
    float inset = roundf(fmaxf(margin, (view.width - cw) / 2)); // centred when wide

    if (smooth_step(&smooth, &scroll, scroll_max)) app_redraw();
    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(H) } }) {
        sidebar(u, side, H);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(view.width), FIXED(H) } } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(56) }, .padding = { (uint16_t)inset, 8, 14, 0 } } }) {
                lay_label(FW_DISPLAY, 28, T.text, _(pages[page].label));
            }
            CLAY(CLAY_ID("view"), { .layout = { .sizing = { GROW, FIXED(view.height) },
                                                .padding = { (uint16_t)inset, 0, 4, 0 } },
                                    .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
                CLAY(CLAY_ID("page"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(cw), FIT } } }) {
                    Flow f = { u, cw };
                    switch (page) {
                    case PAGE_SYSTEM: page_system(&f); break;
                    case PAGE_PERSONAL: page_personal(&f); break;
                    case PAGE_ICONS: page_icons(&f); break;
                    case PAGE_TASKBAR: page_taskbar(&f); break;
                    case PAGE_START: page_start(&f); break;
                    case PAGE_NOTIFY: page_notify(&f); break;
                    case PAGE_LANGUAGE: page_language(&f); break;
                    default: page_about(&f); break;
                    }
                }
            }
        }
    }
    lay_end();

    const IconTheme *t;
    if (page == PAGE_ICONS && previews < icons_themes(&t)) {
        previews++;
        app_redraw();
    }

    float content = lay_rect(CLAY_ID("page")).height + 24;
    scroll_max = fmaxf(0, content - view.height);
    if (scroll > scroll_max) {
        scroll = scroll_max;
        app_redraw();
    }
    ui_scrollbar(view, content, scroll);
}

static void click(Ui *u, const Hit *h, const Event *e)
{
    bool was_scroll_focus = scroll_force_focus || scroll_drag_focus || scroll_weight_focus || scroll_smooth_focus;
    bool was_clock_fmt_focus = clock_fmt_focus;
    find_focus = h->id == ID_FIND;
    scroll_force_focus = h->id == ID_SCROLL_FORCE;
    scroll_drag_focus = h->id == ID_SCROLL_DRAG;
    scroll_weight_focus = h->id == ID_SCROLL_WEIGHT;
    scroll_smooth_focus = h->id == ID_SCROLL_SMOOTH;
    clock_fmt_focus = h->id == ID_CLOCK_FORMAT;
    if (was_scroll_focus && !(scroll_force_focus || scroll_drag_focus || scroll_weight_focus || scroll_smooth_focus)) {
        apply_scroll_field(&scroll_force_field, &cfg.scroll_force);
        apply_scroll_field(&scroll_drag_field, &cfg.scroll_drag);
        apply_scroll_field(&scroll_weight_field, &cfg.scroll_weight);
        apply_scroll_field(&scroll_smooth_field, &cfg.scroll_smooth);
        save();
    }
    if (was_clock_fmt_focus && !clock_fmt_focus) {
        apply_clock_format();
    }
    switch (h->id) {
    case ID_NAV: open_page(h->arg); break;
    case ID_LANGUAGE:
        str_copy(cfg.language, sizeof cfg.language,
                 h->arg >= 0 && h->arg < nlanguages ? languages[h->arg].code : "auto");
        save();
        i18n_init();
        break;
    case ID_MUTE: sys_toggle_mute(); break;
    case ID_WIFI: sys_set_wifi(!sys.wifi_on); break;
    case ID_BT: sys_set_bluetooth(!sys.bt_on); break;
    case ID_NIGHT:
        cfg.night_light = !cfg.night_light;
        sys_set_night_light(cfg.night_light);
        save();
        break;
    case ID_THEME: cfg.dark = h->arg == 1; save(); break;
    case ID_ACCENT: cfg.accent = accents[h->arg]; save(); break;
    case ID_WALL:
        if (selected_display >= 0 && selected_display < ndisplay_cfgs)
            str_copy(display_cfgs[selected_display].wallpaper, sizeof display_cfgs[selected_display].wallpaper, walls[h->arg].value);
        else
            str_copy(cfg.wallpaper, sizeof cfg.wallpaper, walls[h->arg].value);
        save();
        break;
    case ID_BROWSE: {
        char initial[700];
        snprintf(initial, sizeof initial, "%s/", user_dir("PICTURES"));
        app_prompt(_("Picture file path"), initial, _("Use picture"), use_wallpaper_path);
        break;
    }
    case ID_ALIGN: cfg.center_taskbar = h->arg == 1; save(); break;
    case ID_FLOAT: cfg.floating_taskbar = !cfg.floating_taskbar; save(); break;
    case ID_SEARCH: cfg.show_search = !cfg.show_search; save(); break;
    case ID_TASKVIEW: cfg.show_taskview = !cfg.show_taskview; save(); break;
    case ID_WIDGETS: cfg.show_widgets = !cfg.show_widgets; save(); break;
    case ID_CLOCK: cfg.clock24 = !cfg.clock24; save(); break;
    case ID_CLOCK_SECONDS: cfg.clock_seconds = !cfg.clock_seconds; save(); break;
    case ID_CLOCK_DATE: cfg.clock_date = !cfg.clock_date; save(); break;
    case ID_CLOCK_ERA: cfg.clock_show_era = !cfg.clock_show_era; save(); break;
    case ID_DND: cfg.dnd = !cfg.dnd; save(); break;
    case ID_ICONTHEME: {
        const IconTheme *t;
        if (h->arg >= icons_themes(&t)) break;
        str_copy(cfg.icon_theme, sizeof cfg.icon_theme, t[h->arg].id);
        save();
        icons_reload();
        break;
    }
    case ID_REMOVETHEME: {
        const IconTheme *t;
        if (h->arg < icons_themes(&t)) ask_remove_theme(&t[h->arg]);
        break;
    }
    case ID_GETTHEME: icons_choose("theme-file"); break;
    case ID_SYMBOLS:
        if (!icons_themed()) break;
        cfg.theme_symbols = !cfg.theme_symbols;
        save();
        icons_reload();
        break;
    case ID_DESKSIZE: cfg.desktop_icons = h->arg; save(); break;
    case ID_SHOW_DESKTOP: cfg.show_desktop = !cfg.show_desktop; save(); break;
    case ID_SHOW_WALLPAPER:
        if (selected_display >= 0 && selected_display < ndisplay_cfgs) {
            bool on = wall_show_cur();
            str_copy(display_cfgs[selected_display].show_wallpaper, sizeof display_cfgs[selected_display].show_wallpaper, on ? "false" : "true");
        } else {
            cfg.show_wallpaper = !cfg.show_wallpaper;
        }
        save();
        break;
    case ID_WALL_MODE: {
        static const char *const values[] = { "fill", "fit", "crop-h", "crop-v" };
        if (h->arg >= 0 && h->arg < 4) {
            if (selected_display >= 0 && selected_display < ndisplay_cfgs)
                str_copy(display_cfgs[selected_display].wallpaper_mode, sizeof display_cfgs[selected_display].wallpaper_mode, values[h->arg]);
            else
                str_copy(cfg.wallpaper_mode, sizeof cfg.wallpaper_mode, values[h->arg]);
            save();
        }
        break;
    }
    case ID_WALL_DISPLAY:
        selected_display = h->arg;
        if (selected_display >= ndisplay_cfgs) selected_display = -1;
        break;
    case ID_FONT_RENDER: {
        static const char *const values[] = { "system", "sharp", "smooth" };
        if (h->arg >= 0 && h->arg < 3) {
            str_copy(cfg.font_render, sizeof cfg.font_render, values[h->arg]);
            save();
            font_reload();
            shell_send("reload");
        }
        break;
    }
    case ID_FONT_FAMILY:
        spawn("exec winlose-app fontpick");
        break;
    case ID_SCROLL_MODE: {
        static const char *const values[] = { "inertia", "smooth" };
        if (h->arg >= 0 && h->arg < 2) {
            str_copy(cfg.scroll_mode, sizeof cfg.scroll_mode, values[h->arg]);
            save();
        }
        break;
    }
    case ID_SCROLL_FORCE:
    case ID_SCROLL_DRAG:
    case ID_SCROLL_WEIGHT:
    case ID_SCROLL_SMOOTH:
        /* focus handled above; value applied on blur/enter */
        break;
    case ID_ICON: icons_choose(fixed_icons[h->arg]); break;
    case ID_RESET: {
        const char *const *keys;
        if (h->arg >= icons_custom_keys(&keys)) break;
        char key_copy[1300];
        str_copy(key_copy, sizeof key_copy, keys[h->arg]);
        icons_set_custom(key_copy, NULL);
        shell_send("reload");
        break;
    }
    case ID_RESETALL:
        app_confirm(_("Reset all icons?"), _("Every app, folder and item goes back to its default icon."), _("Reset all"), false,
                    reset_all);
        break;
    case ID_START_SIZE:
        str_copy(cfg.start_size, sizeof cfg.start_size, h->arg == 1 ? "small" : h->arg == 2 ? "large" : "auto");
        save();
        break;
    case ID_START_PINNED: cfg.start_show_pinned = !cfg.start_show_pinned; save(); break;
    case ID_START_RECENT: cfg.start_show_recent = !cfg.start_show_recent; save(); break;
    case ID_START_APPS: cfg.start_recent_apps = !cfg.start_recent_apps; save(); break;
    case ID_START_FILES: cfg.start_recent_files = !cfg.start_recent_files; save(); break;
    case ID_START_ALL: cfg.start_show_all = !cfg.start_show_all; save(); break;
    case ID_START_MOST: cfg.start_most_used = !cfg.start_most_used; save(); break;
    case ID_START_PHONE: cfg.start_phone = !cfg.start_phone; save(); break;
    case ID_START_HIDE: cfg.start_hide_account = !cfg.start_hide_account; save(); break;
    case ID_UNHIDE:
        if (h->arg < apps_hidden_count()) apps_set_hidden(apps_hidden_id(h->arg), false);
        break;
    case ID_ENGINE:
        if (h->arg >= NENGINES) break;
        str_copy(cfg.search_url, sizeof cfg.search_url, engines[h->arg].url);
        save();
        break;
    case ID_TEST: {
        char app[64], title[200], body[300], cmd[700];
        shell_quote(app, sizeof app, _("Settings"));
        shell_quote(title, sizeof title, _("Notifications are working"));
        shell_quote(body, sizeof body, _("This came through org.freedesktop.Notifications."));
        snprintf(cmd, sizeof cmd, "notify-send -a %s -i winlose %s %s", app, title, body);
        spawn(cmd);
        break;
    }
    default:
        if (h->id >= ID_START_FOLDER && h->id < ID_START_FOLDER + NPLACES) {
            const char *key = start_places[h->id - ID_START_FOLDER].key;
            config_set_place(key, !config_has_place(key));
            save();
        }
    }
}

static void drag(const Hit *h, const Event *e)
{
    if (h->id == ID_VOL) {
        float v = ui_slider_value(vol_rect, e->x);
        if (fabsf(v - sys.volume) >= 0.01f) sys_set_volume(v);
    } else if (h->id == ID_BRIGHT) {
        float v = ui_slider_value(bright_rect, e->x);
        if (fabsf(v - sys.brightness) >= 0.01f) sys_set_brightness(v);
    }
}

static void scroll_page(const Event *e) { smooth_event(&smooth, &scroll, e, scroll_max); }

static void tick(void)
{
    sys_refresh();
    app_redraw();
    refresh_at = now_s() + 3;
}

static double tick_deadline(void) { return page == PAGE_SYSTEM ? refresh_at : 0; }

static void init(int argc, char **argv)
{
    sys_refresh();
    sys_sample_load();
    apps_scan(); // the Icons page names applications
    for (int i = 0; argc > 0 && i < PAGE_COUNT; i++)
        if (!strcmp(argv[0], pages[i].arg)) page = i;
    refresh_at = now_s() + 3;
    nlanguages = i18n_languages(languages, 32);
    load_walls();
}

const AppDef settings_app = {
    .name = "settings", .title = N_("Settings"), .width = 920, .height = 630, .init = init, .draw = draw, .click = click,
    .drag = drag, .key = key, .scroll = scroll_page, .tick = tick,
    .tick_deadline = tick_deadline,
};
