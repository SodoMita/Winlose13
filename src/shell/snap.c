// Snap layouts (Super+Z). labwc does the geometry: the shell activates the
// target window and types the matching keybind through a virtual keyboard.
// Zones and keys mirror <regions>/<keybind> in session/labwc/rc.xml.
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

#include "shell.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

typedef struct {
    float x, y, w, h;
    char key; // 'a'..'v'
} Zone;

static const Zone zones[] = {
    { 0, 0, .5f, 1, 'a' },          { .5f, 0, .5f, 1, 'b' },
    { 0, 0, .6667f, 1, 'c' },       { .6667f, 0, .3333f, 1, 'd' },
    { 0, 0, .3333f, 1, 'e' },       { .3333f, 0, .3334f, 1, 'f' },
    { .5f, 0, .5f, .5f, 'g' },      { .5f, .5f, .5f, .5f, 'h' },
    { 0, 0, .5f, .5f, 'i' },        { 0, .5f, .5f, .5f, 'j' },
    { 0, 0, .25f, 1, 'k' },         { .25f, 0, .5f, 1, 'l' },
    { .75f, 0, .25f, 1, 'm' },
    // Stacked zones, for portrait screens.
    { 0, 0, 1, .5f, 'n' },          { 0, .5f, 1, .5f, 'o' },
    { 0, 0, 1, .6667f, 'p' },       { 0, .6667f, 1, .3333f, 'q' },
    { 0, 0, 1, .3333f, 'r' },       { 0, .3333f, 1, .3334f, 's' },
    { 0, 0, 1, .25f, 't' },         { 0, .25f, 1, .5f, 'u' },
    { 0, .75f, 1, .25f, 'v' },
};

#define NLAYOUT 6
static const int layouts[2][NLAYOUT][5] = { // landscape, portrait
    { { 0, 1, -1 }, { 2, 3, -1 }, { 4, 5, 3, -1 }, { 0, 6, 7, -1 }, { 8, 6, 9, 7, -1 }, { 10, 11, 12, -1 } },
    { { 13, 14, -1 }, { 15, 16, -1 }, { 17, 18, 16, -1 }, { 13, 9, 7, -1 }, { 8, 6, 9, 7, -1 }, { 19, 20, 21, -1 } },
};
static int portrait;

static struct zwp_virtual_keyboard_manager_v1 *manager;
static struct zwp_virtual_keyboard_v1 *keyboard;
static uint32_t super_mask, ctrl_mask, alt_mask, shift_mask;
static struct {
    uint32_t evdev;
    xkb_layout_index_t group;
} letters['v' - 'a' + 1]; // where the keymap types each zone letter

static int pending_zone = -1;
static double pending_at;
static int target_uid;

void snap_bind(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    if (!strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) && !manager)
        manager = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
}

static bool find_letters(struct xkb_keymap *map)
{
    for (int i = 0; i <= 'v' - 'a'; i++) {
        bool found = false;
        for (xkb_keycode_t k = xkb_keymap_min_keycode(map); k <= xkb_keymap_max_keycode(map); k++)
            for (xkb_layout_index_t l = 0; l < xkb_keymap_num_layouts_for_key(map, k); l++) {
                const xkb_keysym_t *syms;
                if (xkb_keymap_key_get_syms_by_level(map, k, l, 0, &syms) != 1 || syms[0] != (xkb_keysym_t)(XKB_KEY_a + i))
                    continue;
                if (!found || l < letters[i].group) {
                    letters[i].evdev = k - 8;
                    letters[i].group = l;
                    found = true;
                }
            }
        if (!found) return false;
    }
    return true;
}

