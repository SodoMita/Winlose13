// Quick settings flyout: radio/mode toggles, brightness and volume.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "shell.h"
#include "../audio.h"

enum {
    ID_TILE = 300, ID_VOL, ID_BRIGHT, ID_MUTE, ID_GEAR, ID_BATTERY,
    ID_MIXER, ID_BACK,
    ID_OUT_PICK, ID_OUT_MUTE, ID_OUT_VOL,
    ID_IN_PICK, ID_IN_MUTE, ID_IN_VOL,
    ID_APP_OUT_MUTE, ID_APP_OUT_VOL,
    ID_APP_IN_MUTE, ID_APP_IN_VOL,
    ID_BOOST,
};
enum { Q_WIFI, Q_BT, Q_AIRPLANE, Q_NIGHT, Q_DARK, Q_FOCUS, Q_COUNT };

static Rectangle vol_rect, bright_rect;
static bool mixer_mode;
static Smooth mixer_scroll;

static Rectangle out_dev_rect[AUDIO_MAX_DEVICES];
static Rectangle in_dev_rect[AUDIO_MAX_DEVICES];
static Rectangle app_out_rect[AUDIO_MAX_STREAMS];
static Rectangle app_in_rect[AUDIO_MAX_STREAMS];

static float vol_max(void) { return cfg.volume_boost ? 1.5f : 1.0f; }
static float vol_to_slider(float v) { float m = vol_max(); float t = m > 0 ? v / m : 0; if (t < 0) t = 0; if (t > 1) t = 1; return t; }
static float vol_from_slider(Rectangle r, float x)
{
    float v = ui_slider_value(r, x) * vol_max();
    if (fabsf(v - 1.0f) < 0.03f) v = 1.0f; // snap to 100%
    if (v < 0.01f) v = 0;
    return v;
}
static void play_vol_sound(void) { spawn("canberra-gtk-play -i audio-volume-change >/dev/null 2>&1 &"); }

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

static void open_quick(void) { mixer_mode = false; mixer_scroll.seen = mixer_scroll.s.pos = mixer_scroll.s.target = 0; sys_refresh(); }

static const char *vol_glyph(void)
{
    bool muted = !sys.has_volume || sys.muted || sys.volume < 0.01f;
    return muted ? "volume-mute" : sys.volume < 0.5f ? "volume-low" : "volume";
}

static const char *dev_glyph(bool is_input, bool muted, float vol)
{
    (void)is_input;
    return muted || vol < 0.01f ? "volume-mute" : vol < 0.5f ? "volume-low" : "volume";
}

static void tile(Ui *u, int i)
{
    static const char *names[Q_COUNT] = { N_("Wi-Fi"), N_("Bluetooth"), N_("Airplane mode"), N_("Night light"),
                                         N_("Dark mode"), N_("Focus") };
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
            lay_label_center(FW_REGULAR, 11.5f, enabled ? T.text : T.text3, _(names[i]));
        }
    }
}

#define SLIDER_W 190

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

static void section_label(const char *s)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(28) }, .padding = { 22, 22, 0, 0 }, .childAlignment.y = CENTER_Y } }) {
        lay_label(FW_SEMIBOLD, 12.5f, T.text, s);
    }
}

static void device_row(Ui *u, int idx, AudioDevice *d, bool is_input, Rectangle *rects)
{
    bool hot = ui_hot(u, ID_OUT_PICK + (is_input ? 3 : 0), idx);
    bool held = ui_held(u, ID_OUT_PICK + (is_input ? 3 : 0), idx);
    Color bg = d->def ? gfx_fade(T.accent, 0.10f) : held ? T.card_press : hot ? T.card_hover : (Color){0,0,0,0};
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 12, 12, 6, 6 }, .childGap = 4, .childAlignment.y = CENTER_Y },
                   .custom = lay_decor((Decor){ .radius = 8, .fill = bg, .hit = ID_OUT_PICK + (is_input ? 3 : 0), .arg = idx }) }) {
        // select indicator
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(18), FIXED(18) }, .childAlignment = { CENTER_X, CENTER_Y } } }) {
            if (d->def) lay_glyph("check", 13, T.accent);
        }
        lay_icon_button(32, 32, ID_OUT_MUTE + (is_input ? 3 : 0), idx, dev_glyph(is_input, d->muted, d->volume), 16, true);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .childGap = 2 } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(18) }, .childAlignment.y = CENTER_Y } }) {
                lay_label(d->def ? FW_SEMIBOLD : FW_REGULAR, 12.0f, T.text, d->name[0] ? d->name : _("Device"));
            }
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(30) }, .childGap = 8, .childAlignment.y = CENTER_Y } }) {
                lay_slider(200, 28, ID_OUT_VOL + (is_input ? 3 : 0), idx, d->muted ? 0 : vol_to_slider(d->volume), true, &rects[idx]);
                lay_label_right(FW_REGULAR, 11.5f, T.text2, TextFormat("%d%%", (int)lroundf((d->muted ? 0 : d->volume) * 100)));
            }
        }
    }
}

