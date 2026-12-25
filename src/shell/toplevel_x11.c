#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "shell.h"
#define Font X11Font
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#undef Font

static uint64_t focus_counter;
static int uid_counter;
static int *shown_desktop;
static int nshown;
static Display *xdpy;
static Window xroot;
static Atom A_NET_CLIENT_LIST_STACKING, A_NET_CLIENT_LIST, A_NET_WM_NAME, A_UTF8_STRING, A_WM_NAME;
static Atom A_NET_WM_STATE, A_NET_WM_STATE_HIDDEN, A_NET_WM_STATE_MAXIMIZED_VERT, A_NET_WM_STATE_MAXIMIZED_HORZ;
static Atom A_NET_WM_STATE_FULLSCREEN, A_NET_ACTIVE_WINDOW, A_NET_CLOSE_WINDOW, A_NET_WM_WINDOW_TYPE;
static Atom A_NET_WM_WINDOW_TYPE_DOCK, A_NET_WM_WINDOW_TYPE_DESKTOP, A_NET_WM_PID;
static double last_scan;
static Window active_window(void);

static void changed(void)
{
    taskbar_redraw();
    toasts_update();
    preview_redraw();
    PopupKind k = popup_kind();
    if (k == POP_TASKVIEW || k == POP_ASSIST) {
        popup_redraw();
    } else if (k != POP_NONE && k != POP_SNAP) {
        Window a = active_window();
        if (a) {
            for (Toplevel *t = toplevels; t; t = t->next)
                if ((Window)(uintptr_t)t->handle == a && t->activated) {
                    // Don't close a popup when a fullscreen toplevel holds/reclaims
                    // focus (e.g. Start menu opened over a fullscreen X11 window).
                    if (t->fullscreen) break;
                    popup_focus_out();
                    break;
                }
        }
    }
}

static bool get_window_title(Window w, char *out, size_t n)
{
    out[0] = 0;
    Atom type; int fmt; unsigned long count, rem; unsigned char *data = NULL;
    if (XGetWindowProperty(xdpy, w, A_NET_WM_NAME, 0, 256, False, A_UTF8_STRING,
                           &type, &fmt, &count, &rem, &data) == Success && data) {
        str_copy(out, n, (char *)data); XFree(data); return out[0] != 0;
    }
    if (data) XFree(data);
    XTextProperty tp;
    if (XGetWMName(xdpy, w, &tp) && tp.value) { str_copy(out, n, (char *)tp.value); XFree(tp.value); return out[0] != 0; }
    return false;
}

static void get_window_class(Window w, char *out, size_t n)
{
    out[0] = 0;
    XClassHint ch = {0};
    if (XGetClassHint(xdpy, w, &ch)) {
        // prefer instance/class name lowercased-ish
        const char *v = ch.res_class ? ch.res_class : ch.res_name;
        if (v) str_copy(out, n, v);
        if (ch.res_name) XFree(ch.res_name);
        if (ch.res_class) XFree(ch.res_class);
    }
}

static bool get_window_state(Window w, bool *max, bool *min, bool *full)
{
    *max = *min = *full = false;
    Atom type; int fmt; unsigned long count, rem; unsigned char *data = NULL;
    if (XGetWindowProperty(xdpy, w, A_NET_WM_STATE, 0, 32, False, XA_ATOM,
                           &type, &fmt, &count, &rem, &data) == Success && data) {
        Atom *atoms = (Atom *)data;
        bool maxv=false,maxh=false;
        for (unsigned long i = 0; i < count; i++) {
            if (atoms[i] == A_NET_WM_STATE_HIDDEN) *min = true;
            if (atoms[i] == A_NET_WM_STATE_FULLSCREEN) *full = true;
            if (atoms[i] == A_NET_WM_STATE_MAXIMIZED_VERT) maxv = true;
            if (atoms[i] == A_NET_WM_STATE_MAXIMIZED_HORZ) maxh = true;
        }
        *max = maxv && maxh;
        XFree(data);
        return true;
    }
    if (data) XFree(data);
    return false;
}

static bool is_normal_window(Window w)
{
    Atom type; int fmt; unsigned long count, rem; unsigned char *data = NULL;
    if (XGetWindowProperty(xdpy, w, A_NET_WM_WINDOW_TYPE, 0, 16, False, XA_ATOM,
                           &type, &fmt, &count, &rem, &data) == Success && data) {
        Atom *atoms = (Atom *)data;
        bool ok = true;
        for (unsigned long i = 0; i < count; i++) {
            if (atoms[i] == A_NET_WM_WINDOW_TYPE_DOCK || atoms[i] == A_NET_WM_WINDOW_TYPE_DESKTOP) ok = false;
        }
        XFree(data);
        return ok;
    }
    if (data) XFree(data);
    // Fallback: check WM_STATE
    Atom st; if (XGetWindowProperty(xdpy, w, XInternAtom(xdpy,"WM_STATE",False), 0, 2, False, AnyPropertyType,
            &type,&fmt,&count,&rem,&data)==Success) { bool has = count>0; if(data) XFree(data); return has; }
    return true;
}