// The same layouts as the real keyboard (labwc also builds its keymap from
// XKB_DEFAULT_*), so that other clients do not see the keymap change. Plain
// US when those have no Latin letters.
static struct xkb_keymap *chord_keymap(struct xkb_context *ctx)
{
    struct xkb_keymap *map = xkb_keymap_new_from_names(ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (map && find_letters(map)) return map;
    xkb_keymap_unref(map);
    struct xkb_rule_names us = { .layout = "us", .variant = "", .options = "" };
    map = xkb_keymap_new_from_names(ctx, &us, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (map && find_letters(map)) return map;
    xkb_keymap_unref(map);
    return NULL;
}

static bool ensure_keyboard(void)
{
    if (keyboard) return true;
    if (!manager || !g_seat) return false;
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *map = chord_keymap(ctx);
    if (!map) {
        xkb_context_unref(ctx);
        return false;
    }
    char *text = xkb_keymap_get_as_string(map, XKB_KEYMAP_FORMAT_TEXT_V1);
    const char *mods[] = { XKB_MOD_NAME_LOGO, XKB_MOD_NAME_CTRL, XKB_MOD_NAME_ALT, XKB_MOD_NAME_SHIFT };
    uint32_t *masks[] = { &super_mask, &ctrl_mask, &alt_mask, &shift_mask };
    for (int i = 0; i < 4; i++) {
        xkb_mod_index_t idx = xkb_keymap_mod_get_index(map, mods[i]);
        *masks[i] = idx != XKB_MOD_INVALID ? 1u << idx : 0;
    }
    size_t size = strlen(text) + 1;
    int fd = memfd_create("winlose-keymap", MFD_CLOEXEC);
    bool ok = fd >= 0 && write(fd, text, size) == (ssize_t)size;
    if (ok) {
        keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(manager, g_seat);
        zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)size);
        // A new keyboard starts in the first layout; keep the current one.
        zwp_virtual_keyboard_v1_modifiers(keyboard, 0, 0, 0, (uint32_t)wl_layout_group());
    }
    if (fd >= 0) close(fd);
    free(text);
    xkb_keymap_unref(map);
    xkb_context_unref(ctx);
    return ok;
}

void keys_type(char letter, bool ctrl, bool shift, bool super, bool alt)
{
    if (letter < 'a' || letter > 'v' || !ensure_keyboard()) return;
    uint32_t t = (uint32_t)now_ms();
    uint32_t back = (uint32_t)wl_layout_group();
    uint32_t key = letters[letter - 'a'].evdev;
    uint32_t mods = (ctrl ? ctrl_mask : 0) | (shift ? shift_mask : 0) | (super ? super_mask : 0) | (alt ? alt_mask : 0);
    zwp_virtual_keyboard_v1_modifiers(keyboard, mods, 0, 0, letters[letter - 'a'].group);
    zwp_virtual_keyboard_v1_key(keyboard, t, key, WL_KEYBOARD_KEY_STATE_PRESSED);
    zwp_virtual_keyboard_v1_key(keyboard, t + 1, key, WL_KEYBOARD_KEY_STATE_RELEASED);
    zwp_virtual_keyboard_v1_modifiers(keyboard, 0, 0, 0, back);
}

void snap_apply(int zone, int uid)
{
    Toplevel *t = toplevel_by_uid(uid);
    if (!t || zone < 0 || zone >= (int)(sizeof zones / sizeof *zones)) return;
    if (t->maximized) zwlr_foreign_toplevel_handle_v1_unset_maximized(t->handle);
    toplevel_activate(t);
    ensure_keyboard();
    pending_zone = zone;
    target_uid = uid;
    pending_at = now_s() + 0.15; // let the compositor move focus first
}

bool snap_pending(void) { return pending_zone >= 0; }

void snap_tick(void)
{
    if (pending_zone < 0 || now_s() < pending_at) return;
    if (toplevel_by_uid(target_uid)) keys_type(zones[pending_zone].key, true, false, true, true);
    pending_zone = -1;
}

/* ---------------------------------------------------------------- flyout */

enum { ID_ZONE = 700, ID_MAX };

static int uid;
static int picked = -1; // the layout chosen with its number

static void open_snap(void)
{
    Toplevel *t = toplevel_last_focused();
    uid = t ? t->uid : 0;
    picked = -1;
    ensure_keyboard();
}

