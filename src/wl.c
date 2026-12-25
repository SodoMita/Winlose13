#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland-egl.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "raylib.h"
#include "rlgl.h"
#include "wl.h"
#include "backend_internal.h"
#include "csd.h"
#include "gfx.h"
#include "ime.h"
#include "util.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-data-control-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"

struct wl_display *g_display;
struct wl_seat *g_seat;

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_pointer *pointer;
static struct wl_keyboard *keyboard;
static struct xdg_wm_base *wm_base;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct zxdg_decoration_manager_v1 *deco_manager;
static struct wl_data_device_manager *data_manager;
static struct wl_data_device *data_device;
static struct wl_data_source *data_source;
static struct wl_data_offer *selection_offer, *dnd_offer;
static char *clip_text; // ours, kept for when nobody holds the clipboard
#define MAX_OWN 8
static struct {
    char *mime, *data;
    size_t len;
} own[MAX_OWN];
static int nown;
static GlobalHook global_hook;
static uint32_t last_serial;

static Win *windows, *graveyard;
static Win *pointer_focus, *keyboard_focus;

// Input methods, through text-input-v3.
static struct zwp_text_input_manager_v3 *ti_manager;
static struct zwp_text_input_v3 *text_input;
static Win *ti_win;               // the window with text-input focus
static bool ti_enabled;
static int ti_x, ti_y, ti_h;      // the caret last sent
static char ti_preedit[512], *ti_commit; // collected until "done"
static int ti_caret = -1;
void wayland_win_redraw(Win *w);
static float ptr_x, ptr_y;
static uint32_t pointer_enter_serial;
static struct wl_cursor_theme *cursor_theme;
static struct wl_surface *cursor_surface;
static char cursor_name[32] = "default";
static const char *frame_cursor; // wins over the app's while on a window's frame

static struct xkb_context *xkb_ctx;
static struct xkb_keymap *xkb_map;
static struct xkb_state *xkb_st;
static uint32_t cur_mods;
// The layout group only arrives with modifier events, so it is kept when a new
// keymap (a virtual keyboard's, say) replaces the old one.
static uint32_t kb_group;
static char layout_name[96], layout_code[16];
static int layout_count;

static int repeat_rate = 30, repeat_delay = 450;
static Event repeat_event;
static uint32_t repeat_key;
static long long repeat_next;
static Win *repeat_win;

static uint32_t press_time, press_button;
static float press_x, press_y;
static Win *press_win;
static int press_count;

static EGLDisplay egl_dpy;
static EGLContext egl_ctx;
static EGLConfig egl_cfg;

typedef struct Output {
    struct wl_output *o;
    uint32_t name;
    int x, y, w, h, hz, scale, transform; // w, h: the mode, before rotation
    char model[64];
    struct Output *next;
} Output;
static Output *outputs;

static void emit(Win *w, const Event *e)
{
    if (w && !w->dead && w->event) w->event(w, e);
}

// Pointer events in the coordinates of what the window draws.
static void pointer_emit(Win *w, const Event *e)
{
    if (!w || w->dead) return;
    Event t = *e;
    if (w->csd) {
        if (!csd_pointer(w, &t)) return;
    } else if (w->popup && t.type != EV_LEAVE) {
        t.x -= (float)w->margin;
        t.y -= (float)w->margin;
    } else if (w->view_w > 0 && t.type != EV_LEAVE) {
        t.x += (float)w->view_x;
        t.y += (float)w->view_y;
    }
    emit(w, &t);
}

/* ---------------------------------------------------------------- outputs */

static void output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
                            int32_t subpixel, const char *make, const char *model, int32_t transform)
{
    Output *out = d;
    out->x = x;
    out->y = y;
    out->transform = transform;
    const char *mk = make && strcmp(make, "Unknown") ? make : "";
    const char *md = model && strcmp(model, "Unknown") ? model : "";
    snprintf(out->model, sizeof out->model, "%s%s%s", mk, *mk && *md ? " " : "", md);
}
static void output_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh)
{
    Output *out = d;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        out->w = w;
        out->h = h;
        out->hz = (refresh + 500) / 1000;
    }
}
static void output_done(void *d, struct wl_output *o)
{
    if (wl_output_changed_hook) wl_output_changed_hook();
}
static void output_scale(void *d, struct wl_output *o, int32_t factor) { ((Output *)d)->scale = factor; }

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry, .mode = output_mode, .done = output_done, .scale = output_scale,
};

int wayland_outputs(struct wl_output **out, int max)
{
    int n = 0;
    for (Output *o = outputs; o && n < max; o = o->next) out[n++] = o->o;
    return n;
}

const char *wayland_output_describe(int index, int *w, int *h, int *hz, int *scale)
{
    Output *o = outputs;
    while (o && index-- > 0) o = o->next;
    if (!o) return NULL;
    bool sideways = o->transform & 1; // rotated by 90 or 270 degrees
    *w = sideways ? o->h : o->w;
    *h = sideways ? o->w : o->h;
    *hz = o->hz;
    *scale = o->scale;
    return o->model;
}

static void fill_output_info(const Output *o, bool primary, WlOutputInfo *out)
{
    memset(out, 0, sizeof *out);
    out->handle = o->o;
    out->x = o->x;
    out->y = o->y;
    bool sideways = o->transform & 1;
    int scale = o->scale > 0 ? o->scale : 1;
    out->width = (sideways ? o->h : o->w) / scale;
    out->height = (sideways ? o->w : o->h) / scale;
    out->scale = scale;
    out->refresh = o->hz;
    out->primary = primary;
    str_copy(out->name, sizeof out->name, o->model[0] ? o->model : "Wayland");
}

int wayland_output_list(WlOutputInfo *out, int max)
{
    int n = 0;
    for (Output *o = outputs; o && n < max; o = o->next, n++)
        fill_output_info(o, n == 0, &out[n]);
    return n;
}

bool wayland_output_info(struct wl_output *handle, WlOutputInfo *out)
{
    if (!handle || !out) return false;
    for (Output *o = outputs; o; o = o->next)
        if (o->o == handle) {
            fill_output_info(o, o == outputs, out);
            return true;
        }
    return false;
}

/* ---------------------------------------------------------------- cursor */

