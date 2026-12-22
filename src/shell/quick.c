// Quick settings flyout: radio/mode toggles, brightness and volume.
#include <math.h>
#include <stdio.h>

#include "shell.h"

enum { ID_TILE = 300, ID_VOL, ID_BRIGHT, ID_MUTE, ID_GEAR, ID_BATTERY };
enum { Q_WIFI, Q_BT, Q_AIRPLANE, Q_NIGHT, Q_DARK, Q_FOCUS, Q_COUNT };

static Rectangle vol_rect, bright_rect;

static bool tile_on(int i)
{
    switch (i) {
    case Q_WIFI: return sys.has_wifi && sys.wifi_on;
    case Q_BT: return sys.has_bt && sys.bt_on;
    case Q_AIRPLANE: return sys.has_rfkill && sys.airplane;
    case Q_NIGHT: return sys.has_night_light && cfg.night_light;
    case Q_DARK: return cfg.dark;
    case Q_FOCUS: return cfg.dnd;
    }
    return false;
}

static bool tile_available(int i)
{
    switch (i) {
    case Q_WIFI: return sys.has_wifi;
    case Q_BT: return sys.has_bt;
    case Q_AIRPLANE: return sys.has_rfkill;
    case Q_NIGHT: return sys.has_night_light;
    default: return true;
    }
}

static void toggle(int i)
{
    switch (i) {
    case Q_WIFI: sys_set_wifi(!sys.wifi_on); break;
    case Q_BT: sys_set_bluetooth(!sys.bt_on); break;
    case Q_AIRPLANE: sys_set_airplane(!sys.airplane); break;
    case Q_NIGHT:
        cfg.night_light = !cfg.night_light;
        sys_set_night_light(cfg.night_light);
        config_save();
        break;
    case Q_DARK:
        cfg.dark = !cfg.dark;
        config_save();
        shell_reload();
        break;
    case Q_FOCUS:
        cfg.dnd = !cfg.dnd;
        config_save();
        toasts_update();
        taskbar_redraw();
        break;
    }
}

static void open_quick(void) { sys_refresh(); }

static const char *vol_glyph(void)
{
    bool muted = !sys.has_volume || sys.muted || sys.volume < 0.01f;
    return muted ? "volume-mute" : sys.volume < 0.5f ? "volume-low" : "volume";
}

static void tile(Ui *u, int i)
{
    static const char *names[Q_COUNT] = { "Wi-Fi", "Bluetooth", "Airplane mode", "Night light", "Dark mode", "Focus" };
    static const char *glyphs[Q_COUNT] = { "wifi", "bluetooth", "airplane", "night", "moon", "focus" };
    bool on = tile_on(i), enabled = tile_available(i);
    bool hot = enabled && ui_hot(u, ID_TILE, i), held = enabled && ui_held(u, ID_TILE, i);
    Decor d = { .radius = 9, .hit = enabled ? ID_TILE : 0, .arg = i };
    if (on)
        d.fill = held ? gfx_fade(T.accent, 0.8f) : hot ? gfx_mix(T.accent, WHITE, 0.1f) : T.accent;
    else
        d.fill = held ? T.card_press : hot ? T.card_hover : T.card, d.border = 1, d.line = T.stroke;
    Color fg = !enabled ? T.text3 : on ? T.on_accent : T.text;

    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .childGap = 5 } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(104), FIXED(50) }, .childAlignment = { CENTER_X, CENTER_Y } },
                       .custom = lay_decor(d) }) {
            lay_glyph(glyphs[i], 20, fg);
        }
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(104), FIXED(16) }, .childAlignment.y = CENTER_Y } }) {
            lay_label_center(FW_REGULAR, 11.5f, enabled ? T.text : T.text3, names[i]);
        }
    }
}

#define SLIDER_W 258

// A 44px row: an icon, a slider and its value.
static Clay_ElementDeclaration slider_row(void)
{
    return (Clay_ElementDeclaration){ .layout = { .sizing = { GROW, FIXED(44) }, .padding = { 17, 22, 0, 0 },
                                                  .childAlignment.y = CENTER_Y } };
}

static void paint_footer(Rectangle r, const void *data)
{
    gfx_rect((Rectangle){ r.x + 1, r.y, r.width - 2, 53 }, 15, T.card);
    gfx_fill((Rectangle){ r.x + 1, r.y, r.width - 2, 1 }, T.stroke);
}

