// Runtime backend dispatcher: chooses Wayland or X11 at connect time.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <wayland-client.h>

#include "wl.h"
#include "backend_internal.h"

void (*wl_layout_hook)(void);
int (*wl_paste_hook)(const char *mime, const char **data, size_t *len);
void (*wl_output_added_hook)(struct wl_output *output);
void (*wl_output_removed_hook)(struct wl_output *output);
void (*wl_output_changed_hook)(void);
void (*wl_x11_toplevel_hook)(void);

enum { BE_NONE, BE_WAYLAND, BE_X11 };
static int backend;

bool wayland_connect(GlobalHook hook);
bool x11_connect(GlobalHook hook);
void wayland_disconnect(void);
void x11_disconnect(void);
Win * wayland_win_layer(const LayerDesc *d);
Win * x11_win_layer(const LayerDesc *d);
Win * wayland_win_toplevel(const char *app_id, const char *title, int width, int height, const char *icon);
Win * x11_win_toplevel(const char *app_id, const char *title, int width, int height, const char *icon);
Win * wayland_win_popup(Win *parent, int x, int y, int aw, int ah, int width, int height, int margin);
Win * x11_win_popup(Win *parent, int x, int y, int aw, int ah, int width, int height, int margin);
void wayland_win_set_title(Win *w, const char *title);
void x11_win_set_title(Win *w, const char *title);
void wayland_win_set_fullscreen(Win *w, bool on);
void x11_win_set_fullscreen(Win *w, bool on);
void wayland_win_resize_layer(Win *w, int width, int height);
void x11_win_resize_layer(Win *w, int width, int height);
void wayland_win_set_bounds(Win *w, int x, int y, int width, int height);
void x11_win_set_bounds(Win *w, int x, int y, int width, int height);
void wayland_win_destroy(Win *w);
void x11_win_destroy(Win *w);
void wayland_win_redraw(Win *w);
void x11_win_redraw(Win *w);
void wayland_win_input_region(Win *w, const Rectangle *rects, int n);
void x11_win_input_region(Win *w, const Rectangle *rects, int n);
void wayland_win_interactive_move(Win *w);
void x11_win_interactive_move(Win *w);
void wayland_win_interactive_resize(Win *w, unsigned edges);
void x11_win_interactive_resize(Win *w, unsigned edges);
void wayland_win_window_menu(Win *w, int x, int y);
void x11_win_window_menu(Win *w, int x, int y);
void wayland_win_set_maximized(Win *w, bool on);
void x11_win_set_maximized(Win *w, bool on);
void wayland_win_minimize(Win *w);
void x11_win_minimize(Win *w);
void wayland_win_focus(Win *w);
void x11_win_focus(Win *w);
bool wayland_iterate(struct pollfd *extra, int nextra, int timeout_ms);
bool x11_iterate(struct pollfd *extra, int nextra, int timeout_ms);
const char * wayland_layout_name(void);
const char * x11_layout_name(void);
const char * wayland_layout_code(void);
const char * x11_layout_code(void);
int wayland_layout_count(void);
int x11_layout_count(void);
int wayland_layout_group(void);
int x11_layout_group(void);
void wayland_layout_languages(char *out, size_t n);
void x11_layout_languages(char *out, size_t n);
bool wayland_relayout(const char *in, int from, int to, char *out, size_t n);
bool x11_relayout(const char *in, int from, int to, char *out, size_t n);
void wayland_set_cursor(const char *name);
void x11_set_cursor(const char *name);
void wayland_set_frame_cursor(const char *name);
void x11_set_frame_cursor(const char *name);
void wayland_copy_data(const WlData *data, int n);
void x11_copy_data(const WlData *data, int n);
void wayland_copy(const char *text);
void x11_copy(const char *text);
void wayland_copy_clear(void);
void x11_copy_clear(void);
bool wayland_clipboard_empty(void);
bool x11_clipboard_empty(void);
bool wayland_paste_offers(const char *mime);
bool x11_paste_offers(const char *mime);
char * wayland_paste_data(const char *mime, size_t *len);
char * x11_paste_data(const char *mime, size_t *len);
char * wayland_paste(void);
char * x11_paste(void);
int wayland_outputs(struct wl_output **out, int max);
int x11_outputs(struct wl_output **out, int max);
const char * wayland_output_describe(int index, int *w, int *h, int *hz, int *scale);
const char * x11_output_describe(int index, int *w, int *h, int *hz, int *scale);
int wayland_output_list(WlOutputInfo *out, int max);
int x11_output_list(WlOutputInfo *out, int max);
bool wayland_output_info(struct wl_output *handle, WlOutputInfo *out);
bool x11_output_info(struct wl_output *handle, WlOutputInfo *out);