static void apply_cursor(void)
{
    if (!pointer || !cursor_theme || !cursor_surface) return;
    const char *name = frame_cursor ? frame_cursor : cursor_name;
    struct wl_cursor *c = wl_cursor_theme_get_cursor(cursor_theme, name);
    if (!c && !strcmp(name, "text")) c = wl_cursor_theme_get_cursor(cursor_theme, "xterm");
    if (!c) c = wl_cursor_theme_get_cursor(cursor_theme, "left_ptr");
    if (!c) c = wl_cursor_theme_get_cursor(cursor_theme, "default");
    if (!c || !c->image_count) return;
    struct wl_cursor_image *img = c->images[0];
    struct wl_buffer *buf = wl_cursor_image_get_buffer(img);
    wl_pointer_set_cursor(pointer, pointer_enter_serial, cursor_surface, img->hotspot_x, img->hotspot_y);
    wl_surface_attach(cursor_surface, buf, 0, 0);
    wl_surface_damage(cursor_surface, 0, 0, img->width, img->height);
    wl_surface_commit(cursor_surface);
}

void wayland_set_cursor(const char *name)
{
    if (!strcmp(cursor_name, name)) return;
    str_copy(cursor_name, sizeof cursor_name, name);
    apply_cursor();
}

void wayland_set_frame_cursor(const char *name)
{
    if (frame_cursor == name) return; // callers pass literals
    frame_cursor = name;
    apply_cursor();
}

/* ---------------------------------------------------------------- pointer */

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
                      wl_fixed_t x, wl_fixed_t y)
{
    pointer_enter_serial = serial;
    pointer_focus = s ? wl_surface_get_user_data(s) : NULL;
    ptr_x = wl_fixed_to_double(x);
    ptr_y = wl_fixed_to_double(y);
    str_copy(cursor_name, sizeof cursor_name, "default");
    frame_cursor = NULL;
    apply_cursor();
    Event e = { .type = EV_ENTER, .x = ptr_x, .y = ptr_y };
    pointer_emit(pointer_focus, &e);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s)
{
    Event e = { .type = EV_LEAVE, .x = -1000, .y = -1000 };
    pointer_emit(pointer_focus, &e);
    pointer_focus = NULL;
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    ptr_x = wl_fixed_to_double(x);
    ptr_y = wl_fixed_to_double(y);
    Event e = { .type = EV_MOTION, .x = ptr_x, .y = ptr_y, .mods = cur_mods };
    pointer_emit(pointer_focus, &e);
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time,
                       uint32_t button, uint32_t state)
{
    last_serial = serial;
    bool down = state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (down) {
        if (pointer_focus == press_win && button == press_button && time - press_time < 420 &&
            fabsf(ptr_x - press_x) < 6 && fabsf(ptr_y - press_y) < 6)
            press_count++;
        else
            press_count = 1;
        press_win = pointer_focus;
        press_button = button;
        press_time = time;
        press_x = ptr_x;
        press_y = ptr_y;
    }
    Event e = { .type = down ? EV_PRESS : EV_RELEASE, .x = ptr_x, .y = ptr_y,
                .button = button, .mods = cur_mods, .clicks = press_count };
    pointer_emit(pointer_focus, &e);
}
// One wheel step or touchpad move arrives as several events ending in "frame".
static struct {
    float value;
    int source;
    bool moved, stopped;
    uint32_t time;
} axis;

static void axis_flush(void)
{
    Event e = { .type = EV_SCROLL, .x = ptr_x, .y = ptr_y, .scroll = axis.value, .source = axis.source,
                .time = axis.time, .mods = cur_mods };
    if (axis.moved) pointer_emit(pointer_focus, &e);
    if (axis.stopped) {
        e.scroll = 0;
        e.stop = true;
        pointer_emit(pointer_focus, &e);
    }
    axis.value = 0;
    axis.moved = axis.stopped = false;
    axis.source = SCROLL_WHEEL;
}

static void ptr_axis(void *d, struct wl_pointer *p, uint32_t time, uint32_t which, wl_fixed_t value)
{
    if (which != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    axis.value += (float)wl_fixed_to_double(value);
    axis.time = time;
    axis.moved = true;
    if (wl_pointer_get_version(p) < WL_POINTER_FRAME_SINCE_VERSION) axis_flush();
}
static void ptr_frame(void *d, struct wl_pointer *p) { axis_flush(); }
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s) { axis.source = (int)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t time, uint32_t which)
{
    if (which != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    axis.time = time;
    axis.stopped = true;
}
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}

static const struct wl_pointer_listener pointer_listener = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button, .axis = ptr_axis,
    .frame = ptr_frame, .axis_source = ptr_axis_source, .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_discrete,
};

/* ---------------------------------------------------------------- keyboard */

// The indicator code XKB gives a layout: "Russian" is "RU", "English (US)" "EN".
static void short_name(const char *name, char *out, size_t n)
{
    char path[512], line[512], code[16] = "", own[16] = "", found[16] = "";
    const char *root = getenv("XKB_CONFIG_ROOT");
    snprintf(path, sizeof path, "%s/rules/evdev.xml", root ? root : "/usr/share/X11/xkb");
    FILE *f = fopen(path, "r");
    bool variant = false;
    while (f && !found[0] && fgets(line, sizeof line, f)) {
        const char *p;
        if (strstr(line, "<layout>") || strstr(line, "<layout ")) variant = false, code[0] = 0;
        else if (strstr(line, "<variant>") || strstr(line, "<variant ")) variant = true, own[0] = 0;
        else if ((p = strstr(line, "<shortDescription>"))) sscanf(p + 18, "%15[^<]", variant ? own : code);
        else if ((p = strstr(line, "<description>"))) {
            size_t len = strlen(name);
            if (!strncmp(p + 13, name, len) && !strncmp(p + 13 + len, "</description>", 14))
                str_copy(found, sizeof found, variant && own[0] ? own : code);
        }
    }
    if (f) fclose(f);
    if (!found[0]) snprintf(found, sizeof found, "%.2s", name);
    for (char *c = found; *c; c++)
        if (*c >= 'a' && *c <= 'z') *c -= 'a' - 'A';
    str_copy(out, n, found);
}

static void layout_update(void)
{
    int count = (int)xkb_keymap_num_layouts(xkb_map);
    xkb_layout_index_t group = xkb_state_serialize_layout(xkb_st, XKB_STATE_LAYOUT_EFFECTIVE);
    const char *name = xkb_keymap_layout_get_name(xkb_map, group);
    if (!name) name = "";
    if (count == layout_count && !strcmp(name, layout_name)) return;
    layout_count = count;
    str_copy(layout_name, sizeof layout_name, name);
    short_name(name, layout_code, sizeof layout_code);
    if (wl_layout_hook) wl_layout_hook();
}

const char *wayland_layout_name(void) { return layout_name; }
const char *wayland_layout_code(void) { return layout_code; }
int wayland_layout_count(void) { return layout_count; }
int wayland_layout_group(void) { return (int)kb_group; }

void wayland_layout_next(void)
{
    // The compositor owns the active layout on Wayland.
}