static bool is_launchable_window(Window w)
{
    Atom normal = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE_NORMAL", False);
    Atom dialog = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE_DIALOG", False);
    Atom type; int fmt; unsigned long count, rem; unsigned char *data = NULL;
    bool seen = false, ok = false;
    if (XGetWindowProperty(xdpy, w, A_NET_WM_WINDOW_TYPE, 0, 16, False, XA_ATOM,
                           &type, &fmt, &count, &rem, &data) == Success && data) {
        Atom *atoms = (Atom *)data;
        for (unsigned long i = 0; i < count; i++) {
            seen = true;
            if (atoms[i] == normal || atoms[i] == dialog) ok = true;
        }
        XFree(data);
        return !seen || ok;
    }
    if (data) XFree(data);
    // No type property: treat as normal managed window.
    return true;
}

static Toplevel *find_by_handle(Window w)
{
    for (Toplevel *t = toplevels; t; t = t->next) if (t->handle == (void *)(uintptr_t)w) return t;
    return NULL;
}

static void on_super_tap(void) {
    Window a = active_window();
    if (a) {
        XWindowAttributes at; Window ch;
        if (XGetWindowAttributes(xdpy, a, &at)) {
            int wx = at.x, wy = at.y;
            XTranslateCoordinates(xdpy, a, xroot, 0, 0, &wx, &wy, &ch);
            int cx = wx + at.width / 2, cy = wy + at.height / 2;
            ShellOutput out;
            if (shell_output_at(cx, cy, &out)) shell_set_active_output(out.handle);
        }
    }
    popup_win_key();
}

static void on_super_down(void)
{
    popup_win_arm();
}

