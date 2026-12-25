#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include <locale.h>

#include <X11/Xatom.h>
#define Font X11Font
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xlib-xcb.h>
#include <X11/cursorfont.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/shape.h>
#include <X11/keysym.h>
#include <X11/XKBlib.h>
#include <X11/extensions/XTest.h>
#include <xcb/xcb.h>
#undef Font

#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-x11.h>

#include <GLES2/gl2.h>
#include "raylib.h"
#include "rlgl.h"
#include "wl.h"
#include "backend_internal.h"
#include "csd.h"
#include "gfx.h"
#include "ime.h"
#include "util.h"
#include "config.h"
#include "thumbs.h"

static Display *x11_display;
void *wl_x11_display(void) { return (void *)x11_display; }

static Window root_win;
static int screen_idx;
static Atom A_WM_PROTOCOLS, A_WM_DELETE_WINDOW, A_NET_WM_NAME, A_UTF8_STRING, A_CLIPBOARD, A_TARGETS;
static Atom A_NET_WM_STATE, A_NET_WM_STATE_FULLSCREEN, A_NET_WM_STATE_MAXIMIZED_VERT, A_NET_WM_STATE_MAXIMIZED_HORZ;
static Atom A_NET_WM_STATE_HIDDEN, A_NET_ACTIVE_WINDOW, A_NET_WM_WINDOW_TYPE, A_NET_WM_WINDOW_TYPE_DOCK;
static Atom A_NET_CLIENT_LIST, A_NET_CLIENT_LIST_STACKING;
static Atom A_NET_WM_WINDOW_TYPE_NORMAL, A_NET_WM_WINDOW_TYPE_DIALOG, A_NET_WM_STRUT_PARTIAL, A_NET_WM_STRUT;
static Atom A_NET_WM_DESKTOP, A_NET_WM_MOVERESIZE, A_NET_WM_PID, A_MOTIF_WM_HINTS;
static Atom A_TEXT_PLAIN, A_UTF8_MIME, A_XSEL_DATA;

static Win *windows, *graveyard;
static Win *pointer_focus, *keyboard_focus;
static float ptr_x, ptr_y;
static uint32_t last_serial;
static uint32_t cur_mods;
static bool quit_requested;
static bool super_down, super_used;
static void (*super_tap_cb)(void), (*super_down_cb)(void);
void x11_set_super_tap(void (*fn)(void)) { super_tap_cb = fn; }
void x11_set_super_down(void (*fn)(void)) { super_down_cb = fn; }
void x11_grab_super_keys(void) {
    if (!x11_display) return;
    KeyCode sl = XKeysymToKeycode(x11_display, XK_Super_L);
    KeyCode sr = XKeysymToKeycode(x11_display, XK_Super_R);
    if (sl) XGrabKey(x11_display, sl, AnyModifier, root_win, False, GrabModeAsync, GrabModeAsync);
    if (sr) XGrabKey(x11_display, sr, AnyModifier, root_win, False, GrabModeAsync, GrabModeAsync);
    XFlush(x11_display);
}

static struct xkb_context *xkb_ctx;
static struct xkb_keymap *xkb_map;
static struct xkb_state *xkb_st;
static int32_t xkb_device_id = -1;
static uint32_t kb_group;
static char layout_name[96], layout_code[16];
static int layout_count;

static int repeat_rate = 30, repeat_delay = 450;
static Event repeat_event;
static uint32_t repeat_keycode;
static long long repeat_next;
static Win *repeat_win;

static uint32_t press_time, press_button;
static float press_x, press_y;
static Win *press_win;
static int press_count;

static EGLDisplay egl_dpy;
static EGLContext egl_ctx;
static EGLConfig egl_cfg;

static Cursor cur_default, cur_pointer, cur_text, cur_ew, cur_ns, cur_nwse, cur_nesw, cur_grab, cur_grabbing;
static char cursor_name[64] = "default";
static const char *frame_cursor;

static char *clip_text;
#define MAX_OWN 8
static struct { char *mime, *data; size_t len; } own[MAX_OWN];
static int nown;
static Window clip_win;

typedef struct { int x, y, w, h, hz; bool primary; char name[64]; } OutInfo;
static OutInfo outs[8];
static int nouts;
static int rr_event_base, rr_error_base;