void wayland_layout_languages(char *out, size_t n)
{
    // Looked up in evdev.xml again only when the layouts change.
    static char names[512], codes[64];
    char now[512] = "";
    int count = xkb_map ? (int)xkb_keymap_num_layouts(xkb_map) : 0;
    for (int g = 0; g < count; g++) {
        const char *name = xkb_keymap_layout_get_name(xkb_map, (xkb_layout_index_t)g);
        size_t l = strlen(now);
        snprintf(now + l, sizeof now - l, "%s\n", name ? name : "");
    }
    if (strcmp(now, names)) {
        str_copy(names, sizeof names, now);
        codes[0] = 0;
        for (int g = 0; g < count; g++) {
            const char *name = xkb_keymap_layout_get_name(xkb_map, (xkb_layout_index_t)g);
            char code[16];
            if (!name) continue;
            short_name(name, code, sizeof code);
            for (char *c = code; *c; c++)
                if (*c >= 'A' && *c <= 'Z') *c += 'a' - 'A';
            size_t l = strlen(codes);
            if (code[0] && !strstr(codes, code)) snprintf(codes + l, sizeof codes - l, "%s%s", l ? "," : "", code);
        }
    }
    str_copy(out, n, codes);
}

// The character a key types on one layout at one shift level, or 0.
static unsigned key_char(xkb_keycode_t key, xkb_layout_index_t layout, xkb_level_index_t level)
{
    const xkb_keysym_t *syms;
    if (xkb_keymap_key_get_syms_by_level(xkb_map, key, layout, level, &syms) < 1) return 0;
    return xkb_keysym_to_utf32(syms[0]);
}

bool wayland_relayout(const char *in, int from, int to, char *out, size_t n)
{
    if (!xkb_map || from == to) return false;
    size_t j = 0;
    bool changed = false;
    for (const unsigned char *s = (const unsigned char *)in; *s;) {
        unsigned c = *s++;
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (extra) c &= 0x3F >> extra;
        while (extra-- && (*s & 0xC0) == 0x80) c = (c << 6) | (*s++ & 0x3F);
        unsigned r = c == ' ' ? ' ' : 0;
        for (xkb_keycode_t k = xkb_keymap_min_keycode(xkb_map); !r && k <= xkb_keymap_max_keycode(xkb_map); k++)
            for (xkb_level_index_t level = 0; !r && level < 2; level++)
                if (key_char(k, (xkb_layout_index_t)from, level) == c) r = key_char(k, (xkb_layout_index_t)to, level);
        char utf8[8];
        int l = r ? xkb_keysym_to_utf8(xkb_utf32_to_keysym(r), utf8, sizeof utf8) - 1 : 0;
        if (l < 1 || j + l >= n) return false;
        memcpy(out + j, utf8, l);
        j += l;
        changed |= r != c;
    }
    out[j] = 0;
    return changed;
}

static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
        close(fd);
        return;
    }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    struct xkb_keymap *km = xkb_keymap_new_from_string(xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
    munmap(map, size);
    if (!km) return;
    if (xkb_st) xkb_state_unref(xkb_st);
    if (xkb_map) xkb_keymap_unref(xkb_map);
    xkb_map = km;
    xkb_st = xkb_state_new(km);
    xkb_state_update_mask(xkb_st, 0, 0, 0, 0, 0, kb_group);
    layout_update();
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys)
{
    last_serial = serial;
    keyboard_focus = s ? wl_surface_get_user_data(s) : NULL;
    Event e = { .type = EV_FOCUS_IN };
    emit(keyboard_focus, &e);
}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
    Event e = { .type = EV_FOCUS_OUT };
    emit(keyboard_focus, &e);
    keyboard_focus = NULL;
    repeat_key = 0;
}
static void kb_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
    last_serial = serial;
    if (!xkb_st) return;
    xkb_keycode_t code = key + 8;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (key == repeat_key) repeat_key = 0;
        return;
    }
    Event e = { .type = EV_KEY, .mods = cur_mods };
    e.sym = xkb_state_key_get_one_sym(xkb_st, code);
    if (cur_mods & (MOD_CTRL | MOD_ALT | MOD_SUPER)) {
        // Use the first layout, or else the first Latin one, so Ctrl+C keeps
        // working with Cyrillic layouts in any order.
        const xkb_keysym_t *syms;
        if (xkb_keymap_key_get_syms_by_level(xkb_map, code, 0, 0, &syms) > 0) e.sym = syms[0];
        for (xkb_layout_index_t l = 1;
             e.sym >= 0x80 && e.sym < 0xfd00 && l < xkb_keymap_num_layouts_for_key(xkb_map, code); l++)
            if (xkb_keymap_key_get_syms_by_level(xkb_map, code, l, 0, &syms) > 0 && syms[0] < 0x80) e.sym = syms[0];
    } else {
        xkb_state_key_get_utf8(xkb_st, code, e.text, sizeof e.text);
        unsigned char c = (unsigned char)e.text[0];
        if (c < 0x20 || c == 0x7f) e.text[0] = 0;
    }
    if (xkb_keymap_key_repeats(xkb_map, code)) {
        repeat_key = key;
        repeat_event = e;
        repeat_win = keyboard_focus;
        repeat_next = now_ms() + repeat_delay;
    }
    emit(keyboard_focus, &e);
}
static void kb_modifiers(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t depressed,
                         uint32_t latched, uint32_t locked, uint32_t group)
{
    if (!xkb_st) return;
    xkb_state_update_mask(xkb_st, depressed, latched, locked, 0, 0, group);
    cur_mods = 0;
    if (xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) cur_mods |= MOD_CTRL;
    if (xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) cur_mods |= MOD_SHIFT;
    if (xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) cur_mods |= MOD_ALT;
    if (xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0) cur_mods |= MOD_SUPER;
    kb_group = group;
    layout_update();
}
static void kb_repeat_info(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
    repeat_rate = rate;
    repeat_delay = delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = kb_keymap, .enter = kb_enter, .leave = kb_leave, .key = kb_key,
    .modifiers = kb_modifiers, .repeat_info = kb_repeat_info,
};

/* ---------------------------------------------------------------- input method */

