// Settings: display & sound, personalization, taskbar, notifications, about.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "app.h"

#define SIDE 220

enum { PAGE_SYSTEM, PAGE_PERSONAL, PAGE_TASKBAR, PAGE_NOTIFY, PAGE_ABOUT, PAGE_COUNT };
enum {
    ID_NAV = 10, ID_VOL, ID_MUTE, ID_BRIGHT, ID_WIFI, ID_BT, ID_NIGHT, ID_THEME, ID_ACCENT, ID_WALL, ID_BROWSE,
    ID_ALIGN, ID_FLOAT, ID_SEARCH, ID_TASKVIEW, ID_WIDGETS, ID_CLOCK, ID_DND, ID_TEST, ID_PINS, ID_FIND
};

// keywords: what "Find a setting" matches besides the page name.
static const struct { const char *glyph, *label, *arg; unsigned color; const char *keywords; } pages[PAGE_COUNT] = {
    { "monitor", "System", "system", 0x0078D4,
      "display resolution scale brightness night light sound volume mute network wi-fi bluetooth devices" },
    { "palette", "Personalization", "personalization", 0xCA5010,
      "theme mode dark light accent color colour background wallpaper picture" },
    { "taskbar", "Taskbar", "taskbar", 0x038387,
      "alignment start center left floating search box task view widgets clock 24-hour" },
    { "bell", "Notifications", "notifications", 0xC19C00, "do not disturb focus alerts test" },
    { "info", "About", "about", 0x5C6E85,
      "device name operating system kernel processor memory storage session version" },
};

static const unsigned accents[] = { 0x0078D4, 0x8E8CD8, 0x00B7C3, 0x107C10, 0xF7630C, 0xD13438, 0xE3008C, 0x744DA9, 0x69797E };

static int page;
static float scroll, scroll_max;
static Rectangle vol_rect, bright_rect;
static TextField find; // "Find a setting"
static bool find_focus;

typedef struct {
    char path[700];
    char value[512];    // what goes into cfg.wallpaper
    Texture2D thumb;
} Wall;

static Wall walls[12];
static int nwalls;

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
        app_alert("Picture not found", p);
        return;
    }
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
        lay_text_right(GROW, FW_REGULAR, 12.5f, T.text2, t->on ? "On" : "Off");
    }
    CLAY_AUTO_ID({ .layout.padding = { 10, 0, 6, 0 } }) { lay_switch(t->id, 0, t->on); }
}

static void unavailable_control(float width, const void *data)
{
    (void)data;
    right_note(width, "Not available");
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
    heading("Display");
    for (int i = 0; i < 4; i++) {
        int w, h, hz, scale;
        const char *model = wl_output_describe(i, &w, &h, &hz, &scale);
        if (!model) break;
        char title[64], sub[128];
        snprintf(title, sizeof title, "Display %d", i + 1);
        char rate[24] = "";
        if (hz > 0) snprintf(rate, sizeof rate, ", %d Hz", hz);
        snprintf(sub, sizeof sub, "%d × %d%s, scale %d00%%%s%s", w, h, rate, scale, *model ? " · " : "", model);
        row(f, "monitor", title, sub, 0, NULL, NULL);
    }
    row(f, "brightness", "Brightness", sys.has_brightness ? "Built-in display" : "No backlight control",
        sys.has_brightness ? 240 : 0, brightness_control, NULL);
    toggle_row(f, "night", "Night light", "Warmer colors that are easier on the eyes", ID_NIGHT, cfg.night_light,
               sys.has_night_light);

    space(0, 8);
    heading("Sound");
    row(f, sys.muted ? "volume-mute" : "volume", "Volume",
        sys.has_volume ? "Default output" : "No audio server detected", sys.has_volume ? 280 : 0, volume_control, NULL);

    space(0, 8);
    heading("Network & devices");
    char net[128];
    if (sys.net) snprintf(net, sizeof net, "Connected · %s", sys.net_name);
    else snprintf(net, sizeof net, "Not connected");
    row(f, sys.net == 2 ? "wifi" : sys.net == 1 ? "ethernet" : "wifi-off", "Network", net, 0, NULL, NULL);
    toggle_row(f, "wifi", "Wi-Fi", "Wireless networking", ID_WIFI, sys.wifi_on, sys.has_wifi);
    toggle_row(f, "bluetooth", "Bluetooth", "Wireless devices", ID_BT, sys.bt_on, sys.has_bt);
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
    config_wallpaper_path(current, sizeof current);
    gfx_image(walls[i].thumb, (Rectangle){ 0, 0, 320, 180 }, r, 9, WHITE);
    bool sel = !strcmp(current, walls[i].path);
    gfx_box(r, 9, BLANK, sel ? 2.5f : 1, sel ? T.accent : ui_hot(lay_ui(), ID_WALL, i) ? T.text2 : T.stroke_strong);
}