static void draw_quick(Win *w, Ui *u, float t)
{
    lay_begin(u, (float)w->width, (float)w->height);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(372), FIT }, .padding = { 0, 0, 18, 0 } },
                   .floating = ANCHOR(RIGHT_BOTTOM, -8, -6 + (1 - t) * 24),
                   .custom = lay_decor(panel_decor(16)) }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { 18, 18, 0, 0 }, .childGap = 9 } }) {
            for (int row = 0; row < Q_COUNT / 3; row++)
                CLAY_AUTO_ID({ .layout.childGap = 12 }) {
                    for (int i = row * 3; i < row * 3 + 3; i++) tile(u, i);
                }
        }
        lay_space(FIXED(0), FIXED(7));
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 18, 18, 0, 0 } } }) { lay_line(); }
        lay_space(FIXED(0), FIXED(5));

        if (sys.has_brightness)
            CLAY_AUTO_ID(slider_row()) {
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(32), FIXED(32) },
                                           .childAlignment = { CENTER_X, CENTER_Y } } }) {
                    lay_glyph("brightness", 18, T.text);
                }
                lay_space(FIXED(7), FIXED(0));
                lay_slider(SLIDER_W, 30, ID_BRIGHT, 0, sys.brightness, true, &bright_rect);
                lay_label_right(FW_REGULAR, 12, T.text2, TextFormat("%d%%", (int)lroundf(sys.brightness * 100)));
            }
        CLAY_AUTO_ID(slider_row()) {
            lay_icon_button(32, 32, ID_MUTE, 0, vol_glyph(), 18, sys.has_volume);
            lay_space(FIXED(7), FIXED(0));
            lay_slider(SLIDER_W, 30, ID_VOL, 0, sys.has_volume ? sys.volume : 0, sys.has_volume, &vol_rect);
            if (sys.has_volume)
                lay_label_right(FW_REGULAR, 12, T.text2, TextFormat("%d%%", (int)lroundf(sys.volume * 100)));
            else
                lay_label_right(FW_REGULAR, 12, T.text3, "—");
        }

        char status[128];
        if (sys.battery >= 0)
            snprintf(status, sizeof status, "%d%%%s", sys.battery, sys.charging ? " · Charging" : " · On battery");
        else
            snprintf(status, sizeof status, "%s", sys.net ? sys.net_name : "Offline");
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(54) }, .padding = { 24, 18, 0, 0 }, .childGap = 10,
                                   .childAlignment.y = CENTER_Y },
                       .custom = lay_decor((Decor){ .paint = paint_footer }) }) {
            lay_glyph(sys.battery >= 0 ? "battery" : sys.net == 2 ? "wifi" : sys.net == 1 ? "ethernet" : "wifi-off",
                      18, T.text2);
            lay_label(FW_REGULAR, 12.5f, T.text, status);
            lay_icon_button(36, 36, ID_GEAR, 0, "gear", 18, true);
        }
    }
    lay_end();
}

static void click_quick(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_TILE: toggle(h->arg); break;
    case ID_MUTE: sys_toggle_mute(); break;
    case ID_GEAR:
        popup_close();
        spawn("exec winlose-app settings system");
        break;
    }
    taskbar_redraw();
}

static void drag_quick(const Hit *h, const Event *e)
{
    if (h->id == ID_VOL) {
        float v = ui_slider_value(vol_rect, e->x);
        if (fabsf(v - sys.volume) >= 0.01f || sys.muted) sys_set_volume(v);
        taskbar_redraw();
    } else if (h->id == ID_BRIGHT) {
        float v = ui_slider_value(bright_rect, e->x);
        if (fabsf(v - sys.brightness) >= 0.01f) sys_set_brightness(v);
    }
}

static void scroll_quick(const Event *e)
{
    if (!sys.has_volume || !e->scroll) return; // no step at the end of a touchpad scroll
    float v = sys.volume + (e->scroll < 0 ? 0.05f : -0.05f);
    sys_set_volume(v < 0 ? 0 : v > 1 ? 1 : v);
    taskbar_redraw();
}

const PopupClass quick_popup = {
    .open = open_quick, .draw = draw_quick, .click = click_quick, .drag = drag_quick, .scroll = scroll_quick,
};