// Turns the input method on while ti_win's focused text field is drawn, and
// tells it where the caret is.
static void text_input_update(void)
{
    if (!text_input) return;
    bool want = ti_win && ti_win->ime_on;
    int x = want ? (int)ti_win->ime_x : 0, y = want ? (int)ti_win->ime_y : 0, h = want ? (int)ceilf(ti_win->ime_h) : 0;
    if (want == ti_enabled && x == ti_x && y == ti_y && h == ti_h) return;
    if (want) {
        if (!ti_enabled) {
            zwp_text_input_v3_enable(text_input);
            zwp_text_input_v3_set_content_type(text_input, ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE,
                                               ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
        }
        zwp_text_input_v3_set_cursor_rectangle(text_input, x, y, 1, h);
    } else
        zwp_text_input_v3_disable(text_input);
    zwp_text_input_v3_commit(text_input);
    ti_enabled = want, ti_x = x, ti_y = y, ti_h = h;
    if (!want && *ime_preedit()) {
        ime_set_preedit("", -1);
        if (ti_win) wayland_win_redraw(ti_win);
    }
}

static void ti_enter(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s)
{
    ti_win = s ? wl_surface_get_user_data(s) : NULL;
    ti_enabled = false;
    ti_x = ti_y = ti_h = 0;
    text_input_update();
}
static void ti_leave(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s)
{
    Win *left = ti_win;
    ti_win = NULL;
    text_input_update(); // disables
    if (*ime_preedit()) {
        ime_set_preedit("", -1);
        if (left) wayland_win_redraw(left);
    }
}
static void ti_preedit_string(void *d, struct zwp_text_input_v3 *t, const char *text, int32_t begin, int32_t end)
{
    str_copy(ti_preedit, sizeof ti_preedit, text ? text : "");
    ti_caret = begin;
}
static void ti_commit_string(void *d, struct zwp_text_input_v3 *t, const char *text)
{
    free(ti_commit);
    ti_commit = text ? strdup(text) : NULL;
}
static void ti_delete_surrounding(void *d, struct zwp_text_input_v3 *t, uint32_t before, uint32_t after) {}
static void ti_done(void *d, struct zwp_text_input_v3 *t, uint32_t serial)
{
    ime_set_preedit("", -1);
    if (ti_commit) ime_commit(ti_win, ti_commit);
    free(ti_commit);
    ti_commit = NULL;
    ime_set_preedit(ti_preedit, ti_caret);
    ti_preedit[0] = 0;
    ti_caret = -1;
    if (ti_win) wayland_win_redraw(ti_win);
}
static const struct zwp_text_input_v3_listener text_input_listener = {
    .enter = ti_enter, .leave = ti_leave, .preedit_string = ti_preedit_string, .commit_string = ti_commit_string,
    .delete_surrounding_text = ti_delete_surrounding, .done = ti_done,
};

/* ---------------------------------------------------------------- seat */

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps)
{
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
        pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(pointer, &pointer_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && pointer) {
        wl_pointer_release(pointer);
        pointer = NULL;
        pointer_focus = NULL;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
        keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && keyboard) {
        wl_keyboard_release(keyboard);
        keyboard = NULL;
        keyboard_focus = NULL;
        repeat_key = 0;
    }
}
static void seat_name(void *d, struct wl_seat *seat, const char *name) {}
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

/* ---------------------------------------------------------------- clipboard */

// Each offer keeps its types, as "\ntype\ntype\n".
static void offer_offer(void *d, struct wl_data_offer *o, const char *mime)
{
    char **types = d;
    size_t old = *types ? strlen(*types) : 0;
    char *t = realloc(*types, old + strlen(mime) + 3);
    if (!t) return;
    sprintf(t + old, "%s%s\n", old ? "" : "\n", mime);
    *types = t;
}
static void offer_source_actions(void *d, struct wl_data_offer *o, uint32_t a) {}
static void offer_action(void *d, struct wl_data_offer *o, uint32_t a) {}
static const struct wl_data_offer_listener offer_listener = {
    .offer = offer_offer, .source_actions = offer_source_actions, .action = offer_action,
};
static void destroy_offer(struct wl_data_offer *o)
{
    char **types = wl_data_offer_get_user_data(o);
    if (types) free(*types), free(types);
    wl_data_offer_destroy(o);
}
static bool offer_has(struct wl_data_offer *o, const char *mime)
{
    char **types = o ? wl_data_offer_get_user_data(o) : NULL;
    if (!types || !*types) return false;
    char pat[160];
    snprintf(pat, sizeof pat, "\n%s\n", mime);
    return strstr(*types, pat) != NULL;
}
static void dd_data_offer(void *d, struct wl_data_device *dd, struct wl_data_offer *o)
{
    wl_data_offer_add_listener(o, &offer_listener, calloc(1, sizeof(char *)));
}
static void dd_enter(void *d, struct wl_data_device *dd, uint32_t serial, struct wl_surface *s,
                     wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o)
{
    dnd_offer = o;
}
static void dd_leave(void *d, struct wl_data_device *dd)
{
    if (dnd_offer) destroy_offer(dnd_offer);
    dnd_offer = NULL;
}
static void dd_motion(void *d, struct wl_data_device *dd, uint32_t time, wl_fixed_t x, wl_fixed_t y) {}
static void dd_drop(void *d, struct wl_data_device *dd) {}
static void dd_selection(void *d, struct wl_data_device *dd, struct wl_data_offer *o)
{
    if (selection_offer && selection_offer != o) destroy_offer(selection_offer);
    selection_offer = o;
}
static const struct wl_data_device_listener dd_listener = {
    .data_offer = dd_data_offer, .enter = dd_enter, .leave = dd_leave,
    .motion = dd_motion, .drop = dd_drop, .selection = dd_selection,
};

static void src_target(void *d, struct wl_data_source *s, const char *mime) {}
static void src_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd)
{
    for (int i = 0; i < nown; i++) {
        if (strcmp(own[i].mime, mime)) continue;
        const char *p = own[i].data;
        size_t left = own[i].len;
        fcntl(fd, F_SETFL, O_NONBLOCK);
        while (left) {
            ssize_t n = write(fd, p, left);
            if (n > 0) {
                p += n;
                left -= (size_t)n;
                continue;
            }
            // Wait for the reader, but never let a stuck one freeze us.
            struct pollfd w = { .fd = fd, .events = POLLOUT };
            if ((errno != EAGAIN && errno != EINTR) || poll(&w, 1, 500) <= 0) break;
        }
        break;
    }
    close(fd);
}
static void src_cancelled(void *d, struct wl_data_source *s)
{
    wl_data_source_destroy(s);
    if (s == data_source) data_source = NULL;
}
static void src_dnd_drop(void *d, struct wl_data_source *s) {}
static void src_dnd_finished(void *d, struct wl_data_source *s) {}
static void src_action(void *d, struct wl_data_source *s, uint32_t a) {}
static const struct wl_data_source_listener source_listener = {
    .target = src_target, .send = src_send, .cancelled = src_cancelled,
    .dnd_drop_performed = src_dnd_drop, .dnd_finished = src_dnd_finished, .action = src_action,
};

static void forget_own(void)
{
    for (int i = 0; i < nown; i++) free(own[i].mime), free(own[i].data);
    nown = 0;
}