bool wl_is_x11(void) { return backend == BE_X11; }

bool wl_connect(GlobalHook hook)
{
    const char *pref = getenv("WINLOSE_BACKEND");
    bool force_wl = pref && (!strcasecmp(pref, "wayland") || !strcasecmp(pref, "wl"));
    bool force_x11 = pref && (!strcasecmp(pref, "x11") || !strcasecmp(pref, "xorg"));
    const char *wd = getenv("WAYLAND_DISPLAY");
    const char *xd = getenv("DISPLAY");
    bool have_wl = wd && *wd;
    bool have_x11 = xd && *xd;

    if (!force_x11 && (force_wl || have_wl)) {
        if (wayland_connect(hook)) {
            backend = BE_WAYLAND;
            return true;
        }
    }
    if (!force_wl && (force_x11 || have_x11 || !have_wl)) {
        if (x11_connect(hook)) {
            backend = BE_X11;
            return true;
        }
    }
    return false;
}

void wl_disconnect(void)
{
    if (backend == BE_WAYLAND) wayland_disconnect();
    else if (backend == BE_X11) x11_disconnect();
    backend = BE_NONE;
}

void wl_roundtrip(void)
{
    if (backend == BE_WAYLAND && g_display) wl_display_roundtrip(g_display);
}
Win * win_layer(const LayerDesc *d)
{
    if (backend == BE_X11) { return x11_win_layer(d);  }
    return wayland_win_layer(d);
}
Win * win_toplevel(const char *app_id, const char *title, int width, int height, const char *icon)
{
    if (backend == BE_X11) { return x11_win_toplevel(app_id, title, width, height, icon);  }
    return wayland_win_toplevel(app_id, title, width, height, icon);
}
Win * win_popup(Win *parent, int x, int y, int aw, int ah, int width, int height, int margin)
{
    if (backend == BE_X11) { return x11_win_popup(parent, x, y, aw, ah, width, height, margin);  }
    return wayland_win_popup(parent, x, y, aw, ah, width, height, margin);
}
void win_set_title(Win *w, const char *title)
{
    if (backend == BE_X11) { x11_win_set_title(w, title); return; }
    wayland_win_set_title(w, title);
}
void win_set_fullscreen(Win *w, bool on)
{
    if (backend == BE_X11) { x11_win_set_fullscreen(w, on); return; }
    wayland_win_set_fullscreen(w, on);
}
void win_resize_layer(Win *w, int width, int height)
{
    if (backend == BE_X11) { x11_win_resize_layer(w, width, height); return; }
    wayland_win_resize_layer(w, width, height);
}
void win_set_bounds(Win *w, int x, int y, int width, int height)
{
    if (backend == BE_X11) { x11_win_set_bounds(w, x, y, width, height); return; }
    wayland_win_set_bounds(w, x, y, width, height);
}
void win_destroy(Win *w)
{
    if (backend == BE_X11) { x11_win_destroy(w); return; }
    wayland_win_destroy(w);
}
void win_redraw(Win *w)
{
    if (backend == BE_X11) { x11_win_redraw(w); return; }
    wayland_win_redraw(w);
}
void win_input_region(Win *w, const Rectangle *rects, int n)
{
    if (backend == BE_X11) { x11_win_input_region(w, rects, n); return; }
    wayland_win_input_region(w, rects, n);
}
void win_interactive_move(Win *w)
{
    if (backend == BE_X11) { x11_win_interactive_move(w); return; }
    wayland_win_interactive_move(w);
}
void win_interactive_resize(Win *w, unsigned edges)
{
    if (backend == BE_X11) { x11_win_interactive_resize(w, edges); return; }
    wayland_win_interactive_resize(w, edges);
}
void win_window_menu(Win *w, int x, int y)
{
    if (backend == BE_X11) { x11_win_window_menu(w, x, y); return; }
    wayland_win_window_menu(w, x, y);
}
void win_set_maximized(Win *w, bool on)
{
    if (backend == BE_X11) { x11_win_set_maximized(w, on); return; }
    wayland_win_set_maximized(w, on);
}
void win_minimize(Win *w)
{
    if (backend == BE_X11) { x11_win_minimize(w); return; }
    wayland_win_minimize(w);
}