// One layout: its zones, placed proportionally inside a box.
static void layout_box(Ui *u, int l, float tw, float th)
{
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(tw), FIXED(th) } }) {
        for (int k = 0; k < 5 && layouts[portrait][l][k] >= 0; k++) {
            const Zone *z = &zones[layouts[portrait][l][k]];
            int arg = l * 8 + k;
            bool hot = ui_hot(u, ID_ZONE, arg) || picked == l;
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(z->w * tw - 4), FIXED(z->h * th - 4) },
                           .floating = { .attachTo = CLAY_ATTACH_TO_PARENT,
                                         .offset = { z->x * tw + 2, z->y * th + 2 } },
                           .custom = lay_decor((Decor){ .radius = 6, .border = 1, .hit = ID_ZONE, .arg = arg,
                                                        .fill = hot ? T.accent : T.card_hover,
                                                        .line = hot ? T.accent : T.stroke_strong }) }) {
                // The number to press: the layout's, then the zone's.
                if (picked < 0 ? k == 0 : picked == l) {
                    char num[4];
                    snprintf(num, sizeof num, "%d", picked < 0 ? l + 1 : k + 1);
                    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, GROW }, .childAlignment = { CENTER_X, CENTER_Y } } }) {
                        lay_text(FW_SEMIBOLD, 13, hot ? T.on_accent : T.text2, num);
                    }
                }
            }
        }
    }
}

static void draw_snap(Win *w, Ui *u, float t)
{
    portrait = w->height > w->width;
    float tw = portrait ? 110 : 150, th = portrait ? 150 : 96, gap = 12;
    float pw = 3 * tw + 2 * gap + 36, ph = 2 * th + gap + 118;
    Toplevel *target = toplevel_by_uid(uid);

    lay_begin(u, (float)w->width, (float)w->height);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) } },
                   .floating = AT(roundf((w->width - pw) / 2), 24 - (1 - t) * 20),
                   .custom = lay_decor(panel_decor(16)) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(48) }, .padding = { 18, 18, 18, 0 }, .childGap = 12 } }) {
            lay_label(FW_SEMIBOLD, 14, T.text, "Snap layouts");
            if (target) {
                float title_w = fminf(gfx_text_w(FW_REGULAR, 12, target->title) + 1, pw - 150);
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(title_w), FIT }, .padding = { 0, 0, 1, 0 } } }) {
                    lay_label(FW_REGULAR, 12, T.text3, target->title);
                }
            }
        }
        if (target) {
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { 18, 18, 0, 0 }, .childGap = (uint16_t)gap } }) {
                for (int row = 0; row < NLAYOUT / 3; row++)
                    CLAY_AUTO_ID({ .layout.childGap = (uint16_t)gap }) {
                        for (int l = row * 3; l < row * 3 + 3; l++) layout_box(u, l, tw, th);
                    }
            }
            lay_space(FIXED(0), FIXED(18));
            CLAY_AUTO_ID({ .layout.padding = { 18, 18, 0, 0 } }) {
                lay_button(pw - 36, 34, ID_MAX, 0, "Maximize", "maximize", false);
            }
        } else {
            lay_space(FIXED(0), FIXED(12));
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(ph - 80) }, .childAlignment.y = CENTER_Y } }) {
                lay_label_center(FW_REGULAR, 13, T.text2, "Open a window first, then press Super+Z.");
            }
        }
    }
    lay_end();
}

static void click_snap(Ui *u, const Hit *h, const Event *e)
{
    if (h->id == ID_ZONE) {
        int l = h->arg / 8, k = h->arg % 8, target = uid;
        popup_close();
        snap_apply(layouts[portrait][l][k], target);
    } else if (h->id == ID_MAX) {
        Toplevel *t = toplevel_by_uid(uid);
        popup_close();
        if (t) {
            toplevel_activate(t);
            zwlr_foreign_toplevel_handle_v1_set_maximized(t->handle);
        }
    }
}

static bool key_snap(const Event *e)
{
    int n = e->sym >= XKB_KEY_1 && e->sym <= XKB_KEY_9 ? (int)(e->sym - XKB_KEY_1)
          : e->sym >= XKB_KEY_KP_1 && e->sym <= XKB_KEY_KP_9 ? (int)(e->sym - XKB_KEY_KP_1) : -1;
    if (n < 0 || !toplevel_by_uid(uid)) return false;
    if (picked < 0) {
        if (n < NLAYOUT) picked = n;
        return true;
    }
    int count = 0;
    while (count < 5 && layouts[portrait][picked][count] >= 0) count++;
    if (n < count) {
        int zone = layouts[portrait][picked][n], target = uid;
        popup_close();
        snap_apply(zone, target);
    }
    return true;
}

const PopupClass snap_popup = {
    .open = open_snap, .draw = draw_snap, .click = click_snap, .key = key_snap, .first_focus = ID_ZONE,
};