void wayland_copy_data(const WlData *data, int n)
{
    char *text = NULL;
    forget_own();
    for (int i = 0; i < n && nown < MAX_OWN; i++) {
        char *copy = malloc(data[i].len + 1);
        if (!copy) continue;
        memcpy(copy, data[i].data, data[i].len);
        copy[data[i].len] = 0;
        if (!strcmp(data[i].mime, "text/plain;charset=utf-8")) text = strdup(copy);
        own[nown].mime = strdup(data[i].mime);
        own[nown].data = copy;
        own[nown++].len = data[i].len;
    }
    free(clip_text);
    clip_text = text;
    if (!data_manager || !data_device) return;
    if (data_source) wl_data_source_destroy(data_source);
    data_source = wl_data_device_manager_create_data_source(data_manager);
    wl_data_source_add_listener(data_source, &source_listener, NULL);
    for (int i = 0; i < nown; i++) wl_data_source_offer(data_source, own[i].mime);
    wl_data_device_set_selection(data_device, data_source, last_serial);
}

void wayland_copy(const char *text)
{
    char *t = strdup(text); // `text` may be what we hold now
    if (!t) return;
    size_t l = strlen(t);
    WlData d[] = { { "text/plain;charset=utf-8", t, l }, { "text/plain", t, l }, { "UTF8_STRING", t, l } };
    wayland_copy_data(d, 3);
    free(t);
}

void wayland_copy_clear(void)
{
    forget_own();
    free(clip_text);
    clip_text = NULL;
    if (data_source) wl_data_source_destroy(data_source);
    data_source = NULL;
    if (data_device) wl_data_device_set_selection(data_device, NULL, last_serial);
}


// -1 if another program holds the clipboard, else whether we have `mime`.
static int own_data(const char *mime, const char **data, size_t *len)
{
    int r = wl_paste_hook ? wl_paste_hook(mime, data, len) : -1;
    if (r >= 0 || !data_source) return r;
    for (int i = 0; i < nown; i++)
        if (!strcmp(own[i].mime, mime)) {
            *data = own[i].data;
            *len = own[i].len;
            return 1;
        }
    return 0;
}

bool wayland_clipboard_empty(void)
{
    const char *d;
    size_t n;
    return !selection_offer && own_data("", &d, &n) < 0;
}

bool wayland_paste_offers(const char *mime)
{
    const char *d;
    size_t n;
    int r = own_data(mime, &d, &n);
    return r >= 0 ? r : offer_has(selection_offer, mime);
}

char *wayland_paste_data(const char *mime, size_t *len)
{
    const char *d;
    size_t n = 0;
    int r = own_data(mime, &d, &n); // reading our own offer would deadlock
    if (r >= 0) {
        char *copy = r ? malloc(n + 1) : NULL;
        if (copy) memcpy(copy, d, n), copy[n] = 0;
        if (copy && len) *len = n;
        return copy;
    }
    int fd[2];
    if (!offer_has(selection_offer, mime) || pipe2(fd, O_CLOEXEC)) return NULL;
    wl_data_offer_receive(selection_offer, mime, fd[1]);
    close(fd[1]);
    wl_display_flush(g_display);
    size_t cap = 4096, got = 0;
    char *buf = malloc(cap);
    struct pollfd p = { .fd = fd[0], .events = POLLIN };
    // All of it or nothing: a source may take a while to encode a picture.
    for (int wait = 3000; buf && poll(&p, 1, wait) > 0; wait = 1000) {
        if (got + 1024 > cap) {
            char *nb = cap < (1u << 26) ? realloc(buf, cap * 2) : NULL;
            if (!nb) break;
            buf = nb;
            cap *= 2;
        }
        ssize_t k = read(fd[0], buf + got, cap - got - 1);
        if (k < 0) break;
        if (!k) {
            close(fd[0]);
            buf[got] = 0;
            if (len) *len = got;
            return buf;
        }
        got += (size_t)k;
    }
    close(fd[0]);
    free(buf);
    return NULL;
}

char *wayland_paste(void)
{
    if (wayland_clipboard_empty()) return clip_text ? strdup(clip_text) : NULL;
    static const char *const types[] = { "text/plain;charset=utf-8", "UTF8_STRING", "text/plain" };
    for (int i = 0; i < 3; i++)
        if (wayland_paste_offers(types[i])) return wayland_paste_data(types[i], NULL);
    return NULL;
}

/* ---------------------------------------------------------------- surfaces */

static void surface_enter(void *d, struct wl_surface *s, struct wl_output *o)
{
    Win *w = d;
    w->output = o;
    if (wl_surface_get_version(s) < 6) {
        for (Output *out = outputs; out; out = out->next)
            if (out->o == o && out->scale > 0 && out->scale != w->scale) {
                w->scale = out->scale;
                w->dirty = true;
            }
    }
}
static void surface_leave(void *d, struct wl_surface *s, struct wl_output *o) {}
static void surface_pref_scale(void *d, struct wl_surface *s, int32_t factor)
{
    Win *w = d;
    if (factor > 0 && factor != w->scale) {
        w->scale = factor;
        w->dirty = true;
    }
}
static void surface_pref_transform(void *d, struct wl_surface *s, uint32_t t) {}
static const struct wl_surface_listener surface_listener = {
    .enter = surface_enter, .leave = surface_leave,
    .preferred_buffer_scale = surface_pref_scale, .preferred_buffer_transform = surface_pref_transform,
};

static void layer_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t width, uint32_t height)
{
    Win *w = d;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (width > 0) w->width = (int)width;
    if (height > 0) w->height = (int)height;
    w->configured = true;
    w->dirty = true;
    Event e = { .type = EV_CONFIGURE };
    emit(w, &e);
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *ls)
{
    Win *w = d;
    Event e = { .type = EV_CLOSE };
    if (w->event) w->event(w, &e);
    else wayland_win_destroy(w);
}
static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure, .closed = layer_closed,
};

static void xsurf_configure(void *d, struct xdg_surface *xs, uint32_t serial)
{
    Win *w = d;
    xdg_surface_ack_configure(xs, serial);
    if (w->csd)
        csd_configure(w, w->pending_width, w->pending_height, w->tiled);
    else if (!w->popup) {
        w->width = w->pending_width > 0 ? w->pending_width : w->req_width;
        w->height = w->pending_height > 0 ? w->pending_height : w->req_height;
    }
    w->configured = true;
    w->dirty = true;
    Event e = { .type = EV_CONFIGURE };
    emit(w, &e);
}
static const struct xdg_surface_listener xsurf_listener = { .configure = xsurf_configure };