static long long now_ms_x(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static Win *find_win(Window xw)
{
    for (Win *w = windows; w; w = w->next)
        if (w->xwin == xw) return w;
    return NULL;
}

static void emit(Win *w, const Event *e)
{
    if (w && !w->dead && w->event) w->event(w, e);
}

static void pointer_emit(Win *w, const Event *e)
{
    if (!w || w->dead) return;
    Event t = *e;
    if (w->csd) {
        if (!csd_pointer(w, &t)) return;
    } else if (w->margin > 0 && t.type != EV_LEAVE) {
        t.x -= (float)w->margin;
        t.y -= (float)w->margin;
    } else if (w->view_w > 0 && t.type != EV_LEAVE) {
        t.x += (float)w->view_x;
        t.y += (float)w->view_y;
    }
    emit(w, &t);
}

static unsigned mods_from_x(unsigned state)
{
    unsigned m = 0;
    if (state & ControlMask) m |= MOD_CTRL;
    if (state & ShiftMask) m |= MOD_SHIFT;
    if (state & Mod1Mask) m |= MOD_ALT;
    if (state & Mod4Mask) m |= MOD_SUPER;
    return m;
}

static void update_mods(unsigned state)
{
    cur_mods = mods_from_x(state);
}

static void short_name(const char *name, char *out, size_t n)
{
    char path[512], line[512], code[16] = "", ownc[16] = "", found[16] = "";
    const char *root = getenv("XKB_CONFIG_ROOT");
    snprintf(path, sizeof path, "%s/rules/evdev.xml", root ? root : "/usr/share/X11/xkb");
    FILE *f = fopen(path, "r");
    bool variant = false;
    while (f && !found[0] && fgets(line, sizeof line, f)) {
        const char *p;
        if (strstr(line, "<layout>") || strstr(line, "<layout ")) variant = false, code[0] = 0;
        else if (strstr(line, "<variant>") || strstr(line, "<variant ")) variant = true, ownc[0] = 0;
        else if ((p = strstr(line, "<shortDescription>"))) sscanf(p + 18, "%15[^<]", variant ? ownc : code);
        else if ((p = strstr(line, "<description>"))) {
            size_t len = strlen(name);
            if (!strncmp(p + 13, name, len) && !strncmp(p + 13 + len, "</description>", 14))
                str_copy(found, sizeof found, variant && ownc[0] ? ownc : code);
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
    if (!xkb_map || !xkb_st) return;
    int count = (int)xkb_keymap_num_layouts(xkb_map);
    xkb_layout_index_t group = xkb_state_serialize_layout(xkb_st, XKB_STATE_LAYOUT_EFFECTIVE);
    kb_group = group;
    const char *name = xkb_keymap_layout_get_name(xkb_map, group);
    if (!name) name = "";
    if (count == layout_count && !strcmp(name, layout_name)) return;
    layout_count = count;
    str_copy(layout_name, sizeof layout_name, name);
    short_name(name, layout_code, sizeof layout_code);
    if (wl_layout_hook) wl_layout_hook();
}

const char *x11_layout_name(void) { return layout_name; }
const char *x11_layout_code(void) { return layout_code; }
int x11_layout_count(void) { return layout_count; }
int x11_layout_group(void) { return (int)kb_group; }

void x11_layout_next(void)
{
    if (!x11_display || !xkb_map) return;
    int count = (int)xkb_keymap_num_layouts(xkb_map);
    if (count < 2) return;
    XkbStateRec st;
    if (XkbGetState(x11_display, XkbUseCoreKbd, &st) != Success) return;
    unsigned next = (st.group + 1) % (unsigned)count;
    XkbLockGroup(x11_display, XkbUseCoreKbd, next);
    if (xkb_st) {
        xkb_state_update_mask(xkb_st,
                              xkb_state_serialize_mods(xkb_st, XKB_STATE_MODS_DEPRESSED),
                              xkb_state_serialize_mods(xkb_st, XKB_STATE_MODS_LATCHED),
                              xkb_state_serialize_mods(xkb_st, XKB_STATE_MODS_LOCKED),
                              0, 0, next);
        layout_update();
    }
    XFlush(x11_display);
}

void x11_layout_languages(char *out, size_t n)
{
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

static unsigned key_char(xkb_keycode_t key, xkb_layout_index_t layout, xkb_level_index_t level)
{
    const xkb_keysym_t *syms;
    if (!xkb_map) return 0;
    if (xkb_keymap_key_get_syms_by_level(xkb_map, key, layout, level, &syms) < 1) return 0;
    return xkb_keysym_to_utf32(syms[0]);
}

bool x11_relayout(const char *in, int from, int to, char *out, size_t n)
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

static void apply_cursor_to(Win *w)
{
    if (!x11_display || !w || !w->xwin) return;
    const char *name = (pointer_focus == w && frame_cursor) ? frame_cursor : cursor_name;
    Cursor c = cur_default;
    if (!strcmp(name, "pointer") || !strcmp(name, "hand2")) c = cur_pointer;
    else if (!strcmp(name, "text") || !strcmp(name, "xterm")) c = cur_text;
    else if (!strcmp(name, "ew-resize") || !strcmp(name, "col-resize")) c = cur_ew;
    else if (!strcmp(name, "ns-resize") || !strcmp(name, "row-resize")) c = cur_ns;
    else if (!strcmp(name, "nwse-resize")) c = cur_nwse;
    else if (!strcmp(name, "nesw-resize")) c = cur_nesw;
    else if (!strcmp(name, "grabbing")) c = cur_grabbing;
    else if (!strcmp(name, "grab")) c = cur_grab;
    XDefineCursor(x11_display, w->xwin, c);
}

static void apply_cursor_all(void)
{
    for (Win *w = windows; w; w = w->next) apply_cursor_to(w);
}

void x11_set_cursor(const char *name)
{
    if (!name) name = "default";
    if (!strcmp(cursor_name, name)) return;
    str_copy(cursor_name, sizeof cursor_name, name);
    apply_cursor_all();
}

void x11_set_frame_cursor(const char *name)
{
    if (frame_cursor == name) return;
    frame_cursor = name;
    apply_cursor_all();
}
/* ---------------------------------------------------------------- clipboard */

static void forget_own(void)
{
    for (int i = 0; i < nown; i++) free(own[i].mime), free(own[i].data);
    nown = 0;
}

void x11_copy_data(const WlData *data, int n)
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
    if (x11_display && clip_win) {
        XSetSelectionOwner(x11_display, A_CLIPBOARD, clip_win, CurrentTime);
        XFlush(x11_display);
    }
}

void x11_copy(const char *text)
{
    char *t = strdup(text);
    if (!t) return;
    size_t l = strlen(t);
    WlData d[] = { { "text/plain;charset=utf-8", t, l }, { "text/plain", t, l }, { "UTF8_STRING", t, l } };
    x11_copy_data(d, 3);
    free(t);
}

void x11_copy_clear(void)
{
    forget_own();
    free(clip_text);
    clip_text = NULL;
    if (x11_display) {
        XSetSelectionOwner(x11_display, A_CLIPBOARD, None, CurrentTime);
        XFlush(x11_display);
    }
}

static int own_data(const char *mime, const char **data, size_t *len)
{
    int r = wl_paste_hook ? wl_paste_hook(mime, data, len) : -1;
    if (r >= 0) return r;
    if (x11_display && clip_win && XGetSelectionOwner(x11_display, A_CLIPBOARD) == clip_win) {
        for (int i = 0; i < nown; i++)
            if (!strcmp(own[i].mime, mime)) { *data = own[i].data; *len = own[i].len; return 1; }
        return 0;
    }
    return -1;
}

bool x11_clipboard_empty(void)
{
    const char *d; size_t n;
    int r = own_data("", &d, &n);
    if (r >= 0) return r == 0 && nown == 0;
    return !x11_display || XGetSelectionOwner(x11_display, A_CLIPBOARD) == None;
}

static Atom atom_for_mime(const char *mime)
{
    if (!strcmp(mime, "text/plain;charset=utf-8")) return A_UTF8_MIME;
    if (!strcmp(mime, "text/plain")) return A_TEXT_PLAIN;
    if (!strcmp(mime, "UTF8_STRING")) return A_UTF8_STRING;
    if (!strcmp(mime, "image/png")) return XInternAtom(x11_display, "image/png", False);
    return XInternAtom(x11_display, mime, False);
}

bool x11_paste_offers(const char *mime)
{
    const char *d; size_t n;
    int r = own_data(mime, &d, &n);
    if (r >= 0) return r != 0;
    if (!x11_display) return false;
    Window owner = XGetSelectionOwner(x11_display, A_CLIPBOARD);
    if (owner == None) return false;
    // Best effort: ask for TARGETS and check. Simple synchronous probe.
    Atom target = atom_for_mime(mime);
    XConvertSelection(x11_display, A_CLIPBOARD, A_TARGETS, A_XSEL_DATA, clip_win, CurrentTime);
    XFlush(x11_display);
    XEvent ev;
    double deadline = now_s() + 0.2;
    while (now_s() < deadline) {
        while (XCheckTypedWindowEvent(x11_display, clip_win, SelectionNotify, &ev)) {
            if (ev.xselection.property == None) return false;
            Atom type; int fmt; unsigned long count, rem; unsigned char *data = NULL;
            if (XGetWindowProperty(x11_display, clip_win, A_XSEL_DATA, 0, 4096, True, XA_ATOM,
                                   &type, &fmt, &count, &rem, &data) == Success && data) {
                Atom *atoms = (Atom *)data;
                bool has = false;
                for (unsigned long i = 0; i < count; i++)
                    if (atoms[i] == target || (target == A_UTF8_MIME && atoms[i] == A_UTF8_STRING)) has = true;
                XFree(data);
                if (has) return true;
            }
            // TARGETS didn't list it explicitly; try a direct conversion as fallback
            return false;
        }
        struct pollfd p = { .fd = ConnectionNumber(x11_display), .events = POLLIN };
        poll(&p, 1, 20);
    }
    (void)target;
    return false;
}

char *x11_paste_data(const char *mime, size_t *len)
{
    const char *d; size_t n = 0;
    int r = own_data(mime, &d, &n);
    if (r >= 0) {
        char *copy = r ? malloc(n + 1) : NULL;
        if (copy) memcpy(copy, d, n), copy[n] = 0;
        if (copy && len) *len = n;
        return copy;
    }
    if (!x11_display) return NULL;
    Window owner = XGetSelectionOwner(x11_display, A_CLIPBOARD);
    if (owner == None) return NULL;
    Atom target = atom_for_mime(mime);
    XConvertSelection(x11_display, A_CLIPBOARD, target, A_XSEL_DATA, clip_win, CurrentTime);
    XFlush(x11_display);
    XEvent ev;
    double deadline = now_s() + 1.0;
    while (now_s() < deadline) {
        while (XCheckTypedWindowEvent(x11_display, clip_win, SelectionNotify, &ev)) {
            if (ev.xselection.property == None) return NULL;
            Atom type; int fmt; unsigned long count, rem; unsigned char *data = NULL;
            if (XGetWindowProperty(x11_display, clip_win, A_XSEL_DATA, 0, (1 << 20), True, AnyPropertyType,
                                   &type, &fmt, &count, &rem, &data) == Success && data) {
                size_t bytes = count * (fmt == 32 ? 4 : fmt == 16 ? 2 : 1);
                char *out = malloc(bytes + 1);
                if (out) { memcpy(out, data, bytes); out[bytes] = 0; if (len) *len = bytes; }
                XFree(data);
                return out;
            }
            return NULL;
        }
        struct pollfd p = { .fd = ConnectionNumber(x11_display), .events = POLLIN };
        poll(&p, 1, 20);
    }
    return NULL;
}

char *x11_paste(void)
{
    static const char *types[] = { "text/plain;charset=utf-8", "UTF8_STRING", "text/plain" };
    for (int i = 0; i < 3; i++) {
        char *t = x11_paste_data(types[i], NULL);
        if (t) return t;
    }
    return clip_text ? strdup(clip_text) : NULL;
}
/* ---------------------------------------------------------------- outputs */

static void refresh_outputs(void)
{
    nouts = 0;
    int sw = DisplayWidth(x11_display, screen_idx);
    int sh = DisplayHeight(x11_display, screen_idx);
    int hz = 60;
    Window root = RootWindow(x11_display, screen_idx);
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(x11_display, root);
    RROutput primary = res ? XRRGetOutputPrimary(x11_display, root) : None;
    bool have_primary = false;
    if (res) {
        for (int i = 0; i < res->noutput && nouts < 8; i++) {
            XRROutputInfo *oi = XRRGetOutputInfo(x11_display, res, res->outputs[i]);
            if (!oi) continue;
            if (oi->connection == RR_Connected && oi->crtc) {
                XRRCrtcInfo *ci = XRRGetCrtcInfo(x11_display, res, oi->crtc);
                if (ci) {
                    outs[nouts].x = ci->x;
                    outs[nouts].y = ci->y;
                    outs[nouts].w = ci->width;
                    outs[nouts].h = ci->height;
                    outs[nouts].hz = 60;
                    for (int m = 0; m < res->nmode; m++) {
                        if (res->modes[m].id == ci->mode && res->modes[m].hTotal && res->modes[m].vTotal) {
                            outs[nouts].hz = (int)(res->modes[m].dotClock /
                                (double)res->modes[m].hTotal / res->modes[m].vTotal + 0.5);
                            break;
                        }
                    }
                    str_copy(outs[nouts].name, sizeof outs[nouts].name, oi->name ? oi->name : "X11");
                    outs[nouts].primary = res->outputs[i] == primary;
                    if (outs[nouts].primary) have_primary = true;
                    nouts++;
                    XRRFreeCrtcInfo(ci);
                }
            }
            XRRFreeOutputInfo(oi);
        }
        XRRFreeScreenResources(res);
    }
    if (nouts == 0) {
        outs[0].x = 0; outs[0].y = 0;
        outs[0].w = sw; outs[0].h = sh; outs[0].hz = hz; str_copy(outs[0].name, sizeof outs[0].name, "X11");
        outs[0].primary = true;
        nouts = 1;
    } else if (!have_primary) {
        outs[0].primary = true;
    }
}

// RandR hotplug/mode change: rebuild every output-backed shell surface so
// positions, sizes and primary output follow the new layout.
static void x11_outputs_reload(void)
{
    for (int i = 0; i < nouts; i++)
        if (wl_output_removed_hook) wl_output_removed_hook((struct wl_output *)&outs[i]);
    refresh_outputs();
    for (int i = 0; i < nouts; i++)
        if (wl_output_added_hook) wl_output_added_hook((struct wl_output *)&outs[i]);
    if (wl_output_changed_hook) wl_output_changed_hook();
}

int x11_outputs(struct wl_output **out, int max)
{
    int n = nouts < max ? nouts : max;
    for (int i = 0; i < n; i++) out[i] = (struct wl_output *)&outs[i];
    return n;
}

const char *x11_output_describe(int index, int *w, int *h, int *hz, int *scale)
{
    if (index < 0 || index >= nouts) return NULL;
    *w = outs[index].w; *h = outs[index].h; *hz = outs[index].hz; *scale = 1;
    return outs[index].name;
}

int x11_output_list(WlOutputInfo *out, int max)
{
    int n = nouts < max ? nouts : max;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof out[i]);
        out[i].handle = (struct wl_output *)&outs[i];
        out[i].x = outs[i].x; out[i].y = outs[i].y;
        out[i].width = outs[i].w; out[i].height = outs[i].h;
        out[i].scale = 1; out[i].refresh = outs[i].hz;
        out[i].primary = outs[i].primary;
        str_copy(out[i].name, sizeof out[i].name, outs[i].name);
    }
    return n;
}

bool x11_output_info(struct wl_output *handle, WlOutputInfo *out)
{
    for (int i = 0; i < nouts; i++)
        if ((struct wl_output *)&outs[i] == handle) {
            memset(out, 0, sizeof *out);
            out->handle = handle;
            out->x = outs[i].x; out->y = outs[i].y;
            out->width = outs[i].w; out->height = outs[i].h;
            out->scale = 1; out->refresh = outs[i].hz;
            out->primary = outs[i].primary;
            str_copy(out->name, sizeof out->name, outs[i].name);
            return true;
        }
    return false;
}

/* ---------------------------------------------------------------- windows */

static void set_wm_name(Window xw, const char *title)
{
    if (!x11_display) return;
    XTextProperty prop;
    char *t = (char *)title;
    if (Xutf8TextListToTextProperty(x11_display, &t, 1, XUTF8StringStyle, &prop) == Success) {
        XSetWMName(x11_display, xw, &prop);
        XSetTextProperty(x11_display, xw, &prop, A_NET_WM_NAME);
        XFree(prop.value);
    }
    XStoreName(x11_display, xw, title);
}

static void set_pid_prop(Window xw)
{
    long pid = getpid();
    XChangeProperty(x11_display, xw, A_NET_WM_PID, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&pid, 1);
}

static void set_window_type(Window xw, Atom type)
{
    XChangeProperty(x11_display, xw, A_NET_WM_WINDOW_TYPE, XA_ATOM, 32, PropModeReplace, (unsigned char *)&type, 1);
}

static void apply_layer_hints(Win *w, const LayerDesc *d)
{
    // Use the layer's output when given, else the primary output.
    int ox = 0, oy = 0, ow = DisplayWidth(x11_display, screen_idx), oh = DisplayHeight(x11_display, screen_idx);
    if (d->output) {
        for (int i = 0; i < nouts; i++)
            if ((struct wl_output *)&outs[i] == d->output) {
                ox = outs[i].x; oy = outs[i].y; ow = outs[i].w; oh = outs[i].h;
                break;
            }
    } else if (nouts > 0) {
        ox = outs[0].x; oy = outs[0].y; ow = outs[0].w; oh = outs[0].h;
    }
    // Match layer-shell: non-exclusive surfaces sit inside the usable area left
    // by other surfaces' exclusive zones. The taskbar reserves the bottom edge.
    if (d->layer != ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND && d->exclusive_zone <= 0)
        oh -= cfg.floating_taskbar ? 62 : 48;
    // Layer-shell anchor values: TOP=1, BOTTOM=2, LEFT=4, RIGHT=8.
    uint32_t a = d->anchor;
    bool top = a & ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
    bool bottom = a & ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    bool left = a & ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    bool right = a & ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    int x = ox, y = oy, width = d->width, height = d->height;
    if (left && right) { x = ox + d->margin_left; width = ow - d->margin_left - d->margin_right; }
    else if (left) { x = ox + d->margin_left; if (width <= 0) width = ow - d->margin_left - d->margin_right; }
    else if (right) { x = ox + ow - width - d->margin_right; }
    else if (width <= 0) width = ow;
    if (top && bottom) { y = oy + d->margin_top; height = oh - d->margin_top - d->margin_bottom; }
    else if (top) { y = oy + d->margin_top; if (height <= 0) height = oh - d->margin_top - d->margin_bottom; }
    else if (bottom) { y = oy + oh - height - d->margin_bottom; }
    else if (height <= 0) height = oh;
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    w->width = width; w->height = height;
    XMoveResizeWindow(x11_display, w->xwin, x, y, (unsigned)width, (unsigned)height);

    // Desktop background vs panel/dock.
    bool desktop = d->layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
    bool panel = !desktop && d->exclusive_zone > 0;
    if (desktop) set_window_type(w->xwin, XInternAtom(x11_display, "_NET_WM_WINDOW_TYPE_DESKTOP", False));
    else if (panel) set_window_type(w->xwin, A_NET_WM_WINDOW_TYPE_DOCK);
    // Keep layer surfaces out of taskbars/pagers and unmanaged by ordinary
    // window placement where the WM understands EWMH state hints.
    Atom st = XInternAtom(x11_display, "_NET_WM_STATE", False);
    Atom skip_taskbar = XInternAtom(x11_display, "_NET_WM_STATE_SKIP_TASKBAR", False);
    Atom skip_pager = XInternAtom(x11_display, "_NET_WM_STATE_SKIP_PAGER", False);
    Atom states[2] = { skip_taskbar, skip_pager };
    XChangeProperty(x11_display, w->xwin, st, XA_ATOM, 32, PropModeReplace, (unsigned char *)states, 2);
    // _NET_WM_STRUT_PARTIAL: left,right,top,bottom, left_start_y,left_end_y, ...
    // Reserve only the exclusive zone (the visible bar), not the whole window
    // surface (which may be taller to host tooltips). Clamp to the root window
    // so a stale/mismatched output geometry can't produce negative CARDINALs.
    long strut[12] = {0};
    if (panel) {
        int sw = DisplayWidth(x11_display, screen_idx);
        int sh = DisplayHeight(x11_display, screen_idx);
        int zone = d->exclusive_zone;
        if (zone < 0) zone = 0;
        if (zone > (top || bottom ? height : width)) zone = (top || bottom ? height : width);
        if (top && !bottom) {
            long thick = (long)(y + zone);
            if (thick > sh) thick = sh;
            if (thick > 0 && width > 0) { strut[2] = thick; strut[8] = x; strut[9] = x + width - 1; }
        } else if (bottom && !top) {
            long thick = (long)sh - (y + height - zone);
            if (thick > sh) thick = sh;
            if (thick > 0 && width > 0) { strut[3] = thick; strut[10] = x; strut[11] = x + width - 1; }
        } else if (left && !right) {
            long thick = (long)(x + zone);
            if (thick > sw) thick = sw;
            if (thick > 0 && height > 0) { strut[0] = thick; strut[4] = y; strut[5] = y + height - 1; }
        } else if (right && !left) {
            long thick = (long)sw - (x + width - zone);
            if (thick > sw) thick = sw;
            if (thick > 0 && height > 0) { strut[1] = thick; strut[6] = y; strut[7] = y + height - 1; }
        }
    }
    XChangeProperty(x11_display, w->xwin, A_NET_WM_STRUT_PARTIAL, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)strut, 12);
    long strut4[4] = { strut[0], strut[1], strut[2], strut[3] };
    XChangeProperty(x11_display, w->xwin, A_NET_WM_STRUT, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)strut4, 4);
    // No decorations.
    struct { unsigned long flags, functions, decorations, input_mode, status; } hints = { 2, 0, 0, 0, 0 };
    XChangeProperty(x11_display, w->xwin, A_MOTIF_WM_HINTS, A_MOTIF_WM_HINTS, 32, PropModeReplace, (unsigned char *)&hints, 5);
}