static void stream_row(Ui *u, int idx, WlAudioStream *s, bool is_input, Rectangle *rects)
{
    (void)u;
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 12, 12, 6, 6 }, .childGap = 4, .childAlignment.y = CENTER_Y },
                   .custom = lay_decor((Decor){ .radius = 8 }) }) {
        lay_space(FIXED(18), FIXED(0));
        lay_icon_button(32, 32, ID_APP_OUT_MUTE + (is_input ? 2 : 0), idx, dev_glyph(is_input, s->muted, s->volume), 16, true);
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .childGap = 2 } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(18) }, .childAlignment.y = CENTER_Y } }) {
                lay_label(FW_REGULAR, 12.0f, T.text, s->name[0] ? s->name : tr_c("kind", "App"));
            }
            if (s->title[0]) {
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(14) }, .childAlignment.y = CENTER_Y } }) {
                    lay_label(FW_REGULAR, 10.5f, T.text3, s->title);
                }
            }
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(30) }, .childGap = 8, .childAlignment.y = CENTER_Y } }) {
                lay_slider(200, 28, ID_APP_OUT_VOL + (is_input ? 2 : 0), idx, s->muted ? 0 : vol_to_slider(s->volume), true, &rects[idx]);
                lay_label_right(FW_REGULAR, 11.5f, T.text2, TextFormat("%d%%", (int)lroundf((s->muted ? 0 : s->volume) * 100)));
            }
        }
    }
}

static void empty_note(const char *s)
{
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(28) }, .padding = { 34, 22, 0, 0 }, .childAlignment.y = CENTER_Y } }) {
        lay_label(FW_REGULAR, 11.5f, T.text3, s);
    }
}

static void draw_mixer(Win *w, Ui *u, float t)
{
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    float panel_h = 560;
    float top = H - TASKBAR_ZONE - 8 - panel_h + (1 - t) * 24;
    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(372), FIXED(panel_h) }, .padding = { 0, 0, 10, 0 } },
                   .floating = ANCHOR(RIGHT_BOTTOM, -8, -(float)TASKBAR_ZONE - 8 + (1 - t) * 24),
                   .custom = lay_decor(panel_decor(16)) }) {
        // header
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(48) }, .padding = { 12, 12, 0, 0 }, .childGap = 8, .childAlignment.y = CENTER_Y } }) {
            lay_icon_button(32, 32, ID_BACK, 0, "chevron-left", 16, true);
            lay_label(FW_SEMIBOLD, 14, T.text, _("Volume mixer"));
        }
        // boost toggle
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(36) }, .padding = { 22, 18, 0, 0 }, .childGap = 8, .childAlignment.y = CENTER_Y } }) {
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT } } }) {
                lay_label(FW_REGULAR, 11.5f, T.text2, _("Allow volume above 100%"));
            }
            lay_switch(ID_BOOST, 0, cfg.volume_boost);
        }
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 18, 18, 0, 0 } } }) { lay_line(); }

        // scrollable content
        float content_h = 0;
        // estimate content height for scrolling
        content_h = 28 + audio_state.noutputs * 78 + 10;
        content_h += 28 + (audio_state.ninputs ? audio_state.ninputs * 78 : 28) + 10;
        content_h += 28 + (audio_state.nplayback ? audio_state.nplayback * 90 : 28) + 10;
        content_h += 28 + (audio_state.nrecording ? audio_state.nrecording * 90 : 28) + 20;
        float view_h = panel_h - 96;
        float max_scroll = content_h - view_h;
        if (max_scroll < 0) max_scroll = 0;
        if (smooth_step(&mixer_scroll, &mixer_scroll.seen, max_scroll)) popup_redraw();
        if (mixer_scroll.seen > max_scroll) { mixer_scroll.seen = max_scroll; mixer_scroll.s.pos = mixer_scroll.s.target = max_scroll; }

        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(view_h) }, .layoutDirection = TTB },
                       .clip = { .vertical = true, .childOffset = { 0, -mixer_scroll.seen } } }) {
            // Output devices
            section_label(_("Output devices"));
            if (audio_state.noutputs == 0) empty_note(sys.audio[0] ? sys.audio : _("No output devices"));
            for (int i = 0; i < audio_state.noutputs; i++) device_row(u, i, &audio_state.outputs[i], false, out_dev_rect);

            lay_space(FIXED(0), FIXED(6));
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 18, 18, 0, 0 } } }) { lay_line(); }

            // Input devices
            section_label(_("Input devices"));
            if (audio_state.ninputs == 0) empty_note(_("No input devices"));
            for (int i = 0; i < audio_state.ninputs; i++) device_row(u, i, &audio_state.inputs[i], true, in_dev_rect);

            lay_space(FIXED(0), FIXED(6));
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 18, 18, 0, 0 } } }) { lay_line(); }

            // Output apps
            section_label(_("Apps"));
            if (audio_state.nplayback == 0) empty_note(_("No apps playing audio"));
            for (int i = 0; i < audio_state.nplayback; i++) stream_row(u, i, &audio_state.playback[i], false, app_out_rect);

            lay_space(FIXED(0), FIXED(6));
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 18, 18, 0, 0 } } }) { lay_line(); }

            // Input apps
            section_label(_("Recording apps"));
            if (audio_state.nrecording == 0) empty_note(_("No apps recording audio"));
            for (int i = 0; i < audio_state.nrecording; i++) stream_row(u, i, &audio_state.recording[i], true, app_in_rect);
            lay_space(FIXED(0), FIXED(10));
        }
    }
    lay_end();
    popup_fit_rect((Rectangle){ W - 8 - 372, top, 372, panel_h });
}