static void browse_control(float width, const void *data)
{
    (void)data;
    lay_button(width, 32, ID_BROWSE, 0, "Browse…", NULL, false);
}

static void page_personal(Flow *f)
{
    heading("Mode");
    float mw = fminf(160, (f->w - 12) / 2), mh = mw * 0.6f;
    CLAY_AUTO_ID({ .layout.childGap = 12 }) {
        for (int i = 0; i < 2; i++) {
            bool dark = i == 1;
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(mw), FIT } } }) {
                Decor mode = { .hit = ID_THEME, .arg = i, .paint = paint_mode, .data = lay_copy(&dark, sizeof dark) };
                CLAY_AUTO_ID({ .layout.sizing = { FIXED(mw), FIXED(mh) }, .custom = lay_decor(mode) }) {}
                space(0, 6);
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(16) }, .childAlignment.y = CENTER_Y } }) {
                    lay_label_center(FW_REGULAR, 12.5f, T.text, dark ? "Dark" : "Light");
                }
            }
        }
    }
    space(0, 12);

    heading("Accent color");
    int count = (int)(sizeof accents / sizeof *accents), per = (int)((f->w + 6) / 44);
    if (per < 1) per = 1;
    for (int first = 0; first < count; first += per)
        CLAY_AUTO_ID({ .layout.sizing = { FIT, FIXED(44) } }) {
            for (int i = first; i < first + per && i < count; i++)
                lay_paint(FIXED(44), FIXED(44), paint_accent, &i, sizeof i);
        }
    space(0, 8);

    heading("Background");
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
    row(f, "image", "Choose a picture", "WebP, PNG or JPEG — also picks up files in Pictures", 108, browse_control,
        NULL);
}

static void align_control(float width, const void *data)
{
    (void)width, (void)data;
    CLAY_AUTO_ID({ .layout = { .padding = { 0, 0, 1, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < 2; i++)
            lay_button(76, 30, ID_ALIGN, i, i ? "Center" : "Left", NULL, cfg.center_taskbar == (i == 1));
    }
}

static void page_taskbar(Flow *f)
{
    heading("Layout");
    row(f, "taskbar", "Taskbar alignment", "Where Start and your apps sit", 156, align_control, NULL);
    toggle_row(f, "widgets", "Floating taskbar", "Rounded islands instead of an edge-to-edge bar", ID_FLOAT,
               cfg.floating_taskbar, true);

    space(0, 8);
    heading("Items");
    toggle_row(f, "search", "Search", "Search box next to Start", ID_SEARCH, cfg.show_search, true);
    toggle_row(f, "taskview", "Task view", "Overview button (Super+Tab)", ID_TASKVIEW, cfg.show_taskview, true);
    toggle_row(f, "widgets", "Widgets", "Live system stats (Super+W)", ID_WIDGETS, cfg.show_widgets, true);
    toggle_row(f, "clock", "24-hour clock", NULL, ID_CLOCK, cfg.clock24, true);
}

static void test_control(float width, const void *data)
{
    (void)data;
    if (have_cmd("notify-send")) lay_button(width, 32, ID_TEST, 0, "Send", NULL, true);
    else right_note(width, "notify-send not installed");
}

static void page_notify(Flow *f)
{
    heading("Notifications");
    toggle_row(f, "focus", "Do not disturb", "Keep alerts in the notification center without pop-ups", ID_DND, cfg.dnd,
               true);
    row(f, "bell", "Test notification", "Sends one through the desktop notification service",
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
    const char *about = "A desktop drawn with raylib on Wayland";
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
    heading("Device");
    char mem[64], disk[64];
    snprintf(mem, sizeof mem, "%.1f GB", sys.mem_total_gb);
    snprintf(disk, sizeof disk, "%.0f GB, %.0f GB used", sys.disk_total_gb, sys.disk_used_gb);
    const struct { const char *k, *v; } rows[] = {
        { "Device name", host }, { "Operating system", os }, { "Kernel", kernel }, { "Processor", cpu },
        { "Memory", mem }, { "Storage", disk }, { "Session", session },
    };
    bool stacked = f->w < 420; // labels above their values
    float step = stacked ? 42 : 30;
    Decor card = { .radius = 4, .fill = T.card, .border = 1, .line = T.stroke };
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(f->w), FIXED(14 + 7 * step) },
                               .padding = { 18, 16, stacked ? 12 : 16, 0 } },
                   .custom = lay_decor(card) }) {
        for (int i = 0; i < 7; i++) {
            const char *value = rows[i].v[0] ? rows[i].v : "Unknown";
            CLAY_AUTO_ID({ .layout = { .layoutDirection = stacked ? TTB : CLAY_LEFT_TO_RIGHT,
                                       .sizing = { GROW, FIXED(step) } } }) {
                if (stacked) {
                    lay_text(FW_REGULAR, 11.5f, T.text2, rows[i].k);
                    space(0, 5.5f);
                } else
                    CLAY_AUTO_ID({ .layout.sizing = { FIXED(142), FIT } }) {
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
    return !find.text[0] || str_match_score(pages[i].label, find.text) || str_match_score(pages[i].keywords, find.text);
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
                        lay_text(FW_REGULAR, 12, T.text2, "Local account");
                    }
            }
        if (side == SIDE && !short_window)
            CLAY_AUTO_ID({ .layout.padding = { 8, 8, 4, 8 } }) {
                LayField field = { .field = &find, .placeholder = "Find a setting", .focused = find_focus, .size = 14,
                                   .pad = 34, .glyph = "search", .glyph_x = 11 };
                lay_field(side - 16, 32, ID_FIND, field);
            }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { 8, 8, 0, 0 }, .childGap = 4 } }) {
            for (int i = 0; i < PAGE_COUNT; i++)
                if (page_matches(i))
                    app_nav_item(u, side - 16, 36, ID_NAV, i, pages[i].glyph, side == SIDE ? pages[i].label : NULL,
                                 page == i, pages[i].color);
        }
    }
}