void win_focus(Win *w)
{
    if (backend == BE_X11) { x11_win_focus(w); return; }
    wayland_win_focus(w);
}
bool wl_iterate(struct pollfd *extra, int nextra, int timeout_ms)
{
    if (backend == BE_X11) { return x11_iterate(extra, nextra, timeout_ms);  }
    return wayland_iterate(extra, nextra, timeout_ms);
}
const char * wl_layout_name(void)
{
    if (backend == BE_X11) { return x11_layout_name();  }
    return wayland_layout_name();
}
const char * wl_layout_code(void)
{
    if (backend == BE_X11) { return x11_layout_code();  }
    return wayland_layout_code();
}
int wl_layout_count(void)
{
    if (backend == BE_X11) { return x11_layout_count();  }
    return wayland_layout_count();
}
int wl_layout_group(void)
{
    if (backend == BE_X11) { return x11_layout_group();  }
    return wayland_layout_group();
}
void wl_layout_next(void)
{
    if (backend == BE_X11) { x11_layout_next(); return; }
    wayland_layout_next();
}
void wl_layout_languages(char *out, size_t n)
{
    if (backend == BE_X11) { x11_layout_languages(out, n); return; }
    wayland_layout_languages(out, n);
}
bool wl_relayout(const char *in, int from, int to, char *out, size_t n)
{
    if (backend == BE_X11) { return x11_relayout(in, from, to, out, n);  }
    return wayland_relayout(in, from, to, out, n);
}
void wl_set_cursor(const char *name)
{
    if (backend == BE_X11) { x11_set_cursor(name); return; }
    wayland_set_cursor(name);
}
void wl_set_frame_cursor(const char *name)
{
    if (backend == BE_X11) { x11_set_frame_cursor(name); return; }
    wayland_set_frame_cursor(name);
}
void wl_copy_data(const WlData *data, int n)
{
    if (backend == BE_X11) { x11_copy_data(data, n); return; }
    wayland_copy_data(data, n);
}
void wl_copy(const char *text)
{
    if (backend == BE_X11) { x11_copy(text); return; }
    wayland_copy(text);
}
void wl_copy_clear(void)
{
    if (backend == BE_X11) { x11_copy_clear(); return; }
    wayland_copy_clear();
}
bool wl_clipboard_empty(void)
{
    if (backend == BE_X11) { return x11_clipboard_empty();  }
    return wayland_clipboard_empty();
}
bool wl_paste_offers(const char *mime)
{
    if (backend == BE_X11) { return x11_paste_offers(mime);  }
    return wayland_paste_offers(mime);
}
char * wl_paste_data(const char *mime, size_t *len)
{
    if (backend == BE_X11) { return x11_paste_data(mime, len);  }
    return wayland_paste_data(mime, len);
}
char * wl_paste(void)
{
    if (backend == BE_X11) { return x11_paste();  }
    return wayland_paste();
}
Image wl_capture_window(void *handle)
{
    if (backend == BE_X11) { return x11_capture_window(handle);  }
    return wayland_capture_window(handle);
}
int wl_outputs(struct wl_output **out, int max)
{
    if (backend == BE_X11) { return x11_outputs(out, max);  }
    return wayland_outputs(out, max);
}
const char * wl_output_describe(int index, int *w, int *h, int *hz, int *scale)
{
    if (backend == BE_X11) { return x11_output_describe(index, w, h, hz, scale);  }
    return wayland_output_describe(index, w, h, hz, scale);
}
int wl_output_list(WlOutputInfo *out, int max)
{
    if (backend == BE_X11) return x11_output_list(out, max);
    return wayland_output_list(out, max);
}
bool wl_output_info(struct wl_output *handle, WlOutputInfo *out)
{
    if (backend == BE_X11) return x11_output_info(handle, out);
    return wayland_output_info(handle, out);
}