static void draw_quick(Win *w, Ui *u, float t)
{
    if (mixer_mode) { draw_mixer(w, u, t); return; }
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(372), FIT }, .padding = { 0, 0, 18, 0 } },
                   .floating = ANCHOR(RIGHT_BOTTOM, -8, -(float)TASKBAR_ZONE - 8 + (1 - t) * 24),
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
            lay_slider(SLIDER_W, 30, ID_VOL, 0, sys.has_volume ? vol_to_slider(sys.volume) : 0, sys.has_volume, &vol_rect);
            if (sys.has_volume)
                lay_label_right(FW_REGULAR, 12, T.text2, TextFormat("%d%%", (int)lroundf(sys.volume * 100)));
            else
                lay_label_right(FW_REGULAR, 12, T.text3, "—");
            lay_icon_button(28, 28, ID_MIXER, 0, "chevron-right", 14, true);
        }

        char status[128];
        if (sys.battery >= 0)
            snprintf(status, sizeof status, sys.charging ? _("%d%% · Charging") : _("%d%% · On battery"), sys.battery);
        else
            snprintf(status, sizeof status, "%s", sys.net ? sys.net_name : _("Offline"));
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
    popup_fit_rect((Rectangle){ W - 8 - 372, H - TASKBAR_ZONE - 8 - 430, 372, 456 });
}

static void click_quick(Ui *u, const Hit *h, const Event *e)
{
    (void)u;
    switch (h->id) {
    case ID_TILE: toggle(h->arg); break;
    case ID_MUTE: sys_toggle_mute(); play_vol_sound(); break;
    case ID_VOL: {
        float v = vol_from_slider(vol_rect, e->x);
        sys_set_volume(v); play_vol_sound();
        taskbar_redraw();
        break;
    }
    case ID_MIXER:
        mixer_mode = true;
        mixer_scroll.seen = mixer_scroll.s.pos = mixer_scroll.s.target = 0;
        sys_refresh(); // refresh device/stream list
        break;
    case ID_BACK:
        mixer_mode = false;
        break;
    case ID_BOOST:
        cfg.volume_boost = !cfg.volume_boost;
        config_save();
        break;
    case ID_GEAR:
        popup_close();
        spawn("exec winlose-app settings system");
        break;
    case ID_OUT_PICK:
        if (h->arg >= 0 && h->arg < audio_state.noutputs) audio_set_default_device(audio_state.outputs[h->arg].id, false);
        sys_refresh_audio();
        break;
    case ID_OUT_MUTE:
        if (h->arg >= 0 && h->arg < audio_state.noutputs) { audio_toggle_device_mute(audio_state.outputs[h->arg].id, false); play_vol_sound(); }
        break;
    case ID_OUT_VOL:
        if (h->arg >= 0 && h->arg < audio_state.noutputs) { float v = vol_from_slider(out_dev_rect[h->arg], e->x); audio_set_device_volume(audio_state.outputs[h->arg].id, false, v); if (audio_state.outputs[h->arg].def) { sys.volume=v; sys.muted=false; taskbar_redraw(); } play_vol_sound(); }
        break;
    case ID_IN_PICK:
        if (h->arg >= 0 && h->arg < audio_state.ninputs) audio_set_default_device(audio_state.inputs[h->arg].id, true);
        break;
    case ID_IN_MUTE:
        if (h->arg >= 0 && h->arg < audio_state.ninputs) audio_toggle_device_mute(audio_state.inputs[h->arg].id, true);
        break;
    case ID_IN_VOL:
        if (h->arg >= 0 && h->arg < audio_state.ninputs) { float v = vol_from_slider(in_dev_rect[h->arg], e->x); audio_set_device_volume(audio_state.inputs[h->arg].id, true, v); }
        break;
    case ID_APP_OUT_MUTE:
        if (h->arg >= 0 && h->arg < audio_state.nplayback) audio_toggle_stream_mute(audio_state.playback[h->arg].id, false);
        break;
    case ID_APP_OUT_VOL:
        if (h->arg >= 0 && h->arg < audio_state.nplayback) { float v = vol_from_slider(app_out_rect[h->arg], e->x); audio_set_stream_volume(audio_state.playback[h->arg].id, false, v); }
        break;
    case ID_APP_IN_MUTE:
        if (h->arg >= 0 && h->arg < audio_state.nrecording) audio_toggle_stream_mute(audio_state.recording[h->arg].id, true);
        break;
    case ID_APP_IN_VOL:
        if (h->arg >= 0 && h->arg < audio_state.nrecording) { float v = vol_from_slider(app_in_rect[h->arg], e->x); audio_set_stream_volume(audio_state.recording[h->arg].id, true, v); }
        break;
    }
    taskbar_redraw();
}