void x11_toplevel_init(void)
{
    xdpy = (Display *)wl_x11_display();
    if (!xdpy) return;
    xroot = DefaultRootWindow(xdpy);
    A_NET_CLIENT_LIST_STACKING = XInternAtom(xdpy, "_NET_CLIENT_LIST_STACKING", False);
    A_NET_CLIENT_LIST = XInternAtom(xdpy, "_NET_CLIENT_LIST", False);
    A_NET_WM_NAME = XInternAtom(xdpy, "_NET_WM_NAME", False);
    A_UTF8_STRING = XInternAtom(xdpy, "UTF8_STRING", False);
    A_WM_NAME = XInternAtom(xdpy, "WM_NAME", False);
    A_NET_WM_STATE = XInternAtom(xdpy, "_NET_WM_STATE", False);
    A_NET_WM_STATE_HIDDEN = XInternAtom(xdpy, "_NET_WM_STATE_HIDDEN", False);
    A_NET_WM_STATE_MAXIMIZED_VERT = XInternAtom(xdpy, "_NET_WM_STATE_MAXIMIZED_VERT", False);
    A_NET_WM_STATE_MAXIMIZED_HORZ = XInternAtom(xdpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
    A_NET_WM_STATE_FULLSCREEN = XInternAtom(xdpy, "_NET_WM_STATE_FULLSCREEN", False);
    A_NET_ACTIVE_WINDOW = XInternAtom(xdpy, "_NET_ACTIVE_WINDOW", False);
    A_NET_CLOSE_WINDOW = XInternAtom(xdpy, "_NET_CLOSE_WINDOW", False);
    A_NET_WM_WINDOW_TYPE = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE", False);
    A_NET_WM_WINDOW_TYPE_DOCK = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
    A_NET_WM_WINDOW_TYPE_DESKTOP = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
    A_NET_WM_PID = XInternAtom(xdpy, "_NET_WM_PID", False);
    XSelectInput(xdpy, xroot, PropertyChangeMask | SubstructureNotifyMask);
    x11_set_super_tap(on_super_tap);
    x11_set_super_down(on_super_down);
    x11_grab_super_keys();
}

static Window active_window(void)
{
    Atom type; int fmt; unsigned long count, rem; unsigned char *data = NULL;
    Window w = None;
    if (XGetWindowProperty(xdpy, xroot, A_NET_ACTIVE_WINDOW, 0, 1, False, XA_WINDOW,
                           &type, &fmt, &count, &rem, &data) == Success && data) {
        if (count > 0) w = *(Window *)data;
        XFree(data);
    }
    return w;
}

static void refresh_toplevels(void)
{
    if (!xdpy) return;
    Atom type; int fmt; unsigned long count, rem; unsigned char *data = NULL;
    Atom prop = A_NET_CLIENT_LIST_STACKING;
    if (XGetWindowProperty(xdpy, xroot, prop, 0, 1024, False, XA_WINDOW,
                           &type, &fmt, &count, &rem, &data) != Success || !data) {
        if (data) XFree(data);
        data = NULL;
        if (XGetWindowProperty(xdpy, xroot, A_NET_CLIENT_LIST, 0, 1024, False, XA_WINDOW,
                               &type, &fmt, &count, &rem, &data) != Success || !data) {
            if (data) XFree(data);
            return;
        }
    }
    Window *wins = (Window *)data;
    Window active = active_window();
    // mark missing
    for (Toplevel *t = toplevels; t; t = t->next) t->ready = false;
    for (unsigned long i = 0; i < count; i++) {
        Window w = wins[i];
        if (!is_normal_window(w)) continue;
        XWindowAttributes attrs;
        if (!XGetWindowAttributes(xdpy, w, &attrs)) continue;
        if (attrs.override_redirect) continue;
        Toplevel *t = find_by_handle(w);
        bool is_new = !t;
        if (!t) {
            t = calloc(1, sizeof *t);
            t->handle = (void *)(uintptr_t)w;
            t->uid = ++uid_counter;
            Toplevel **pp = &toplevels; while (*pp) pp = &(*pp)->next; *pp = t;
        }
        get_window_title(w, t->title, sizeof t->title);
        get_window_class(w, t->app_id, sizeof t->app_id);
        bool was_active = t->activated;
        get_window_state(w, &t->maximized, &t->minimized, &t->fullscreen);
        t->activated = (active == w);
        if (t->activated && !was_active) t->focus_seq = ++focus_counter;
        if (is_new && !t->maximized && !t->fullscreen) {
            ShellOutput out;
            if (shell_launch_output_info(&out) && is_launchable_window(w)) {
                Window transient = None;
                bool has_transient = XGetTransientForHint(xdpy, w, &transient) && transient != None;
                if (!has_transient) {
                    XWindowAttributes a;
                    if (XGetWindowAttributes(xdpy, w, &a)) {
                        int wx = a.x, wy = a.y; Window ch;
                        XTranslateCoordinates(xdpy, w, xroot, 0, 0, &wx, &wy, &ch);
                        int cx = wx + a.width / 2, cy = wy + a.height / 2;
                        if (!(cx >= out.x && cx < out.x + out.w && cy >= out.y && cy < out.y + out.h)) {
                            int nx = out.x + (out.w - a.width) / 2;
                            int ny = out.y + (out.h - a.height) / 2;
                            if (ny < out.y + 24) ny = out.y + 24;
                            XMoveWindow(xdpy, w, nx, ny);
                        }
                        shell_consume_launch();
                    }
                }
            }
        }
        t->ready = true;
    }
    XFree(data);
    // remove gone
    bool removed = false;
    for (Toplevel **pp = &toplevels; *pp;) {
        if (!(*pp)->ready) { Toplevel *dead = *pp; *pp = dead->next; free(dead); removed = true; }
        else pp = &(*pp)->next;
    }
    if (removed || count > 0) changed();
}

static void x11_activate_window(Window w)
{
    XEvent ev = {0};
    ev.xclient.type = ClientMessage; ev.xclient.window = w;
    ev.xclient.message_type = A_NET_ACTIVE_WINDOW; ev.xclient.format = 32;
    ev.xclient.data.l[0] = 1; ev.xclient.data.l[1] = CurrentTime; ev.xclient.data.l[2] = 0;
    XSendEvent(xdpy, xroot, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XMapRaised(xdpy, w);
    XFlush(xdpy);
}

void x11_toplevel_activate(Toplevel *t)
{
    if (!t || !xdpy) return;
    if (t->minimized) {
        XEvent ev = {0};
        ev.xclient.type = ClientMessage; ev.xclient.window = (Window)(uintptr_t)t->handle;
        ev.xclient.message_type = A_NET_WM_STATE; ev.xclient.format = 32;
        ev.xclient.data.l[0] = 0; // remove
        ev.xclient.data.l[1] = A_NET_WM_STATE_HIDDEN;
        ev.xclient.data.l[3] = 1;
        XSendEvent(xdpy, xroot, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    }
    x11_activate_window((Window)(uintptr_t)t->handle);
}

void x11_toplevel_minimize(Toplevel *t)
{
    if (!t || !xdpy) return;
    XIconifyWindow(xdpy, (Window)(uintptr_t)t->handle, DefaultScreen(xdpy));
    XFlush(xdpy);
}

void x11_toplevel_close(Toplevel *t)
{
    if (!t || !xdpy) return;
    XEvent ev = {0};
    ev.xclient.type = ClientMessage; ev.xclient.window = (Window)(uintptr_t)t->handle;
    ev.xclient.message_type = A_NET_CLOSE_WINDOW; ev.xclient.format = 32;
    ev.xclient.data.l[0] = CurrentTime; ev.xclient.data.l[1] = 1;
    XSendEvent(xdpy, xroot, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(xdpy);
}

Toplevel *x11_toplevel_by_uid(int uid)
{
    for (Toplevel *t = toplevels; t; t = t->next) if (t->uid == uid) return t;
    return NULL;
}

Toplevel *x11_toplevel_last_focused(void)
{
    // refresh state on demand
    refresh_toplevels();
    Toplevel *best = NULL;
    for (Toplevel *t = toplevels; t; t = t->next)
        if (!t->minimized && (!best || t->focus_seq > best->focus_seq)) best = t;
    return best;
}

bool x11_toplevel_fullscreen_focused(void)
{
    for (Toplevel *t = toplevels; t; t = t->next)
        if (t->activated && t->fullscreen && !t->minimized) return true;
    return false;
}

bool x11_toplevel_fullscreen_on_output(struct wl_output *output)
{
    ShellOutput out;
    if (!shell_output_for(output, &out)) {
        for (Toplevel *t = toplevels; t; t = t->next)
            if (t->fullscreen && !t->minimized) return true;
        return false;
    }
    for (Toplevel *t = toplevels; t; t = t->next) {
        if (!t->fullscreen || t->minimized) continue;
        Window w = (Window)(uintptr_t)t->handle;
        XWindowAttributes a;
        if (!xdpy || !XGetWindowAttributes(xdpy, w, &a)) continue;
        int wx = a.x, wy = a.y;
        Window child;
        if (XTranslateCoordinates(xdpy, w, DefaultRootWindow(xdpy), 0, 0, &wx, &wy, &child)) {}
        int cx = wx + a.width / 2;
        int cy = wy + a.height / 2;
        if (cx >= out.x && cx < out.x + out.w && cy >= out.y && cy < out.y + out.h) return true;
    }
    return false;
}

static void minimize_except(Toplevel *keep)
{
    free(shown_desktop);
    int n = 0; for (Toplevel *t = toplevels; t; t = t->next) n++;
    shown_desktop = calloc(n ? n : 1, sizeof *shown_desktop);
    nshown = 0;
    Toplevel *last = x11_toplevel_last_focused();
    for (Toplevel *t = toplevels; t; t = t->next)
        if (!t->minimized && t != last && t != keep) { shown_desktop[nshown++] = t->uid; x11_toplevel_minimize(t); }
    if (last && last != keep) { shown_desktop[nshown++] = last->uid; x11_toplevel_minimize(last); }
}

static bool any_visible(const Toplevel *except)
{
    for (Toplevel *t = toplevels; t; t = t->next) if (!t->minimized && t != except) return true;
    return false;
}

void x11_toplevel_restore_all(void)
{
    int back = 0;
    for (int i = 0; i < nshown; i++) { Toplevel *t = x11_toplevel_by_uid(shown_desktop[i]); if (t) x11_toplevel_activate(t), back++; }
    nshown = 0;
    if (back) return;
    for (Toplevel *t = toplevels; t; t = t->next) if (t->minimized) x11_toplevel_activate(t);
}

void x11_toplevel_minimize_active(void)
{
    refresh_toplevels();
    for (Toplevel *t = toplevels; t; t = t->next) if (t->activated && !t->minimized) { x11_toplevel_minimize(t); return; }
}

void x11_toplevel_minimize_all(void) { refresh_toplevels(); if (any_visible(NULL)) minimize_except(NULL); }

void x11_toplevel_minimize_others(void)
{
    refresh_toplevels();
    Toplevel *keep = x11_toplevel_last_focused();
    if (any_visible(keep)) minimize_except(keep);
    else { x11_toplevel_restore_all(); if (keep) x11_toplevel_activate(keep); }
}

void x11_toplevel_show_desktop(void)
{
    refresh_toplevels();
    if (any_visible(NULL)) minimize_except(NULL);
    else x11_toplevel_restore_all();
}


void x11_toplevel_tick(void)
{
    static double next;
    double now = now_s();
    if (now < next) return;
    next = now + 0.25;
    refresh_toplevels();
}