static void top_configure(void *d, struct xdg_toplevel *t, int32_t width, int32_t height, struct wl_array *states)
{
    Win *w = d;
    w->pending_width = width;
    w->pending_height = height;
    w->maximized = w->activated = w->fullscreen = w->tiled = false;
    uint32_t *s;
    wl_array_for_each(s, states) {
        if (*s == XDG_TOPLEVEL_STATE_MAXIMIZED) w->maximized = true;
        if (*s == XDG_TOPLEVEL_STATE_FULLSCREEN) w->fullscreen = true;
        if (*s == XDG_TOPLEVEL_STATE_ACTIVATED) w->activated = true;
        if (*s >= XDG_TOPLEVEL_STATE_TILED_LEFT && *s <= XDG_TOPLEVEL_STATE_TILED_BOTTOM) w->tiled = true;
    }
}
static void top_close(void *d, struct xdg_toplevel *t)
{
    Win *w = d;
    Event e = { .type = EV_CLOSE };
    emit(w, &e);
}
static const struct xdg_toplevel_listener top_listener = { .configure = top_configure, .close = top_close };

static void wm_ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_listener = { .ping = wm_ping };

static Win *win_new(struct wl_output *output)
{
    Win *w = calloc(1, sizeof *w);
    w->scale = 1;
    w->output = output;
    w->surface = wl_compositor_create_surface(compositor);
    wl_surface_add_listener(w->surface, &surface_listener, w);
    w->next = windows;
    windows = w;
    return w;
}

Win *wayland_win_layer(const LayerDesc *d)
{
    if (!layer_shell) {
        fprintf(stderr, "winlose: compositor lacks wlr-layer-shell\n");
        return NULL;
    }
    Win *w = win_new(d->output);
    w->width = d->width;
    w->height = d->height;
    w->layer = zwlr_layer_shell_v1_get_layer_surface(layer_shell, w->surface, d->output, d->layer, d->ns);
    zwlr_layer_surface_v1_add_listener(w->layer, &layer_listener, w);
    zwlr_layer_surface_v1_set_anchor(w->layer, d->anchor);
    zwlr_layer_surface_v1_set_size(w->layer, d->width, d->height);
    zwlr_layer_surface_v1_set_exclusive_zone(w->layer, d->exclusive_zone);
    zwlr_layer_surface_v1_set_margin(w->layer, d->margin_top, d->margin_right, d->margin_bottom, d->margin_left);
    zwlr_layer_surface_v1_set_keyboard_interactivity(w->layer, d->keyboard);
    wl_surface_commit(w->surface);
    return w;
}

static void popup_configure(void *d, struct xdg_popup *p, int32_t x, int32_t y, int32_t width, int32_t height) {}
static void popup_done(void *d, struct xdg_popup *p)
{
    Win *w = d;
    Event e = { .type = EV_CLOSE };
    emit(w, &e);
}
static const struct xdg_popup_listener popup_listener = { .configure = popup_configure, .popup_done = popup_done };

Win *wayland_win_popup(Win *parent, int x, int y, int aw, int ah, int width, int height, int margin)
{
    if (!parent->xsurf) return NULL;
    Win *w = win_new(NULL);
    w->scale = parent->scale;
    w->width = width;
    w->height = height;
    w->margin = margin;
    struct xdg_positioner *pos = xdg_wm_base_create_positioner(wm_base);
    xdg_positioner_set_size(pos, width, height);
    xdg_positioner_set_anchor_rect(pos, x, y, aw, ah);
    xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_BOTTOM);
    xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_BOTTOM);
    xdg_positioner_set_constraint_adjustment(pos, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
                                                      XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y);
    w->xsurf = xdg_wm_base_get_xdg_surface(wm_base, w->surface);
    xdg_surface_add_listener(w->xsurf, &xsurf_listener, w);
    w->popup = xdg_surface_get_popup(w->xsurf, parent->xsurf, pos);
    xdg_popup_add_listener(w->popup, &popup_listener, w);
    xdg_positioner_destroy(pos);
    xdg_surface_set_window_geometry(w->xsurf, margin, margin, width, height);
    wl_surface_commit(w->surface);
    return w;
}

Win *wayland_win_toplevel(const char *app_id, const char *title, int width, int height, const char *icon)
{
    Win *w = win_new(NULL);
    w->req_width = width;
    w->req_height = height;
    w->xsurf = xdg_wm_base_get_xdg_surface(wm_base, w->surface);
    xdg_surface_add_listener(w->xsurf, &xsurf_listener, w);
    w->toplevel = xdg_surface_get_toplevel(w->xsurf);
    xdg_toplevel_add_listener(w->toplevel, &top_listener, w);
    xdg_toplevel_set_app_id(w->toplevel, app_id);
    xdg_toplevel_set_title(w->toplevel, title);
    csd_attach(w, app_id, title, icon);
    xdg_toplevel_set_min_size(w->toplevel, 320, 240 + CSD_TITLE_H);
    if (deco_manager) {
        w->deco = zxdg_decoration_manager_v1_get_toplevel_decoration(deco_manager, w->toplevel);
        zxdg_toplevel_decoration_v1_set_mode(w->deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    }
    wl_surface_commit(w->surface);
    return w;
}

void wayland_win_set_title(Win *w, const char *title)
{
    if (w->toplevel) xdg_toplevel_set_title(w->toplevel, title);
    csd_set_title(w, title);
}

void wayland_win_set_fullscreen(Win *w, bool on)
{
    if (!w->toplevel) return;
    if (on) xdg_toplevel_set_fullscreen(w->toplevel, NULL);
    else xdg_toplevel_unset_fullscreen(w->toplevel);
}

void wayland_win_resize_layer(Win *w, int width, int height)
{
    if (!w->layer) return;
    zwlr_layer_surface_v1_set_size(w->layer, width, height);
    wl_surface_commit(w->surface);
}

void wayland_win_set_bounds(Win *w, int x, int y, int width, int height)
{
    if (!w || !w->layer) return;
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    zwlr_layer_surface_v1_set_size(w->layer, width, height);
    zwlr_layer_surface_v1_set_margin(w->layer, y, 0, 0, x);
    wl_surface_commit(w->surface);
    w->dirty = true;
}

void wayland_win_interactive_move(Win *w)
{
    if (w->toplevel && g_seat) xdg_toplevel_move(w->toplevel, g_seat, last_serial);
}

void wayland_win_interactive_resize(Win *w, unsigned edges)
{
    if (w->toplevel && g_seat) xdg_toplevel_resize(w->toplevel, g_seat, last_serial, edges);
}

void wayland_win_window_menu(Win *w, int x, int y)
{
    if (w->toplevel && g_seat) xdg_toplevel_show_window_menu(w->toplevel, g_seat, last_serial, x, y);
}

void wayland_win_set_maximized(Win *w, bool on)
{
    if (!w->toplevel) return;
    if (on) xdg_toplevel_set_maximized(w->toplevel);
    else xdg_toplevel_unset_maximized(w->toplevel);
}

void wayland_win_minimize(Win *w)
{
    if (w->toplevel) xdg_toplevel_set_minimized(w->toplevel);
}

void wayland_win_destroy(Win *w)
{
    if (!w || w->dead) return;
    w->dead = true;
    csd_free(w); // closes its flyout, which must go before the window
    for (Win **pp = &windows; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            break;
        }
    if (pointer_focus == w) pointer_focus = NULL;
    if (keyboard_focus == w) keyboard_focus = NULL;
    if (ti_win == w) ti_win = NULL;
    if (repeat_win == w) repeat_key = 0;
    if (press_win == w) press_win = NULL;
    if (w->frame) wl_callback_destroy(w->frame);
    w->frame = NULL;
    if (w->egl_surface) {
        eglMakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, egl_ctx);
        eglDestroySurface(egl_dpy, w->egl_surface);
    }
    if (w->egl_window) wl_egl_window_destroy(w->egl_window);
    if (w->layer) zwlr_layer_surface_v1_destroy(w->layer);
    if (w->deco) zxdg_toplevel_decoration_v1_destroy(w->deco);
    if (w->toplevel) xdg_toplevel_destroy(w->toplevel);
    if (w->popup) xdg_popup_destroy(w->popup);
    if (w->xsurf) xdg_surface_destroy(w->xsurf);
    wl_surface_destroy(w->surface);
    // Freed later: the caller may still be inside one of this window's handlers.
    w->next = graveyard;
    graveyard = w;
}