static void open_page(int i)
{
    page = i;
    scroll = 0;
    if (page == PAGE_PERSONAL) load_walls();
}

static bool key(const Event *e)
{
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

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(H) } }) {
        sidebar(u, side, H);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(view.width), FIXED(H) } } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(56) }, .padding = { (uint16_t)inset, 8, 14, 0 } } }) {
                lay_label(FW_DISPLAY, 28, T.text, pages[page].label);
            }
            CLAY(CLAY_ID("view"), { .layout = { .sizing = { GROW, FIXED(view.height) },
                                                .padding = { (uint16_t)inset, 0, 4, 0 } },
                                    .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
                CLAY(CLAY_ID("page"), { .layout = { .layoutDirection = TTB, .sizing = { FIXED(cw), FIT } } }) {
                    Flow f = { u, cw };
                    switch (page) {
                    case PAGE_SYSTEM: page_system(&f); break;
                    case PAGE_PERSONAL: page_personal(&f); break;
                    case PAGE_TASKBAR: page_taskbar(&f); break;
                    case PAGE_NOTIFY: page_notify(&f); break;
                    default: page_about(&f); break;
                    }
                }
            }
        }
    }
    lay_end();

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
    find_focus = h->id == ID_FIND;
    switch (h->id) {
    case ID_NAV: open_page(h->arg); break;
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
        str_copy(cfg.wallpaper, sizeof cfg.wallpaper, walls[h->arg].value);
        save();
        break;
    case ID_BROWSE: {
        char initial[700];
        snprintf(initial, sizeof initial, "%s/", user_dir("PICTURES"));
        app_prompt("Picture file path", initial, "Use picture", use_wallpaper_path);
        break;
    }
    case ID_ALIGN: cfg.center_taskbar = h->arg == 1; save(); break;
    case ID_FLOAT: cfg.floating_taskbar = !cfg.floating_taskbar; save(); break;
    case ID_SEARCH: cfg.show_search = !cfg.show_search; save(); break;
    case ID_TASKVIEW: cfg.show_taskview = !cfg.show_taskview; save(); break;
    case ID_WIDGETS: cfg.show_widgets = !cfg.show_widgets; save(); break;
    case ID_CLOCK: cfg.clock24 = !cfg.clock24; save(); break;
    case ID_DND: cfg.dnd = !cfg.dnd; save(); break;
    case ID_TEST:
        spawn("notify-send -a Settings -i winlose 'Notifications are working' 'This came through org.freedesktop.Notifications.'");
        break;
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

static void scroll_page(const Event *e) { scroll = fmaxf(0, fminf(scroll + e->scroll * 3, scroll_max)); }

static void tick(void)
{
    static int n;
    if (++n % 6 == 0) {
        sys_refresh();
        app_redraw();
    }
}

static void init(int argc, char **argv)
{
    sys_refresh();
    sys_sample_load();
    for (int i = 0; argc > 0 && i < PAGE_COUNT; i++)
        if (!strcmp(argv[0], pages[i].arg)) page = i;
    load_walls();
}

const AppDef settings_app = {
    .name = "settings", .title = "Settings", .width = 920, .height = 630, .init = init, .draw = draw, .click = click,
    .drag = drag, .key = key, .scroll = scroll_page, .tick = tick,
};
