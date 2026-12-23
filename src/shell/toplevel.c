#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shell.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

Toplevel *toplevels;
static struct zwlr_foreign_toplevel_manager_v1 *manager;
static uint64_t focus_counter;
static int uid_counter;
static int *shown_desktop;
static int nshown;

static void changed(void)
{
    taskbar_redraw();
    toasts_update();
    preview_redraw();
    if (popup_kind() == POP_TASKVIEW || popup_kind() == POP_ASSIST) popup_redraw();
}

static void h_title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *title)
{
    str_copy(((Toplevel *)d)->title, sizeof((Toplevel *)d)->title, title);
}
static void h_app_id(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *app_id)
{
    str_copy(((Toplevel *)d)->app_id, sizeof((Toplevel *)d)->app_id, app_id);
}
static void h_output_enter(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o)
{
    ((Toplevel *)d)->output = o;
}
static void h_output_leave(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o)
{
    Toplevel *t = d;
    if (t->output == o) t->output = NULL;
}
static void h_state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *state)
{
    Toplevel *t = d;
    bool was_active = t->activated;
    t->maximized = t->minimized = t->activated = t->fullscreen = false;
    uint32_t *s;
    wl_array_for_each(s, state) {
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED) t->maximized = true;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) t->minimized = true;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) t->activated = true;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN) t->fullscreen = true;
    }
    if (t->activated && !was_active) t->focus_seq = ++focus_counter;
}
static void h_done(void *d, struct zwlr_foreign_toplevel_handle_v1 *h)
{
    Toplevel *t = d;
    // A new window (from a hotkey, say) must not open behind a flyout.
    if (!t->ready && popup_kind() != POP_NONE) popup_close();
    t->ready = true;
    changed();
}
static void h_closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h)
{
    Toplevel *t = d;
    for (Toplevel **pp = &toplevels; *pp; pp = &(*pp)->next)
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    zwlr_foreign_toplevel_handle_v1_destroy(h);
    free(t);
    changed();
}
static void h_parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h,
                     struct zwlr_foreign_toplevel_handle_v1 *parent) {}

static const struct zwlr_foreign_toplevel_handle_v1_listener handle_listener = {
    .title = h_title, .app_id = h_app_id, .output_enter = h_output_enter, .output_leave = h_output_leave,
    .state = h_state, .done = h_done, .closed = h_closed, .parent = h_parent,
};

static void m_toplevel(void *d, struct zwlr_foreign_toplevel_manager_v1 *m,
                       struct zwlr_foreign_toplevel_handle_v1 *h)
{
    Toplevel *t = calloc(1, sizeof *t);
    t->handle = h;
    t->uid = ++uid_counter;
    Toplevel **pp = &toplevels;
    while (*pp) pp = &(*pp)->next; // keep creation order
    *pp = t;
    zwlr_foreign_toplevel_handle_v1_add_listener(h, &handle_listener, t);
}
static void m_finished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) { manager = NULL; }
static const struct zwlr_foreign_toplevel_manager_v1_listener manager_listener = {
    .toplevel = m_toplevel, .finished = m_finished,
};

void toplevel_bind(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    if (strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name) || manager) return;
    manager = wl_registry_bind(reg, name, &zwlr_foreign_toplevel_manager_v1_interface, ver < 3 ? ver : 3);
    zwlr_foreign_toplevel_manager_v1_add_listener(manager, &manager_listener, NULL);
}

void toplevel_activate(Toplevel *t) {
    if (wl_is_x11()) { x11_toplevel_activate(t); return; }
    if (t->minimized) zwlr_foreign_toplevel_handle_v1_unset_minimized(t->handle);
    zwlr_foreign_toplevel_handle_v1_activate(t->handle, g_seat);
}
void toplevel_minimize(Toplevel *t) {
    if (wl_is_x11()) { x11_toplevel_minimize(t); return; } zwlr_foreign_toplevel_handle_v1_set_minimized(t->handle); }
void toplevel_close(Toplevel *t) {
    if (wl_is_x11()) { x11_toplevel_close(t); return; } zwlr_foreign_toplevel_handle_v1_close(t->handle); }