void wayland_win_redraw(Win *w)
{
    if (w && !w->dead) w->dirty = true;
}

void wayland_win_input_region(Win *w, const Rectangle *rects, int n)
{
    struct wl_region *r = wl_compositor_create_region(compositor);
    for (int i = 0; i < n; i++)
        wl_region_add(r, (int)rects[i].x, (int)rects[i].y, (int)ceilf(rects[i].width), (int)ceilf(rects[i].height));
    wl_surface_set_input_region(w->surface, r);
    wl_region_destroy(r);
}

/* ---------------------------------------------------------------- render */

static void frame_done(void *d, struct wl_callback *cb, uint32_t time)
{
    Win *w = d;
    wl_callback_destroy(cb);
    w->frame = NULL;
}
static const struct wl_callback_listener frame_listener = { .done = frame_done };

static void render(Win *w)
{
    int sw = w->width, sh = w->height;
    if (w->csd) csd_surface_size(w, &sw, &sh);
    else if (w->popup) {
        sw += 2 * w->margin;
        sh += 2 * w->margin;
    }
    int bw = sw * w->scale, bh = sh * w->scale;
    if (bw <= 0 || bh <= 0 || !w->draw) return;
    if (!w->egl_window) {
        w->egl_window = wl_egl_window_create(w->surface, bw, bh);
        w->egl_surface = eglCreateWindowSurface(egl_dpy, egl_cfg, (EGLNativeWindowType)w->egl_window, NULL);
        if (w->egl_surface == EGL_NO_SURFACE) {
            fprintf(stderr, "winlose: eglCreateWindowSurface failed 0x%x\n", eglGetError());
            return;
        }
        eglMakeCurrent(egl_dpy, w->egl_surface, w->egl_surface, egl_ctx);
        eglSwapInterval(egl_dpy, 0);
    } else {
        wl_egl_window_resize(w->egl_window, bw, bh, 0, 0);
    }
    eglMakeCurrent(egl_dpy, w->egl_surface, w->egl_surface, egl_ctx);
    wl_surface_set_buffer_scale(w->surface, w->scale);
    w->dirty = false;
    gfx_frame_begin(sw, sh, w->scale);
    ime_frame_begin();
    if (w->csd) csd_begin(w);
    else if (w->popup) gfx_set_offset((float)w->margin, (float)w->margin, w->width, w->height);
    else if (w->view_w > 0) {
        gfx_set_offset(-(float)w->view_x, -(float)w->view_y, w->view_w, w->view_h);
        gfx_set_origin((float)w->view_x, (float)w->view_y);
    }
    w->draw(w);
    if (!w->dead && w->csd) csd_end(w);
    else if (!w->dead && w->popup) {
        Rectangle in = { (float)w->margin, (float)w->margin, (float)w->width, (float)w->height };
        wayland_win_input_region(w, &in, 1);
    }
    w->ime_on = !w->dead && ime_frame_field(&w->ime_x, &w->ime_y, &w->ime_h);
    gfx_frame_end();
    if (w->dead) return;
    if (w == ti_win) text_input_update();
    w->frame = wl_surface_frame(w->surface);
    wl_callback_add_listener(w->frame, &frame_listener, w);
    eglSwapBuffers(egl_dpy, w->egl_surface);
}

static void reap_graveyard(void)
{
    while (graveyard) {
        Win *n = graveyard->next;
        free(graveyard);
        graveyard = n;
    }
}

bool wayland_iterate(struct pollfd *extra, int nextra, int timeout_ms)
{
    reap_graveyard();
    for (Win *w = windows, *next; w; w = next) {
        next = w->next;
        if (!w->dead && w->configured && w->dirty && !w->frame) render(w);
    }

    while (wl_display_prepare_read(g_display) != 0) wl_display_dispatch_pending(g_display);
    if (wl_display_flush(g_display) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(g_display);
        return false;
    }

    struct pollfd fds[8];
    fds[0].fd = wl_display_get_fd(g_display);
    fds[0].events = POLLIN;
    fds[0].revents = 0;
    if (nextra > 7) nextra = 7;
    for (int i = 0; i < nextra; i++) fds[i + 1] = extra[i];

    int t = timeout_ms;
    if (repeat_key) {
        long long d = repeat_next - now_ms();
        if (d < 0) d = 0;
        if (t < 0 || d < t) t = (int)d;
    }
    for (Win *w = windows; w; w = w->next) {
        if (w->configured && w->dirty && !w->frame && w->draw) t = 0;
        int c = w->csd ? csd_timeout(w) : -1;
        if (c >= 0 && (t < 0 || c < t)) t = c;
    }

    int r = poll(fds, nextra + 1, t);
    if (r > 0 && (fds[0].revents & POLLIN)) {
        if (wl_display_read_events(g_display) < 0) return false;
    } else {
        wl_display_cancel_read(g_display);
        if (r > 0 && (fds[0].revents & (POLLERR | POLLHUP))) return false;
    }
    if (wl_display_dispatch_pending(g_display) < 0) return false;
    for (int i = 0; i < nextra; i++) extra[i].revents = r > 0 ? fds[i + 1].revents : 0;

    if (repeat_key && now_ms() >= repeat_next) {
        emit(repeat_win, &repeat_event);
        repeat_next = now_ms() + 1000 / (repeat_rate > 0 ? repeat_rate : 25);
    }

    // Ticking may open or close popups, so collect the framed windows first.
    Win *framed[8];
    int nframed = 0;
    for (Win *w = windows; w && nframed < 8; w = w->next)
        if (w->csd) framed[nframed++] = w;
    for (int i = 0; i < nframed; i++)
        if (!framed[i]->dead) csd_tick(framed[i]);
    return true;
}