static void drag_quick(const Hit *h, const Event *e)
{
    if (h->id == ID_VOL) {
        float v = vol_from_slider(vol_rect, e->x);
        if (fabsf(v - sys.volume) >= 0.01f || sys.muted) { sys_set_volume(v); }
        taskbar_redraw();
        return;
    }
    if (h->id == ID_BRIGHT) {
        float v = ui_slider_value(bright_rect, e->x);
        if (fabsf(v - sys.brightness) >= 0.01f) sys_set_brightness(v);
        return;
    }
    if (h->id == ID_OUT_VOL && h->arg >= 0 && h->arg < audio_state.noutputs) {
        float v = vol_from_slider(out_dev_rect[h->arg], e->x);
        AudioDevice *d = &audio_state.outputs[h->arg];
        if (fabsf(v - d->volume) >= 0.01f || d->muted) { audio_set_device_volume(d->id, false, v); if (d->def) { sys.volume = v; sys.muted = false; taskbar_redraw(); } }
        return;
    }
    if (h->id == ID_IN_VOL && h->arg >= 0 && h->arg < audio_state.ninputs) {
        float v = vol_from_slider(in_dev_rect[h->arg], e->x);
        AudioDevice *d = &audio_state.inputs[h->arg];
        if (fabsf(v - d->volume) >= 0.01f || d->muted) audio_set_device_volume(d->id, true, v);
        return;
    }
    if (h->id == ID_APP_OUT_VOL && h->arg >= 0 && h->arg < audio_state.nplayback) {
        float v = ui_slider_value(app_out_rect[h->arg], e->x);
        WlAudioStream *s = &audio_state.playback[h->arg];
        if (fabsf(v - s->volume) >= 0.01f || s->muted) audio_set_stream_volume(s->id, false, v);
        return;
    }
    if (h->id == ID_APP_IN_VOL && h->arg >= 0 && h->arg < audio_state.nrecording) {
        float v = ui_slider_value(app_in_rect[h->arg], e->x);
        WlAudioStream *s = &audio_state.recording[h->arg];
        if (fabsf(v - s->volume) >= 0.01f || s->muted) audio_set_stream_volume(s->id, true, v);
        return;
    }
}

static void scroll_quick(const Event *e)
{
    if (mixer_mode) {
        // scroll the mixer list
        float content_h = 28 + audio_state.noutputs * 78 + 10;
        content_h += 28 + (audio_state.ninputs ? audio_state.ninputs * 78 : 28) + 10;
        content_h += 28 + (audio_state.nplayback ? audio_state.nplayback * 90 : 28) + 10;
        content_h += 28 + (audio_state.nrecording ? audio_state.nrecording * 90 : 28) + 20;
        float view_h = 560 - 60;
        float max_scroll = content_h - view_h;
        if (max_scroll < 0) max_scroll = 0;
        smooth_event(&mixer_scroll, &mixer_scroll.seen, e, max_scroll);
        popup_redraw();
        return;
    }
    if (!sys.has_volume || !e->scroll) return; // no step at the end of a touchpad scroll
    float mx = vol_max();
    float v = sys.volume + (e->scroll < 0 ? 0.05f : -0.05f);
    if (v < 0) v = 0; if (v > mx) v = mx;
    sys_set_volume(v);
    play_vol_sound();
    taskbar_redraw();
}

const PopupClass quick_popup = {
    .open = open_quick, .draw = draw_quick, .click = click_quick, .drag = drag_quick, .scroll = scroll_quick,
};