Toplevel *toplevel_by_uid(int uid) {
    if (wl_is_x11()) { return x11_toplevel_by_uid(uid);  }
    for (Toplevel *t = toplevels; t; t = t->next)
        if (t->uid == uid) return t;
    return NULL;
}

Toplevel *toplevel_last_focused(void) {
    if (wl_is_x11()) { return x11_toplevel_last_focused();  }
    Toplevel *best = NULL;
    for (Toplevel *t = toplevels; t; t = t->next)
        if (!t->minimized && (!best || t->focus_seq > best->focus_seq)) best = t;
    return best;
}

bool toplevel_fullscreen_focused(void) {
    if (wl_is_x11()) { return x11_toplevel_fullscreen_focused();  }
    for (Toplevel *t = toplevels; t; t = t->next)
        if (t->activated && t->fullscreen && !t->minimized) return true;
    return false;
}

bool toplevel_fullscreen_on_output(struct wl_output *output)
{
    if (wl_is_x11()) { return x11_toplevel_fullscreen_on_output(output); }
    for (Toplevel *t = toplevels; t; t = t->next) {
        if (!t->fullscreen || t->minimized) continue;
        if (!output || t->output == output || !t->output) return true;
    }
    return false;
}

// Minimises every window except keep (NULL: all of them), remembering which.
static void minimize_except(Toplevel *keep)
{
    free(shown_desktop);
    int n = 0;
    for (Toplevel *t = toplevels; t; t = t->next) n++;
    shown_desktop = calloc(n ? n : 1, sizeof *shown_desktop);
    nshown = 0;
    Toplevel *last = toplevel_last_focused();
    for (Toplevel *t = toplevels; t; t = t->next)
        if (!t->minimized && t != last && t != keep) {
            shown_desktop[nshown++] = t->uid;
            toplevel_minimize(t);
        }
    if (last && last != keep) { // restored last so it regains focus
        shown_desktop[nshown++] = last->uid;
        toplevel_minimize(last);
    }
}

static bool any_visible(const Toplevel *except)
{
    for (Toplevel *t = toplevels; t; t = t->next)
        if (!t->minimized && t != except) return true;
    return false;
}

// Brings back what minimising remembered, else every minimised window.
void toplevel_restore_all(void) {
    if (wl_is_x11()) { x11_toplevel_restore_all(); return; }
    int back = 0;
    for (int i = 0; i < nshown; i++) {
        Toplevel *t = toplevel_by_uid(shown_desktop[i]);
        if (t) toplevel_activate(t), back++;
    }
    nshown = 0;
    if (back) return;
    for (Toplevel *t = toplevels; t; t = t->next)
        if (t->minimized) toplevel_activate(t);
}

// The end of Win+Down, asked for by labwc's keybind.
void toplevel_minimize_active(void) {
    if (wl_is_x11()) { x11_toplevel_minimize_active(); return; }
    for (Toplevel *t = toplevels; t; t = t->next)
        if (t->activated && !t->minimized) {
            toplevel_minimize(t);
            return;
        }
}

void toplevel_minimize_all(void) {
    if (wl_is_x11()) { x11_toplevel_minimize_all(); return; }
    if (any_visible(NULL)) minimize_except(NULL);
}

// Win+Home: the others go, and come back when pressed again.
void toplevel_minimize_others(void) {
    if (wl_is_x11()) { x11_toplevel_minimize_others(); return; }
    Toplevel *keep = toplevel_last_focused();
    if (any_visible(keep)) minimize_except(keep);
    else {
        toplevel_restore_all();
        if (keep) toplevel_activate(keep);
    }
}

// Win+D: the first press minimises everything; the next brings it back.
void toplevel_show_desktop(void) {
    if (wl_is_x11()) { x11_toplevel_show_desktop(); return; }
    if (any_visible(NULL)) minimize_except(NULL);
    else toplevel_restore_all();
}


void toplevel_tick(void)
{
    if (wl_is_x11()) x11_toplevel_tick();
}