/* ---------------------------------------------------------------- setup */

static void reg_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
#define IS(x) (!strcmp(iface, x.name))
    if (IS(wl_compositor_interface))
        compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 6 ? ver : 6);
    else if (IS(wl_shm_interface))
        shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (IS(zwp_text_input_manager_v3_interface))
        ti_manager = wl_registry_bind(reg, name, &zwp_text_input_manager_v3_interface, 1);
    else if (IS(wl_seat_interface) && !g_seat) {
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
        wl_seat_add_listener(g_seat, &seat_listener, NULL);
    } else if (IS(xdg_wm_base_interface)) {
        wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, ver < 2 ? ver : 2);
        xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    } else if (IS(zwlr_layer_shell_v1_interface))
        layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    else if (IS(zxdg_decoration_manager_v1_interface))
        deco_manager = wl_registry_bind(reg, name, &zxdg_decoration_manager_v1_interface, 1);
    else if (IS(wl_data_device_manager_interface))
        data_manager = wl_registry_bind(reg, name, &wl_data_device_manager_interface, ver < 3 ? ver : 3);
    else if (IS(wl_output_interface)) {
        Output *o = calloc(1, sizeof *o);
        o->name = name;
        o->scale = 1;
        o->o = wl_registry_bind(reg, name, &wl_output_interface, ver < 2 ? ver : 2);
        wl_output_add_listener(o->o, &output_listener, o);
        Output **pp = &outputs;
        while (*pp) pp = &(*pp)->next;
        *pp = o;
        if (wl_output_added_hook) wl_output_added_hook(o->o);
    }
    if (global_hook) global_hook(reg, name, iface, ver);
#undef IS
}

static void reg_remove(void *d, struct wl_registry *reg, uint32_t name)
{
    for (Output **pp = &outputs; *pp; pp = &(*pp)->next)
        if ((*pp)->name == name) {
            Output *o = *pp;
            *pp = o->next;
            if (wl_output_removed_hook) wl_output_removed_hook(o->o);
            wl_output_destroy(o->o);
            free(o);
            return;
        }
}
static const struct wl_registry_listener registry_listener = { .global = reg_global, .global_remove = reg_remove };

static bool egl_setup(void)
{
    int gl = rlGetVersion();
    bool es = gl == RL_OPENGL_ES_20 || gl == RL_OPENGL_ES_30;
    egl_dpy = eglGetDisplay((EGLNativeDisplayType)g_display);
    if (egl_dpy == EGL_NO_DISPLAY || !eglInitialize(egl_dpy, NULL, NULL)) {
        fprintf(stderr, "winlose: EGL initialisation failed\n");
        return false;
    }
    if (!eglBindAPI(es ? EGL_OPENGL_ES_API : EGL_OPENGL_API)) return false;
    EGLint renderable = !es ? EGL_OPENGL_BIT : (gl == RL_OPENGL_ES_30 ? 0x40 /* ES3 */ : EGL_OPENGL_ES2_BIT);
    EGLint attribs[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                         EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_RENDERABLE_TYPE, renderable, EGL_NONE };
    EGLint n = 0;
    if (!eglChooseConfig(egl_dpy, attribs, &egl_cfg, 1, &n) || n < 1) {
        fprintf(stderr, "winlose: no suitable EGL config\n");
        return false;
    }
    EGLint es_attr[] = { EGL_CONTEXT_CLIENT_VERSION, gl == RL_OPENGL_ES_30 ? 3 : 2, EGL_NONE };
    EGLint gl_attr[] = { EGL_CONTEXT_MAJOR_VERSION, gl == RL_OPENGL_21 ? 2 : 3,
                         EGL_CONTEXT_MINOR_VERSION, gl == RL_OPENGL_21 ? 1 : 3, EGL_NONE };
    egl_ctx = eglCreateContext(egl_dpy, egl_cfg, EGL_NO_CONTEXT, es ? es_attr : gl_attr);
    if (egl_ctx == EGL_NO_CONTEXT) {
        fprintf(stderr, "winlose: eglCreateContext failed 0x%x\n", eglGetError());
        return false;
    }
    if (!eglMakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, egl_ctx)) {
        fprintf(stderr, "winlose: surfaceless context not supported\n");
        return false;
    }
    rlLoadExtensions((void *)eglGetProcAddress);
    rlglInit(1, 1);
    return true;
}

bool wayland_connect(GlobalHook hook)
{
    global_hook = hook;
    g_display = wl_display_connect(NULL);
    if (!g_display) {
        fprintf(stderr, "winlose: cannot connect to a Wayland compositor (is WAYLAND_DISPLAY set?)\n");
        return false;
    }
    xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct wl_registry *reg = wl_display_get_registry(g_display);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    wl_display_roundtrip(g_display);
    wl_display_roundtrip(g_display);
    if (!compositor || !wm_base) {
        fprintf(stderr, "winlose: compositor is missing core protocols\n");
        return false;
    }
    if (ti_manager && g_seat) {
        text_input = zwp_text_input_manager_v3_get_text_input(ti_manager, g_seat);
        zwp_text_input_v3_add_listener(text_input, &text_input_listener, NULL);
    }
    if (data_manager && g_seat) {
        data_device = wl_data_device_manager_get_data_device(data_manager, g_seat);
        wl_data_device_add_listener(data_device, &dd_listener, NULL);
    }
    if (shm) {
        const char *size = getenv("XCURSOR_SIZE");
        cursor_theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), size ? atoi(size) : 24, shm);
        cursor_surface = wl_compositor_create_surface(compositor);
    }
    return egl_setup();
}

void wayland_disconnect(void)
{
    while (windows) wayland_win_destroy(windows);
    reap_graveyard();
    if (g_display) {
        wl_display_flush(g_display);
        wl_display_disconnect(g_display);
        g_display = NULL;
    }
}


void wayland_win_focus(Win *w) { (void)w; }

Image wayland_capture_window(void *handle)
{
    (void)handle;
    return (Image){0};
}