static Win *win_new_common(void)
{
    Win *w = calloc(1, sizeof *w);
    w->scale = 1;
    w->next = windows;
    windows = w;
    return w;
}

// On X11 there is no compositor blending alpha into what is behind the
// window. Layer surfaces and popup windows are full-screen RGBA canvases with
// mostly transparent pixels; without shaping, those pixels become opaque
// black. Convert the alpha channel into an X Shape bounding region.
static void shape_by_alpha(Win *w, int bw, int bh)
{
    if (!w->alpha_shape || bw <= 0 || bh <= 0) return;
    static uint32_t last_serial_shape; (void)last_serial_shape;
    if (w->shaped_w == bw && w->shaped_h == bh && w->shape_age > 20) return;
    w->shaped_w = bw; w->shaped_h = bh; w->shape_age++;
    // raylib's rlReadScreenPixels forces alpha to 255; read the framebuffer
    // directly so the alpha channel survives (rows are bottom-up in GL).
    unsigned char *px = malloc((size_t)bw * bh * 4);
    if (!px) return;
    rlDrawRenderBatchActive();
    glReadPixels(0, 0, bw, bh, GL_RGBA, GL_UNSIGNED_BYTE, px);
    enum { ALPHA_CUTOFF = 24 };
    struct Rect { short x, y; unsigned short w, h; } *rects = NULL;
    size_t nrects = 0, cap = 0;
    struct Run { int x0, x1, idx; } *prev = malloc(sizeof *prev * (bw / 2 + 2));
    struct Run *cur = malloc(sizeof *cur * (bw / 2 + 2));
    int nprev = 0;
    if (prev && cur) {
        for (int y = 0; y < bh; y++) {
            const unsigned char *row = px + (size_t)(bh - 1 - y) * bw * 4;
            int ncur = 0;
            for (int x = 0; x < bw;) {
                while (x < bw && row[x * 4 + 3] < ALPHA_CUTOFF) x++;
                if (x >= bw) break;
                int x0 = x;
                while (x < bw && row[x * 4 + 3] >= ALPHA_CUTOFF) x++;
                int x1 = x;
                int idx = -1;
                for (int i = 0; i < nprev; i++)
                    if (prev[i].x0 == x0 && prev[i].x1 == x1) { idx = prev[i].idx; break; }
                if (idx >= 0) {
                    rects[idx].h++;
                } else {
                    if (nrects == cap) {
                        cap = cap ? cap * 2 : 256;
                        struct Rect *nr = realloc(rects, cap * sizeof *nr);
                        if (!nr) { idx = -1; break; }
                        rects = nr;
                    }
                    idx = (int)nrects++;
                    rects[idx].x = (short)x0; rects[idx].y = (short)y;
                    rects[idx].w = (unsigned short)(x1 - x0); rects[idx].h = 1;
                }
                cur[ncur++] = (struct Run){ x0, x1, idx };
            }
            struct Run *tmp = prev; prev = cur; cur = tmp;
            nprev = ncur;
        }
    }
    free(prev); free(cur);
    if (nrects == 0) {
        // Nothing visible (e.g. a fully transparent frame during a fade):
        // clip the window out entirely.
        XRectangle empty = {0, 0, 0, 0};
        XShapeCombineRectangles(x11_display, w->xwin, ShapeBounding, 0, 0, &empty, 1, ShapeSet, Unsorted);
    } else {
        XRectangle *xr = malloc(nrects * sizeof *xr);
        if (xr) {
            for (size_t i = 0; i < nrects; i++)
                xr[i] = (XRectangle){ rects[i].x, rects[i].y, rects[i].w, rects[i].h };
            // XRectangle has 16-bit x/y; regions beyond 32767 are desktop sized here.
            XShapeCombineRectangles(x11_display, w->xwin, ShapeBounding, 0, 0, xr, (int)nrects,
                                    ShapeSet, Unsorted);
            free(xr);
        }
    }
    free(rects);
    free(px);
    XFlush(x11_display);
}

