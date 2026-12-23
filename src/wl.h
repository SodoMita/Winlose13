// Minimal Wayland + EGL backend used instead of GLFW so that raylib can draw
// into wlr-layer-shell surfaces (panels, desktop, popups) and normal windows.
#ifndef WINLOSE_WL_H
#define WINLOSE_WL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <poll.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include <EGL/egl.h>

#include "raylib.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define MOD_CTRL  1u
#define MOD_SHIFT 2u
#define MOD_ALT   4u
#define MOD_SUPER 8u

// Linux input button codes (kept here to avoid clashing with raylib KEY_*).
#define MOUSE_BTN_LEFT   0x110
#define MOUSE_BTN_RIGHT  0x111
#define MOUSE_BTN_MIDDLE 0x112

typedef enum {
    EV_ENTER, EV_LEAVE, EV_MOTION, EV_PRESS, EV_RELEASE, EV_SCROLL,
    EV_KEY, EV_CONFIGURE, EV_CLOSE, EV_FOCUS_IN, EV_FOCUS_OUT
} EventType;

enum { SCROLL_WHEEL, SCROLL_FINGER, SCROLL_CONTINUOUS, SCROLL_TILT }; // as wl_pointer's axis_source

typedef struct {
    EventType type;
    float x, y;
    uint32_t button;
    float scroll;       // positive = down
    int source;         // EV_SCROLL: wl_pointer axis source (SCROLL_*)
    bool stop;          // EV_SCROLL: the fingers left the touchpad
    uint32_t time;      // EV_SCROLL: the compositor's clock, in ms
    uint32_t sym;       // xkb keysym (layout independent when Ctrl/Alt/Super held)
    char text[32];      // UTF-8 produced by the key, empty for shortcuts
    uint32_t mods;
    int clicks;         // 1, 2 (double click), ...
} Event;

typedef struct Win Win;
struct Win {
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer;
    struct xdg_surface *xsurf;
    struct xdg_toplevel *toplevel;
    struct zxdg_toplevel_decoration_v1 *deco;
    struct wl_egl_window *egl_window;
    EGLSurface egl_surface;
    struct wl_callback *frame;
    struct wl_output *output;
    int width, height;              // logical size
    int req_width, req_height;      // preferred toplevel size
    int pending_width, pending_height;
    int scale;
    bool configured, dirty, dead, maximized, activated, fullscreen, tiled;
    struct Csd *csd;                // toplevels: the frame the app draws (csd.h)
    struct xdg_popup *popup;
    int margin;                     // popups: room around the content for a shadow
    void (*draw)(Win *);
    void (*event)(Win *, const Event *);
    void *user;
    Win *next;
};

typedef struct {
    const char *ns;
    uint32_t layer;
    uint32_t anchor;
    int width, height;
    int exclusive_zone;
    int margin_top, margin_right, margin_bottom, margin_left;
    uint32_t keyboard;
    struct wl_output *output;
} LayerDesc;

extern struct wl_display *g_display;
extern struct wl_seat *g_seat;

typedef void (*GlobalHook)(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version);

bool wl_connect(GlobalHook hook);
void wl_disconnect(void);
Win *win_layer(const LayerDesc *d);
// A normal window with a Windows 11 frame; icon names its title bar icon.
Win *win_toplevel(const char *app_id, const char *title, int width, int height, const char *icon);
// A popup below the rectangle (x, y, aw, ah) of the parent window.
Win *win_popup(Win *parent, int x, int y, int aw, int ah, int width, int height, int margin);
void win_set_title(Win *w, const char *title);
void win_set_fullscreen(Win *w, bool on);
void win_resize_layer(Win *w, int width, int height);
void win_destroy(Win *w);
void win_redraw(Win *w);
// Restrict pointer input to the given rectangles (n = 0 -> no input at all).
void win_input_region(Win *w, const Rectangle *rects, int n);
void win_interactive_move(Win *w);
void win_interactive_resize(Win *w, unsigned edges);
void win_window_menu(Win *w, int x, int y);
void win_set_maximized(Win *w, bool on);
void win_minimize(Win *w);

// Run one iteration of the event loop: render dirty windows, wait for Wayland
// events or activity on the extra descriptors, then dispatch.
bool wl_iterate(struct pollfd *extra, int nextra, int timeout_ms);

// The active keyboard layout: its name in the keymap ("Russian") and short
// code ("RU"). Both are "" until the compositor has sent a keymap.
const char *wl_layout_name(void);
const char *wl_layout_code(void);
int wl_layout_count(void);
int wl_layout_group(void); // the XKB group last reported
void wl_layout_languages(char *out, size_t n); // those the layouts type, such as "en,ru"
// The text as it would read had it been typed on layout `to` instead of
// `from`; false if a character is not on those keys or nothing changes.
bool wl_relayout(const char *in, int from, int to, char *out, size_t n);
extern void (*wl_layout_hook)(void); // the active layout changed

void wl_set_cursor(const char *name);
void wl_set_frame_cursor(const char *name); // overrides it; NULL gives it back
// The clipboard. Reading needs keyboard focus, as any Wayland client does.
typedef struct {
    const char *mime;
    const void *data;
    size_t len;
} WlData;
void wl_copy(const char *text);
void wl_copy_data(const WlData *data, int n); // several types of the same thing
void wl_copy_clear(void);
bool wl_clipboard_empty(void);
bool wl_paste_offers(const char *mime);
char *wl_paste_data(const char *mime, size_t *len); // caller frees; NUL terminated; NULL if not offered
char *wl_paste(void);                               // the text; caller frees
// Set by the shell, whose clipboard history can hold the selection itself:
// -1 if it does not, else whether it has `mime`, with the data.
extern int (*wl_paste_hook)(const char *mime, const char **data, size_t *len);
int wl_outputs(struct wl_output **out, int max);
const char *wl_output_describe(int index, int *w, int *h, int *hz, int *scale);
extern void (*wl_output_added_hook)(struct wl_output *output);
extern void (*wl_output_changed_hook)(void); // a mode or scale was (re)announced

#endif