static void setup_egl_for_window(Win *w)
{
    if (!w || !w->xwin) return;
    w->egl_surface = eglCreateWindowSurface(egl_dpy, egl_cfg, (EGLNativeWindowType)w->xwin, NULL);
    if (w->egl_surface == EGL_NO_SURFACE) {
        fprintf(stderr, "winlose: eglCreateWindowSurface failed 0x%x\n", eglGetError());
    }
}

// Create an X window. RGBA windows (layer overlays and popups) use the 32-bit
// visual matching the EGL config, so alpha survives in the framebuffer and can
// be turned into an X Shape region (there is no compositor to blend it).
static Window x11_create_window(Win *w, int x, int y, int width, int height, unsigned long event_mask,
                                bool override_redirect, bool want_alpha)
{
    XSetWindowAttributes attrs = {0};
    attrs.event_mask = event_mask;
    unsigned long mask = CWEventMask;
    if (override_redirect) {
        attrs.override_redirect = True;
        mask |= CWOverrideRedirect;
    }
    Visual *visual = CopyFromParent;
    int depth = CopyFromParent;
    // Alpha-shaping windows use the EGL config's 32-bit visual, which makes
    // the GL framebuffer retain alpha. Ordinary windows keep the default
    // visual so their colours render exactly as before.
    if (egl_dpy && egl_cfg) {
        EGLint vid = 0;
        if (eglGetConfigAttrib(egl_dpy, egl_cfg, EGL_NATIVE_VISUAL_ID, &vid) && vid) {
            XVisualInfo tmpl = { .visualid = (VisualID)vid };
            int nvi = 0;
            XVisualInfo *vi = XGetVisualInfo(x11_display, VisualIDMask, &tmpl, &nvi);
            if (vi && nvi > 0) {
                visual = vi->visual;
                depth = vi->depth;
                w->xcolormap = XCreateColormap(x11_display, root_win, visual, AllocNone);
                attrs.colormap = w->xcolormap;
                attrs.border_pixel = 0;
                mask |= CWColormap | CWBorderPixel;
                XFree(vi);
            }
        }
    }
    if (want_alpha) w->alpha_shape = true;
    Window win = XCreateWindow(x11_display, root_win, x, y, (unsigned)width, (unsigned)height, 0,
                               depth, InputOutput, visual, mask, &attrs);
    if (want_alpha) {
        // Stay invisible until the first frame has been shaped from its alpha;
        // otherwise an un-shaped full-screen RGBA window flashes black.
        XRectangle empty = {0, 0, 0, 0};
        XShapeCombineRectangles(x11_display, win, ShapeBounding, 0, 0, &empty, 1, ShapeSet, Unsorted);
    }
    return win;
}

Win *x11_win_layer(const LayerDesc *d)
{
    Win *w = win_new_common();
    int sw = DisplayWidth(x11_display, screen_idx);
    int sh = DisplayHeight(x11_display, screen_idx);
    int width = d->width > 0 ? d->width : sw;
    int height = d->height > 0 ? d->height : sh;
    unsigned long events = ExposureMask | StructureNotifyMask | ButtonPressMask | ButtonReleaseMask |
                           PointerMotionMask | EnterWindowMask | LeaveWindowMask | KeyPressMask | KeyReleaseMask |
                           FocusChangeMask | PropertyChangeMask;
    bool alpha = d->layer != ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
    w->output = d->output;
    w->xwin = x11_create_window(w, 0, 0, width, height, events, true, alpha);
    if (d->ns && (!strcmp(d->ns, "winlose-taskbar") || !strcmp(d->ns, "winlose-toasts") || !strcmp(d->ns, "winlose-preview")))
        w->shape_dynamic = true;
    set_pid_prop(w->xwin);
    set_wm_name(w->xwin, d->ns ? d->ns : "winlose-layer");
    Atom protocols[] = { A_WM_DELETE_WINDOW };
    XSetWMProtocols(x11_display, w->xwin, protocols, 1);
    apply_layer_hints(w, d);
    fprintf(stderr, "winlose: layer ns=%s out=%p size=%dx%d nouts=%d\n", d->ns ? d->ns : "?", (void*)d->output, w->width, w->height, nouts);
    XMapWindow(x11_display, w->xwin);
    if (d->layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND) XLowerWindow(x11_display, w->xwin);
    else XRaiseWindow(x11_display, w->xwin);
    if (d->ns && !strcmp(d->ns, "winlose-popups")) {
        XSetInputFocus(x11_display, w->xwin, RevertToPointerRoot, CurrentTime);
        keyboard_focus = w;
    }
    setup_egl_for_window(w);
    w->configured = true;
    w->dirty = true;
    w->shape_age = 0;
    Event e = { .type = EV_CONFIGURE };
    emit(w, &e);
    return w;
}

Win *x11_win_popup(Win *parent, int x, int y, int aw, int ah, int width, int height, int margin)
{
    (void)aw; (void)ah;
    Win *w = win_new_common();
    w->scale = parent ? parent->scale : 1;
    w->width = width; w->height = height; w->margin = margin;
    w->xparent = parent ? parent->xwin : 0;
    int px = 0, py = 0;
    Window child;
    if (parent) XTranslateCoordinates(x11_display, parent->xwin, root_win, 0, 0, &px, &py, &child);
    // Position below the anchor rect (like bottom gravity) with margin room.
    int sx = px + x - margin;
    int sy = py + y + ah - margin;
    int sw = width + margin * 2;
    int sh = height + margin * 2;
    unsigned long events = ExposureMask | StructureNotifyMask | ButtonPressMask | ButtonReleaseMask |
                           PointerMotionMask | EnterWindowMask | LeaveWindowMask | KeyPressMask | KeyReleaseMask |
                           FocusChangeMask;
    w->xwin = x11_create_window(w, sx, sy, sw, sh, events, true, true);
    set_window_type(w->xwin, A_NET_WM_WINDOW_TYPE_DIALOG);
    set_wm_name(w->xwin, "popup");
    XMapRaised(x11_display, w->xwin);
    XSetInputFocus(x11_display, w->xwin, RevertToPointerRoot, CurrentTime);
    setup_egl_for_window(w);
    w->configured = true;
    w->dirty = true;
    w->shape_age = 0;
    Event e = { .type = EV_CONFIGURE };
    emit(w, &e);
    return w;
}

Win *x11_win_toplevel(const char *app_id, const char *title, int width, int height, const char *icon)
{
    (void)icon;
    Win *w = win_new_common();
    w->req_width = width; w->req_height = height;
    w->width = width; w->height = height;
    str_copy(w->app_id, sizeof w->app_id, app_id ? app_id : "");
    str_copy(w->title, sizeof w->title, title ? title : (app_id ? app_id : ""));
    unsigned long events = ExposureMask | StructureNotifyMask | ButtonPressMask | ButtonReleaseMask |
                           PointerMotionMask | EnterWindowMask | LeaveWindowMask | KeyPressMask | KeyReleaseMask |
                           FocusChangeMask | PropertyChangeMask;
    w->xwin = x11_create_window(w, 0, 0, width, height, events, false, false);
    set_pid_prop(w->xwin);
    set_window_type(w->xwin, A_NET_WM_WINDOW_TYPE_NORMAL);
    set_wm_name(w->xwin, title ? title : app_id);
    Atom protocols[] = { A_WM_DELETE_WINDOW };
    XSetWMProtocols(x11_display, w->xwin, protocols, 1);
    // WM_CLASS
    XClassHint ch = { .res_name = (char *)app_id, .res_class = (char *)app_id };
    XSetClassHint(x11_display, w->xwin, &ch);
    // Normal hints / size hints. No CSD on X11: the window manager decorates
    // the window and the app renders only its client area.
    XSizeHints sh = {0};
    sh.flags = PMinSize;
    sh.min_width = 320; sh.min_height = 240;
    XSetWMNormalHints(x11_display, w->xwin, &sh);
    setup_egl_for_window(w);
    XMapWindow(x11_display, w->xwin);
    w->configured = true;
    w->dirty = true;
    Event e = { .type = EV_CONFIGURE };
    emit(w, &e);
    return w;
}

void x11_win_set_title(Win *w, const char *title)
{
    if (!w || !x11_display) return;
    str_copy(w->title, sizeof w->title, title ? title : "");
    set_wm_name(w->xwin, title);
    csd_set_title(w, title);
}

static void send_netwm_state(Win *w, int action, Atom first, Atom second)
{
    XEvent ev = {0};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = w->xwin;
    ev.xclient.message_type = A_NET_WM_STATE;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = action; // 0 remove,1 add,2 toggle
    ev.xclient.data.l[1] = (long)first;
    ev.xclient.data.l[2] = (long)second;
    ev.xclient.data.l[3] = 1; // normal source
    XSendEvent(x11_display, root_win, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
}

Image x11_capture_window(void *handle)
{
    Image img = (Image){0};
    if (!x11_display || !handle) return img;
    Window win = (Window)(uintptr_t)handle;
    XWindowAttributes a;
    if (!XGetWindowAttributes(x11_display, win, &a) || a.map_state != IsViewable || a.width <= 0 || a.height <= 0)
        return img;

    XImage *xi = XGetImage(x11_display, win, 0, 0, (unsigned)a.width, (unsigned)a.height, AllPlanes, ZPixmap);
    if (!xi) return img;

    img.data = malloc((size_t)a.width * a.height * 4);
    if (!img.data) { XDestroyImage(xi); return (Image){0}; }
    img.width = a.width;
    img.height = a.height;
    img.mipmaps = 1;
    img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;

    unsigned long rmask = xi->red_mask, gmask = xi->green_mask, bmask = xi->blue_mask;
    int rshift = 0, gshift = 0, bshift = 0, rbits = 0, gbits = 0, bbits = 0;
    for (unsigned long m = rmask; m && !(m & 1); m >>= 1) rshift++;
    for (unsigned long m = gmask; m && !(m & 1); m >>= 1) gshift++;
    for (unsigned long m = bmask; m && !(m & 1); m >>= 1) bshift++;
    for (unsigned long m = rmask >> rshift; m; m >>= 1) rbits++;
    for (unsigned long m = gmask >> gshift; m; m >>= 1) gbits++;
    for (unsigned long m = bmask >> bshift; m; m >>= 1) bbits++;

    unsigned char *p = img.data;
    for (int y = 0; y < a.height; y++) {
        for (int x = 0; x < a.width; x++) {
            unsigned long px = XGetPixel(xi, x, y);
            unsigned long rv = rmask ? (px & rmask) >> rshift : 0;
            unsigned long gv = gmask ? (px & gmask) >> gshift : 0;
            unsigned long bv = bmask ? (px & bmask) >> bshift : 0;
            *p++ = (unsigned char)(rbits ? (rv * 255 / ((1UL << rbits) - 1)) : 0);
            *p++ = (unsigned char)(gbits ? (gv * 255 / ((1UL << gbits) - 1)) : 0);
            *p++ = (unsigned char)(bbits ? (bv * 255 / ((1UL << bbits) - 1)) : 0);
            *p++ = 255;
        }
    }
    XDestroyImage(xi);
    return img;
}

void x11_win_set_fullscreen(Win *w, bool on)
{
    if (!w || !x11_display) return;
    send_netwm_state(w, on ? 1 : 0, A_NET_WM_STATE_FULLSCREEN, 0);
    w->fullscreen = on;
    w->dirty = true;
}

void x11_win_set_maximized(Win *w, bool on)
{
    if (!w || !x11_display) return;
    send_netwm_state(w, on ? 1 : 0, A_NET_WM_STATE_MAXIMIZED_VERT, A_NET_WM_STATE_MAXIMIZED_HORZ);
    w->maximized = on;
    w->dirty = true;
}

void x11_win_minimize(Win *w)
{
    if (!w || !x11_display) return;
    XIconifyWindow(x11_display, w->xwin, screen_idx);
}

void x11_win_resize_layer(Win *w, int width, int height)
{
    if (!w || !x11_display) return;
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    w->width = width; w->height = height;
    XResizeWindow(x11_display, w->xwin, (unsigned)width, (unsigned)height);
    w->dirty = true;
}

void x11_win_set_bounds(Win *w, int x, int y, int width, int height)
{
    if (!w || !x11_display) return;
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    int ox = 0, oy = 0;
    if (w->output) {
        for (int i = 0; i < nouts; i++)
            if ((struct wl_output *)&outs[i] == w->output) { ox = outs[i].x; oy = outs[i].y; break; }
    } else if (nouts > 0) {
        ox = outs[0].x; oy = outs[0].y;
    }
    w->width = width; w->height = height;
    XMoveResizeWindow(x11_display, w->xwin, ox + x, oy + y, (unsigned)width, (unsigned)height);
    XRaiseWindow(x11_display, w->xwin);
    w->dirty = true;
    w->shape_age = 0;
}

void x11_win_interactive_move(Win *w)
{
    if (!w || !x11_display) return;
    // Release pointer grab and ask WM to move.
    XUngrabPointer(x11_display, CurrentTime);
    XEvent ev = {0};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = w->xwin;
    ev.xclient.message_type = A_NET_WM_MOVERESIZE;
    ev.xclient.format = 32;
    Window child; int rx, ry, wx, wy; unsigned mask;
    Window root_ret;
    XQueryPointer(x11_display, root_win, &root_ret, &child, &rx, &ry, &wx, &wy, &mask);
    ev.xclient.data.l[0] = rx;
    ev.xclient.data.l[1] = ry;
    ev.xclient.data.l[2] = 8; // _NET_WM_MOVERESIZE_MOVE
    ev.xclient.data.l[3] = 1;
    ev.xclient.data.l[4] = 1;
    XSendEvent(x11_display, root_win, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(x11_display);
}

void x11_win_interactive_resize(Win *w, unsigned edges)
{
    if (!w || !x11_display) return;
    XUngrabPointer(x11_display, CurrentTime);
    // Map CSD edges (bitmask: 1=top,2=bottom,4=left,8=right) to _NET_WM_MOVERESIZE direction
    int dir = 0; // size_topleft
    bool top = edges & 1, bottom = edges & 2, left = edges & 4, right = edges & 8;
    if (top && left) dir = 0;
    else if (top && right) dir = 2;
    else if (bottom && right) dir = 4;
    else if (bottom && left) dir = 6;
    else if (top) dir = 1;
    else if (bottom) dir = 5;
    else if (left) dir = 7;
    else if (right) dir = 3;
    Window child; int rx, ry, wx, wy; unsigned mask; Window root_ret;
    XQueryPointer(x11_display, root_win, &root_ret, &child, &rx, &ry, &wx, &wy, &mask);
    XEvent ev = {0};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = w->xwin;
    ev.xclient.message_type = A_NET_WM_MOVERESIZE;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = rx; ev.xclient.data.l[1] = ry; ev.xclient.data.l[2] = dir; ev.xclient.data.l[3] = 1; ev.xclient.data.l[4] = 1;
    XSendEvent(x11_display, root_win, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(x11_display);
}

void x11_win_window_menu(Win *w, int x, int y)
{
    // No standard X11 window menu protocol; show nothing. (CSD handles its own menu on Wayland in this app?)
    // The app's CSD calls this for system menu; on X11 many WMs don't support _GTK_SHOW_WINDOW_MENU etc.
    // Best effort: send _GTK_SHOW_WINDOW_MENU.
    (void)x; (void)y;
    if (!w || !x11_display) return;
    Atom gtk = XInternAtom(x11_display, "_GTK_SHOW_WINDOW_MENU", False);
    XEvent ev = {0};
    ev.xclient.type = ClientMessage; ev.xclient.window = w->xwin;
    ev.xclient.message_type = gtk; ev.xclient.format = 32;
    ev.xclient.data.l[0] = 0; ev.xclient.data.l[1] = x; ev.xclient.data.l[2] = y;
    XSendEvent(x11_display, root_win, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
}

/* ---------------------------------------------------------------- input method */

// XIM, so that fcitx, ibus and friends can compose text on X11.
static XIM xim;
static Win *xic_win; // the window whose input context has focus

static void xim_open(void)
{
    if (xim || !x11_display) return;
    const char *mods = getenv("XMODIFIERS");
    if (!mods || !strstr(mods, "@im=")) {
        return; // no input method is configured
    }
    setlocale(LC_ALL, "");
    // XIM cannot commit strings in a POSIX locale; use UTF-8 if that is what
    // the environment asked for.
    const char *ct = setlocale(LC_CTYPE, NULL);
    if (!ct || (!strstr(ct, "UTF-8") && !strstr(ct, "utf8"))) setlocale(LC_CTYPE, "C.UTF-8");
    XSetLocaleModifiers("");
    xim = XOpenIM(x11_display, NULL, NULL, NULL);
}

// An input method follows the window with the keyboard, and needs the caret.
static void xim_focus(Win *w, bool on)
{
    if (!xim) return;
    if (xic_win && (xic_win != w || !on)) {
        if (xic_win->xic) XUnsetICFocus((XIC)xic_win->xic);
        xic_win->xic_focused = false;
        if (!on && xic_win == w) xic_win = NULL;
    }
    if (!on || !w) return;
    xic_win = w;
    if (!w->xic)
        w->xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, w->xwin,
                           XNFocusWindow, w->xwin, NULL);
    if (!w->xic) return;
    XSetICFocus((XIC)w->xic);
    w->xic_focused = true;
}

// The window of an X event, if it is one of ours.
static Win *win_of(Window xw)
{
    for (Win *w = windows; w; w = w->next)
        if (w->xwin == xw) return w;
    return NULL;
}

// An input method may take the key: text comes back through
// Xutf8LookupString. False means pass it on as an ordinary key.
static bool xim_filter(XEvent *ev)
{
    Win *w = win_of(ev->xany.window);
    if (!xim) xim_open(); // the input method may have started after us
    if (!xim || !w || (ev->type != KeyPress && ev->type != KeyRelease)) return false;
    if (xic_win != w) xim_focus(w, true); // a focus event may have been missed
    if (!w->xic) return false;
    int filt = XFilterEvent(ev, ev->xany.window);
    if (!filt) return false;
    keyboard_focus = w; // a consumed key still means this window has the keyboard
    if (ev->type != KeyPress) return true; // the release of a key it consumed
    char text[256];
    KeySym keysym = 0;
    Status status = 0;
    int n = Xutf8LookupString((XIC)w->xic, &ev->xkey, text, sizeof text - 1, &keysym, &status);
    for (int i = 0; i < n && i < 12; i++) fprintf(stderr, "%02x", (unsigned char)text[i]);
    fprintf(stderr, "\n");
    // Shortcuts go to the application even if the input method saw them.
    if (ev->xkey.state & (ControlMask | Mod1Mask)) return false;
    // Only what the input method turned into other text is committed here;
    // anything else keeps going to the application as the ordinary key, so
    // typing works whether or not an input method is composing.
    bool transformed = n > 1 || (n == 1 && (unsigned char)text[0] >= 0x80);
    if (transformed && (status == XLookupChars || status == XLookupBoth)) {
        Event e = { .type = EV_KEY };
        str_copy(e.text, sizeof e.text, text);
        emit(w, &e);
        return true;
    }
    return false;
}

void x11_win_destroy(Win *w)
{
    if (w->xic) {
        if (xic_win == w) xic_win = NULL;
        XDestroyIC((XIC)w->xic);
        w->xic = NULL;
    }
    if (!w || w->dead) return;
    w->dead = true;
    csd_free(w);
    for (Win **pp = &windows; *pp; pp = &(*pp)->next)
        if (*pp == w) { *pp = w->next; break; }
    if (pointer_focus == w) pointer_focus = NULL;
    if (keyboard_focus == w) keyboard_focus = NULL;
    if (repeat_win == w) repeat_keycode = 0;
    if (press_win == w) press_win = NULL;
    if (w->egl_surface) {
        eglMakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, egl_ctx);
        eglDestroySurface(egl_dpy, w->egl_surface);
    }
    if (w->xwin && x11_display) XDestroyWindow(x11_display, w->xwin);
    if (w->xcolormap && x11_display) XFreeColormap(x11_display, w->xcolormap);
    w->next = graveyard;
    graveyard = w;
}

void x11_win_redraw(Win *w) { if (w && !w->dead) { w->dirty = true; if (w->shape_dynamic) w->shape_age = 0; } }

void x11_win_input_region(Win *w, const Rectangle *rects, int n)
{
    if (!w || !x11_display || !w->xwin) return;
    if (n <= 0) {
        XRectangle r = {0, 0, 0, 0};
        XShapeCombineRectangles(x11_display, w->xwin, ShapeInput, 0, 0, &r, 1, ShapeSet, Unsorted);
        return;
    }
    XRectangle rs[64];
    int m = n > 64 ? 64 : n;
    for (int i = 0; i < m; i++) {
        rs[i].x = (short)rects[i].x; rs[i].y = (short)rects[i].y;
        rs[i].width = (unsigned short)ceilf(rects[i].width);
        rs[i].height = (unsigned short)ceilf(rects[i].height);
    }
    XShapeCombineRectangles(x11_display, w->xwin, ShapeInput, 0, 0, rs, m, ShapeSet, Unsorted);
}
/* ---------------------------------------------------------------- render */

static void render(Win *w)
{
    int sw = w->width, sh = w->height;
    if (w->csd) csd_surface_size(w, &sw, &sh);
    else if (w->margin > 0) { sw += 2 * w->margin; sh += 2 * w->margin; }
    int bw = sw * w->scale, bh = sh * w->scale;
    if (bw <= 0 || bh <= 0 || !w->draw) return;
    if (!w->egl_surface) return;
    eglMakeCurrent(egl_dpy, w->egl_surface, w->egl_surface, egl_ctx);
    w->dirty = false;
    gfx_frame_begin(sw, sh, w->scale);
    ime_frame_begin();
    if (w->csd) csd_begin(w);
    else if (w->margin > 0) gfx_set_offset((float)w->margin, (float)w->margin, w->width, w->height);
    else if (w->view_w > 0) {
        gfx_set_offset(-(float)w->view_x, -(float)w->view_y, w->view_w, w->view_h);
        gfx_set_origin((float)w->view_x, (float)w->view_y);
    }
    w->draw(w);
    if (!w->dead && w->csd) csd_end(w);
    else if (!w->dead && w->margin > 0) {
        Rectangle in = { (float)w->margin, (float)w->margin, (float)w->width, (float)w->height };
        x11_win_input_region(w, &in, 1);
    } else if (!w->dead && w->app_id[0]) {
        // No CSD on X11, but still publish previews for the taskbar.
        long long now = now_ms();
        if (now - w->thumb_at >= 900) {
            w->thumb_at = now;
            w->thumb_due = false;
            int s = w->scale;
            rlDrawRenderBatchActive();
            unsigned char *px = rlReadScreenPixels(sw * s, sh * s);
            if (px) {
                Image img = { px, sw * s, sh * s, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
                thumb_publish(w->app_id, w->title, &img);
                UnloadImage(img);
            }
        } else
            w->thumb_due = true;
    }
    w->ime_on = !w->dead && ime_frame_field(&w->ime_x, &w->ime_y, &w->ime_h);
    gfx_frame_end();
    if (w->dead) return;
    if (w->alpha_shape) {
        shape_by_alpha(w, bw, bh);
    } else {
        // Ordinary windows are opaque; clear only the alpha channel so the
        // 32-bit visual X handles like the 24-bit one it replaces.
        rlDrawRenderBatchActive();
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    eglSwapBuffers(egl_dpy, w->egl_surface);
}

static void reap_graveyard(void)
{
    while (graveyard) { Win *n = graveyard->next; free(graveyard); graveyard = n; }
}

/* ---------------------------------------------------------------- events */

static void handle_button(Win *w, XButtonEvent *be, bool down)
{
    update_mods(be->state);
    ptr_x = (float)be->x / (w->scale ? w->scale : 1);
    ptr_y = (float)be->y / (w->scale ? w->scale : 1);
    // Normalise to logical coords: we render at scale but X reports in pixels.
    if (w->scale > 1) { ptr_x = (float)be->x; ptr_y = (float)be->y; }
    // Actually our window is sized in pixels = logical*scale and we draw logical coords scaled by gfx_frame_begin.
    // X event coords are in window pixels. Convert to logical.
    ptr_x = (float)be->x / (w->scale ? w->scale : 1);
    ptr_y = (float)be->y / (w->scale ? w->scale : 1);

    if (be->button == 4 || be->button == 5 || be->button == 6 || be->button == 7) {
        if (!down) return;
        float scroll = (be->button == 5 || be->button == 7) ? 1.0f : -1.0f;
        // map to line-ish units like Wayland does
        if (be->button == 4 || be->button == 5) scroll *= 40.0f;
        Event e = { .type = EV_SCROLL, .x = ptr_x, .y = ptr_y, .scroll = scroll,
                    .source = SCROLL_WHEEL, .time = (uint32_t)be->time, .mods = cur_mods };
        pointer_emit(w, &e);
        return;
    }

    uint32_t button = 0;
    if (be->button == Button1) button = MOUSE_BTN_LEFT;
    else if (be->button == Button3) button = MOUSE_BTN_RIGHT;
    else if (be->button == Button2) button = MOUSE_BTN_MIDDLE;
    else return;

    if (down) {
        if (w == press_win && button == press_button && (uint32_t)be->time - press_time < 400 &&
            fabsf(ptr_x - press_x) < 6 && fabsf(ptr_y - press_y) < 6)
            press_count++;
        else
            press_count = 1;
        press_win = w; press_button = button; press_time = (uint32_t)be->time; press_x = ptr_x; press_y = ptr_y;
    }
    Event e = { .type = down ? EV_PRESS : EV_RELEASE, .x = ptr_x, .y = ptr_y,
                .button = button, .mods = cur_mods, .clicks = press_count };
    pointer_emit(w, &e);
}

static void handle_motion(Win *w, XMotionEvent *me)
{
    update_mods(me->state);
    ptr_x = (float)me->x / (w->scale ? w->scale : 1);
    ptr_y = (float)me->y / (w->scale ? w->scale : 1);
    Event e = { .type = EV_MOTION, .x = ptr_x, .y = ptr_y, .mods = cur_mods };
    pointer_emit(w, &e);
}

static void handle_key(Win *w, XKeyEvent *ke, bool down)
{
    update_mods(ke->state);
    if (!xkb_st) return;
    xkb_keycode_t code = (xkb_keycode_t)ke->keycode;
    if (!down) {
        if (ke->keycode == repeat_keycode) repeat_keycode = 0;
        return;
    }
    Event e = { .type = EV_KEY, .mods = cur_mods };
    e.sym = xkb_state_key_get_one_sym(xkb_st, code);

    if (cur_mods & (MOD_CTRL | MOD_ALT | MOD_SUPER)) {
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

    // X11 key repeat comes as repeated KeyPress; also support our own timer.
    if (xkb_keymap_key_repeats(xkb_map, code)) {
        repeat_keycode = ke->keycode;
        repeat_event = e;
        repeat_win = w;
        repeat_next = now_ms_x() + repeat_delay;
    }
    emit(w, &e);
}

static void handle_client_message(Win *w, XClientMessageEvent *cm)
{
    if ((Atom)cm->data.l[0] == A_WM_DELETE_WINDOW) {
        Event e = { .type = EV_CLOSE };
        emit(w, &e);
    }
}

static void handle_configure(Win *w, XConfigureEvent *ce)
{
    int lw = ce->width / (w->scale ? w->scale : 1);
    int lh = ce->height / (w->scale ? w->scale : 1);
    if (lw < 1) lw = 1;
    if (lh < 1) lh = 1;
    if (w->csd) {
        csd_configure(w, lw, lh, false);
    } else {
        w->width = lw;
        w->height = lh;
    }
    // Resize EGL surface by recreating? eglSwapBuffers handles size on many drivers, but be safe.
    if (w->egl_surface) {
        // EGL window surface tracks the native window; just mark dirty.
    }
    w->configured = true;
    w->dirty = true;
    Event e = { .type = EV_CONFIGURE };
    emit(w, &e);
}

static void handle_property(Win *w, XPropertyEvent *pe)
{
    if (pe->atom == A_NET_WM_STATE) {
        Atom type; int fmt; unsigned long n, rem; unsigned char *data = NULL;
        if (XGetWindowProperty(x11_display, w->xwin, A_NET_WM_STATE, 0, 16, False, XA_ATOM,
                               &type, &fmt, &n, &rem, &data) == Success && data) {
            Atom *atoms = (Atom *)data;
            bool maxv = false, maxh = false, full = false;
            for (unsigned long i = 0; i < n; i++) {
                if (atoms[i] == A_NET_WM_STATE_FULLSCREEN) full = true;
                if (atoms[i] == A_NET_WM_STATE_MAXIMIZED_VERT) maxv = true;
                if (atoms[i] == A_NET_WM_STATE_MAXIMIZED_HORZ) maxh = true;
            }
            w->fullscreen = full;
            w->maximized = maxv && maxh;
            XFree(data);
            w->dirty = true;
        }
    }
}

static void handle_focus(Win *w, bool in)
{
    xim_focus(w, in);
    w->activated = in;
    Event e = { .type = in ? EV_FOCUS_IN : EV_FOCUS_OUT };
    emit(w, &e);
    if (!in && repeat_win == w) repeat_keycode = 0;
    w->dirty = true;
}

static bool x11_toplevel_event(const XEvent *ev)
{
    switch (ev->type) {
    case PropertyNotify:
        if (ev->xproperty.window == root_win)
            return ev->xproperty.atom == A_NET_CLIENT_LIST || ev->xproperty.atom == A_NET_CLIENT_LIST_STACKING ||
                   ev->xproperty.atom == A_NET_ACTIVE_WINDOW;
        return ev->xproperty.atom == A_NET_WM_STATE || ev->xproperty.atom == A_NET_WM_NAME ||
               ev->xproperty.atom == XA_WM_NAME || ev->xproperty.atom == A_NET_WM_WINDOW_TYPE;
    case CreateNotify: return ev->xcreatewindow.parent == root_win;
    case DestroyNotify: return ev->xdestroywindow.event == root_win;
    case MapNotify: return ev->xmap.event == root_win;
    case UnmapNotify: return ev->xunmap.event == root_win;
    case ConfigureNotify: return ev->xconfigure.event == root_win;
    default: return false;
    }
}

static void dispatch_xevent(XEvent *ev)
{
    if (rr_event_base && (ev->type == rr_event_base + RRScreenChangeNotify ||
                          ev->type == rr_event_base + RRNotify)) {
        XRRUpdateConfiguration(ev);
        x11_outputs_reload();
        return;
    }
    if (ev->type == MappingNotify) {
        XRefreshKeyboardMapping(&ev->xmapping);
        return;
    }
    // Xkb state/group changes
    if (xkb_st && ev->type == KeyPress) {
        XkbStateRec st;
        if (XkbGetState(x11_display, XkbUseCoreKbd, &st) == Success) {
            xkb_state_update_mask(xkb_st,
                (st.mods & ShiftMask ? 1 : 0) /* not exact; rely on Xkb */ ,
                0, 0, 0, 0, st.group);
            // better: full xkb x11 state
        }
    }

    Window xw = None;
    switch (ev->type) {
    case MotionNotify: xw = ev->xmotion.window; break;
    case ButtonPress: case ButtonRelease: xw = ev->xbutton.window; break;
    case KeyPress: case KeyRelease: xw = ev->xkey.window; break;
    case EnterNotify: xw = ev->xcrossing.window; break;
    case LeaveNotify: xw = ev->xcrossing.window; break;
    case ConfigureNotify: xw = ev->xconfigure.window; break;
    case ClientMessage: xw = ev->xclient.window; break;
    case FocusIn: case FocusOut: xw = ev->xfocus.window; break;
    case Expose: xw = ev->xexpose.window; break;
    case PropertyNotify: xw = ev->xproperty.window; break;
    case DestroyNotify: xw = ev->xdestroywindow.window; break;
    default: return;
    }
    if (ev->type == KeyPress || ev->type == KeyRelease) {
        if (xim_filter(ev)) return; // composed by an input method
        KeySym ks = XkbKeycodeToKeysym(x11_display, ev->xkey.keycode, 0, 0);
        bool is_super = (ks == XK_Super_L || ks == XK_Super_R);
        if (is_super) {
            if (ev->type == KeyPress) {
                if (!super_down) {
                    super_down = true; super_used = false;
                    if (super_down_cb) super_down_cb();
                    XGrabKeyboard(x11_display, root_win, False, GrabModeAsync, GrabModeAsync, CurrentTime);
                }
                return;
            } else {
                bool tap = super_down && !super_used;
                super_down = false;
                XUngrabKeyboard(x11_display, CurrentTime);
                XFlush(x11_display);
                if (tap && super_tap_cb) super_tap_cb();
                return;
            }
        } else if (super_down) {
            super_used = true;
            XTestFakeKeyEvent(x11_display, ev->xkey.keycode, ev->type == KeyPress, 0);
            XFlush(x11_display);
            return;
        }
    }

    Win *w = find_win(xw);
    if (!w) return;

    switch (ev->type) {
    case Expose:
        if (ev->xexpose.count == 0) w->dirty = true;
        break;
    case ConfigureNotify:
        handle_configure(w, &ev->xconfigure);
        break;
    case MotionNotify:
        pointer_focus = w;
        handle_motion(w, &ev->xmotion);
        break;
    case ButtonPress:
        pointer_focus = w;
        last_serial = ev->xbutton.time;
        if (w->xwin && !w->csd) XSetInputFocus(x11_display, w->xwin, RevertToPointerRoot, CurrentTime);
        handle_button(w, &ev->xbutton, true);
        break;
    case ButtonRelease:
        last_serial = ev->xbutton.time;
        handle_button(w, &ev->xbutton, false);
        break;
    case KeyPress:
        keyboard_focus = w;
        last_serial = ev->xkey.time;
        // Update xkb state with modifiers/group
        {
            XkbStateRec st;
            if (XkbGetState(x11_display, XkbUseCoreKbd, &st) == Success) {
                xkb_state_update_mask(xkb_st,
                    st.base_mods, st.latched_mods, st.locked_mods,
                    st.base_group, st.latched_group, st.locked_group);
                cur_mods = 0;
                if (xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) cur_mods |= MOD_CTRL;
                if (xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) cur_mods |= MOD_SHIFT;
                if (xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) cur_mods |= MOD_ALT;
                if (xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0) cur_mods |= MOD_SUPER;
                layout_update();
            }
        }
        handle_key(w, &ev->xkey, true);
        break;
    case KeyRelease: {
        // Ignore auto-repeat duplicates (KeyRelease followed by KeyPress with same time/key)
        if (XEventsQueued(x11_display, QueuedAfterReading)) {
            XEvent next;
            XPeekEvent(x11_display, &next);
            if (next.type == KeyPress && next.xkey.keycode == ev->xkey.keycode && next.xkey.time == ev->xkey.time) {
                // auto-repeat; skip this release, let press handle
                XNextEvent(x11_display, &next); // consume the press
                // but we want the press to be treated as repeat; handle as press
                keyboard_focus = w;
                last_serial = next.xkey.time;
                handle_key(w, &next.xkey, true);
                break;
            }
        }
        if (ev->xkey.keycode == repeat_keycode) repeat_keycode = 0;
        break;
    }
    case EnterNotify:
        pointer_focus = w;
        ptr_x = (float)ev->xcrossing.x / (w->scale ? w->scale : 1);
        ptr_y = (float)ev->xcrossing.y / (w->scale ? w->scale : 1);
        frame_cursor = NULL;
        str_copy(cursor_name, sizeof cursor_name, "default");
        apply_cursor_to(w);
        { Event e = { .type = EV_ENTER, .x = ptr_x, .y = ptr_y }; pointer_emit(w, &e); }
        break;
    case LeaveNotify:
        { Event e = { .type = EV_LEAVE, .x = -1000, .y = -1000 }; pointer_emit(w, &e); }
        if (pointer_focus == w) pointer_focus = NULL;
        break;
    case FocusIn:
        if (ev->xfocus.mode == NotifyNormal || ev->xfocus.mode == NotifyWhileGrabbed)
            handle_focus(w, true);
        break;
    case FocusOut:
        if (ev->xfocus.mode == NotifyNormal || ev->xfocus.mode == NotifyWhileGrabbed)
            handle_focus(w, false);
        break;
    case ClientMessage:
        handle_client_message(w, &ev->xclient);
        break;
    case PropertyNotify:
        handle_property(w, &ev->xproperty);
        break;
    default:
        break;
    }
}

static void handle_selection_request(XSelectionRequestEvent *req)
{
    XEvent ev = {0};
    ev.xselection.type = SelectionNotify;
    ev.xselection.display = req->display;
    ev.xselection.requestor = req->requestor;
    ev.xselection.selection = req->selection;
    ev.xselection.target = req->target;
    ev.xselection.property = None;
    ev.xselection.time = req->time;

    if (req->selection == A_CLIPBOARD && (req->owner == clip_win)) {
        if (req->target == A_TARGETS) {
            Atom targets[16]; int n = 0;
            targets[n++] = A_TARGETS;
            targets[n++] = A_UTF8_STRING;
            targets[n++] = A_UTF8_MIME;
            targets[n++] = A_TEXT_PLAIN;
            for (int i = 0; i < nown; i++) targets[n++] = atom_for_mime(own[i].mime);
            XChangeProperty(x11_display, req->requestor, req->property, XA_ATOM, 32, PropModeReplace,
                            (unsigned char *)targets, n);
            ev.xselection.property = req->property;
        } else {
            // Find matching data
            const char *want = NULL; size_t wlen = 0;
            for (int i = 0; i < nown; i++) {
                Atom a = atom_for_mime(own[i].mime);
                if (a == req->target || (req->target == A_UTF8_STRING && !strcmp(own[i].mime, "text/plain;charset=utf-8"))) {
                    want = own[i].data; wlen = own[i].len; break;
                }
            }
            if (!want) {
                // try text fallback
                if (req->target == A_UTF8_MIME || req->target == A_UTF8_STRING || req->target == XA_STRING) {
                    for (int i = 0; i < nown; i++)
                        if (!strcmp(own[i].mime, "text/plain;charset=utf-8")) { want = own[i].data; wlen = own[i].len; break; }
                }
            }
            if (want) {
                Atom type = req->target;
                XChangeProperty(x11_display, req->requestor, req->property, type, 8, PropModeReplace,
                                (const unsigned char *)want, (int)wlen);
                ev.xselection.property = req->property;
            }
        }
    }
    XSendEvent(x11_display, req->requestor, False, 0, &ev);
    XFlush(x11_display);
}

bool x11_iterate(struct pollfd *extra, int nextra, int timeout_ms)
{
    reap_graveyard();
    if (!x11_display) return false;

    // Render dirty windows
    for (Win *w = windows, *next; w; w = next) {
        next = w->next;
        if (!w->dead && w->configured && w->dirty && w->draw) render(w);
    }

    int t = timeout_ms;
    // handle repeat
    if (repeat_keycode) {
        long long d = repeat_next - now_ms_x();
        if (d < 0) d = 0;
        if (t < 0 || d < t) t = (int)d;
    }
    for (Win *w = windows; w; w = w->next) {
        if (w->configured && w->dirty && w->draw) t = 0;
        int c = w->csd ? csd_timeout(w) : -1;
        if (c >= 0 && (t < 0 || c < t)) t = c;
    }

    struct pollfd fds[8];
    int nfds = 0;
    fds[nfds].fd = ConnectionNumber(x11_display);
    fds[nfds].events = POLLIN;
    fds[nfds].revents = 0;
    nfds++;
    if (nextra > 7) nextra = 7;
    for (int i = 0; i < nextra; i++) fds[nfds++] = extra[i];

    int r = poll(fds, nfds, t);
    for (int i = 0; i < nextra; i++) extra[i].revents = r > 0 ? fds[1 + i].revents : 0;

    while (XPending(x11_display)) {
        XEvent ev;
        XNextEvent(x11_display, &ev);
        if (wl_x11_toplevel_hook && x11_toplevel_event(&ev)) wl_x11_toplevel_hook();
        if (ev.type == SelectionRequest) {
            handle_selection_request(&ev.xselectionrequest);
            continue;
        }
        if (ev.type == SelectionClear) {
            // someone else took clipboard; keep our local text copy
            continue;
        }
        dispatch_xevent(&ev);
    }

    if (repeat_keycode && now_ms_x() >= repeat_next) {
        emit(repeat_win, &repeat_event);
        repeat_next = now_ms_x() + 1000 / (repeat_rate > 0 ? repeat_rate : 25);
    }

    // Tick CSD popups
    Win *framed[8]; int nframed = 0;
    for (Win *w = windows; w && nframed < 8; w = w->next) if (w->csd) framed[nframed++] = w;
    for (int i = 0; i < nframed; i++) if (!framed[i]->dead) csd_tick(framed[i]);

    return !quit_requested;
}

/* ---------------------------------------------------------------- setup */

static bool egl_setup(void)
{
    int gl = rlGetVersion();
    bool es = gl == RL_OPENGL_ES_20 || gl == RL_OPENGL_ES_30;
    egl_dpy = eglGetDisplay((EGLNativeDisplayType)x11_display);
    if (egl_dpy == EGL_NO_DISPLAY || !eglInitialize(egl_dpy, NULL, NULL)) {
        fprintf(stderr, "winlose: EGL initialisation failed\n");
        return false;
    }
    if (!eglBindAPI(es ? EGL_OPENGL_ES_API : EGL_OPENGL_API)) return false;
    EGLint renderable = !es ? EGL_OPENGL_BIT : (gl == RL_OPENGL_ES_30 ? 0x40 : EGL_OPENGL_ES2_BIT);
    EGLint attribs[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                         EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_RENDERABLE_TYPE, renderable, EGL_NONE };
    EGLint n = 0;
    // Prefer a config whose X visual is 32-bit (ARGB): only then does the GL
    // framebuffer retain alpha, which the shell uses to shape transparent
    // overlay surfaces on X11 (no compositor is assumed).
    EGLConfig cfgs[256];
    EGLint ncfg = 0;
    bool found = false;
    if (eglGetConfigs(egl_dpy, cfgs, 256, &ncfg)) {
        for (EGLint i = 0; i < ncfg && !found; i++) {
            EGLint surf = 0, r = 0, g = 0, b = 0, a = 0, rt = 0, vid = 0;
            eglGetConfigAttrib(egl_dpy, cfgs[i], EGL_SURFACE_TYPE, &surf);
            eglGetConfigAttrib(egl_dpy, cfgs[i], EGL_RED_SIZE, &r);
            eglGetConfigAttrib(egl_dpy, cfgs[i], EGL_GREEN_SIZE, &g);
            eglGetConfigAttrib(egl_dpy, cfgs[i], EGL_BLUE_SIZE, &b);
            eglGetConfigAttrib(egl_dpy, cfgs[i], EGL_ALPHA_SIZE, &a);
            eglGetConfigAttrib(egl_dpy, cfgs[i], EGL_RENDERABLE_TYPE, &rt);
            eglGetConfigAttrib(egl_dpy, cfgs[i], EGL_NATIVE_VISUAL_ID, &vid);
            if (!(surf & EGL_WINDOW_BIT) || !(rt & renderable) || r < 8 || g < 8 || b < 8 || a < 8 || !vid)
                continue;
            XVisualInfo tmpl = { .visualid = (VisualID)vid };
            int nvi = 0;
            XVisualInfo *vi = XGetVisualInfo(x11_display, VisualIDMask, &tmpl, &nvi);
            bool is32 = vi && nvi > 0 && vi->depth >= 32;
            if (vi) XFree(vi);
            if (is32) { egl_cfg = cfgs[i]; found = true; }
        }
    }
    if (!found && (!eglChooseConfig(egl_dpy, attribs, &egl_cfg, 1, &n) || n < 1)) {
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

static void setup_atoms(void)
{
    A_WM_PROTOCOLS = XInternAtom(x11_display, "WM_PROTOCOLS", False);
    A_WM_DELETE_WINDOW = XInternAtom(x11_display, "WM_DELETE_WINDOW", False);
    A_NET_WM_NAME = XInternAtom(x11_display, "_NET_WM_NAME", False);
    A_UTF8_STRING = XInternAtom(x11_display, "UTF8_STRING", False);
    A_UTF8_MIME = XInternAtom(x11_display, "text/plain;charset=utf-8", False);
    A_TEXT_PLAIN = XInternAtom(x11_display, "text/plain", False);
    A_CLIPBOARD = XInternAtom(x11_display, "CLIPBOARD", False);
    A_TARGETS = XInternAtom(x11_display, "TARGETS", False);
    A_XSEL_DATA = XInternAtom(x11_display, "WINLOSE_SELECTION", False);
    A_NET_WM_STATE = XInternAtom(x11_display, "_NET_WM_STATE", False);
    A_NET_WM_STATE_FULLSCREEN = XInternAtom(x11_display, "_NET_WM_STATE_FULLSCREEN", False);
    A_NET_WM_STATE_MAXIMIZED_VERT = XInternAtom(x11_display, "_NET_WM_STATE_MAXIMIZED_VERT", False);
    A_NET_WM_STATE_MAXIMIZED_HORZ = XInternAtom(x11_display, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
    A_NET_WM_STATE_HIDDEN = XInternAtom(x11_display, "_NET_WM_STATE_HIDDEN", False);
    A_NET_ACTIVE_WINDOW = XInternAtom(x11_display, "_NET_ACTIVE_WINDOW", False);
    A_NET_CLIENT_LIST = XInternAtom(x11_display, "_NET_CLIENT_LIST", False);
    A_NET_CLIENT_LIST_STACKING = XInternAtom(x11_display, "_NET_CLIENT_LIST_STACKING", False);
    A_NET_WM_WINDOW_TYPE = XInternAtom(x11_display, "_NET_WM_WINDOW_TYPE", False);
    A_NET_WM_WINDOW_TYPE_DOCK = XInternAtom(x11_display, "_NET_WM_WINDOW_TYPE_DOCK", False);
    A_NET_WM_WINDOW_TYPE_NORMAL = XInternAtom(x11_display, "_NET_WM_WINDOW_TYPE_NORMAL", False);
    A_NET_WM_WINDOW_TYPE_DIALOG = XInternAtom(x11_display, "_NET_WM_WINDOW_TYPE_DIALOG", False);
    A_NET_WM_STRUT_PARTIAL = XInternAtom(x11_display, "_NET_WM_STRUT_PARTIAL", False);
    A_NET_WM_STRUT = XInternAtom(x11_display, "_NET_WM_STRUT", False);
    A_NET_WM_DESKTOP = XInternAtom(x11_display, "_NET_WM_DESKTOP", False);
    A_NET_WM_MOVERESIZE = XInternAtom(x11_display, "_NET_WM_MOVERESIZE", False);
    A_NET_WM_PID = XInternAtom(x11_display, "_NET_WM_PID", False);
    A_MOTIF_WM_HINTS = XInternAtom(x11_display, "_MOTIF_WM_HINTS", False);
}

static void setup_xkb(void)
{
    xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!xkb_ctx) return;
    xcb_connection_t *conn = XGetXCBConnection(x11_display);
    if (!conn) return;
    xkb_device_id = xkb_x11_get_core_keyboard_device_id(conn);
    if (xkb_device_id == -1) return;
    xkb_map = xkb_x11_keymap_new_from_device(xkb_ctx, conn, xkb_device_id, XKB_KEYMAP_COMPILE_NO_FLAGS);
    xkb_st = xkb_x11_state_new_from_device(xkb_map, conn, xkb_device_id);
    if (xkb_st) layout_update();
}

static int xerr_ignore(Display *dpy, XErrorEvent *e)
{
    /* Windows can be destroyed by the WM while we still have queued events
     * or a pending render; a fatal X error would take the whole app down. */
    (void)dpy;
    (void)e;
    return 0;
}

static void setup_cursors(void)
{
    cur_default = XCreateFontCursor(x11_display, XC_left_ptr);
    cur_pointer = XCreateFontCursor(x11_display, XC_hand2);
    cur_text = XCreateFontCursor(x11_display, XC_xterm);
    cur_ew = XCreateFontCursor(x11_display, XC_sb_h_double_arrow);
    cur_ns = XCreateFontCursor(x11_display, XC_sb_v_double_arrow);
    cur_nwse = XCreateFontCursor(x11_display, XC_bottom_right_corner);
    cur_nesw = XCreateFontCursor(x11_display, XC_bottom_left_corner);
    cur_grab = XCreateFontCursor(x11_display, XC_fleur);
    cur_grabbing = XCreateFontCursor(x11_display, XC_fleur);
}

bool x11_connect(GlobalHook hook)
{
    (void)hook;
    const char *d = getenv("DISPLAY");
    x11_display = XOpenDisplay(d);
    if (!x11_display) {
        fprintf(stderr, "winlose: cannot open X display (DISPLAY=%s)\n", d ? d : "(unset)");
        return false;
    }
    XSetErrorHandler(xerr_ignore);
    screen_idx = DefaultScreen(x11_display);
    root_win = RootWindow(x11_display, screen_idx);
    setup_atoms();
    setup_xkb();
    xim_open();
    setup_cursors();
    refresh_outputs();
    if (XRRQueryExtension(x11_display, &rr_event_base, &rr_error_base))
        XRRSelectInput(x11_display, root_win,
                       RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask);

    // Hidden window for clipboard ownership and selection requests
    XSetWindowAttributes attrs = {0};
    attrs.event_mask = PropertyChangeMask;
    clip_win = XCreateWindow(x11_display, root_win, -10, -10, 1, 1, 0, CopyFromParent, InputOnly, CopyFromParent, CWEventMask, &attrs);

    // Listen for keymap changes
    XkbSelectEventDetails(x11_display, XkbUseCoreKbd, XkbStateNotify, XkbAllStateComponentsMask, XkbAllStateComponentsMask);

    return egl_setup();
}

void x11_disconnect(void)
{
    while (windows) x11_win_destroy(windows);
    reap_graveyard();
    if (xkb_st) xkb_state_unref(xkb_st);
    if (xkb_map) xkb_keymap_unref(xkb_map);
    if (xkb_ctx) xkb_context_unref(xkb_ctx);
    if (x11_display) {
        if (clip_win) XDestroyWindow(x11_display, clip_win);
        XCloseDisplay(x11_display);
        x11_display = NULL;
    }
}


void x11_win_focus(Win *w) {
    if (!w || !w->xwin || !x11_display) return;
    XRaiseWindow(x11_display, w->xwin);
    XSetInputFocus(x11_display, w->xwin, RevertToPointerRoot, CurrentTime);
    XFlush(x11_display);
}
