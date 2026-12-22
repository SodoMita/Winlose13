#ifndef WINLOSE_SHELL_H
#define WINLOSE_SHELL_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "../apps.h"
#include "../config.h"
#include "../gfx.h"
#include "../layout.h"
#include "../sys.h"
#include "../ui.h"
#include "../util.h"
#include "../wl.h"

/* ---- windows (wlr-foreign-toplevel-management) ---- */
typedef struct Toplevel {
    struct zwlr_foreign_toplevel_handle_v1 *handle;
    char title[256];
    char app_id[128];
    bool maximized, minimized, activated, fullscreen, ready;
    uint64_t focus_seq;
    int uid;
    struct Toplevel *next;
} Toplevel;

extern Toplevel *toplevels;
void toplevel_bind(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver);
void toplevel_activate(Toplevel *t);
void toplevel_minimize(Toplevel *t);
void toplevel_close(Toplevel *t);
Toplevel *toplevel_by_uid(int uid);
Toplevel *toplevel_last_focused(void);
bool toplevel_fullscreen_focused(void);
void toplevel_show_desktop(void);

/* ---- wallpaper ---- */
void wallpaper_load(int screen_w, int screen_h, int scale);
void wallpaper_draw(int width, int height);
float wallpaper_luma(void); // 0..1 brightness behind the desktop icons
extern int screen_width, screen_height;   // logical size of the primary output

/* ---- desktop ---- */
void desktop_add_output(struct wl_output *output);
void desktop_refresh(void);
void desktop_redraw(void);
void desktop_tick(void);    // notices changes in ~/Desktop

/* ---- taskbar ---- */
#define TASKBAR_SURFACE_H 112 // the bar plus room for its tooltips
#define TASKBAR_H 48          // a full-width bar, as on Windows 11
// Screen height the taskbar keeps to itself.
#define TASKBAR_ZONE (cfg.floating_taskbar ? 62 : TASKBAR_H)
void taskbar_init(void);
void taskbar_redraw(void);
void taskbar_recreate(void);
float taskbar_anchor_x(const char *which); // screen x of "start", "tray", "widgets", "clock"

/* ---- popups ---- */
typedef enum {
    POP_NONE, POP_START, POP_SEARCH, POP_QUICK, POP_CENTER, POP_WIDGETS, POP_MENU, POP_TASKVIEW, POP_SNAP
} PopupKind;

typedef struct {
    void (*open)(void);
    void (*draw)(Win *w, Ui *u, float t);
    void (*click)(Ui *u, const Hit *h, const Event *e);
    bool (*key)(const Event *e);
    void (*scroll)(const Event *e);
    void (*drag)(const Hit *h, const Event *e);
    void (*context)(Ui *u, const Hit *h, const Event *e);
} PopupClass;

extern const PopupClass start_popup, quick_popup, center_popup, widgets_popup, menu_popup, taskview_popup,
    snap_popup;

#define ID_PANEL 1          // background of a popup panel: clicks inside keep it open

// The frosted, shadowed panel of a flyout.
static inline Decor panel_decor(float radius)
{
    return (Decor){ .radius = radius, .shadow = 30, .shadow_dy = 10, .glass = 1, .hit = ID_PANEL };
}

PopupKind popup_kind(void);
void popup_open(PopupKind kind);
void popup_toggle(PopupKind kind);
void popup_close(void);
void popup_redraw(void);

/* ---- menus ---- */
typedef void (*MenuAction)(int id);
void menu_show(float x, float y, const MenuItem *items, int n, MenuAction action);

/* ---- start menu ---- */
void start_set_search_mode(bool search);

/* ---- toasts & notifications ---- */
typedef struct {
    uint32_t id;
    char app[64];
    char summary[160];
    char body[512];
    char icon[256];
    long long time;       // unix seconds
    double expire;        // monotonic seconds, 0 = never
    bool toast;           // still shown as a toast
    bool has_default;
    double born;          // monotonic seconds, for the slide-in
    int ms;               // how long the toast stays
    bool urgent;          // shows even over a full-screen window
} Note;

#define MAX_NOTES 40
extern Note notes[MAX_NOTES];
extern int nnotes;
uint32_t note_add(uint32_t replaces, const char *app, const char *icon, const char *summary, const char *body,
                  int timeout_ms, bool has_default, bool urgent);
void note_remove(uint32_t id, int reason);
void note_clear(void);
void toasts_update(void);
void toasts_tick(void);
void note_draw_icon(const Note *n, float x, float y, float size);
void lay_note_icon(const Note *n, float size);
void lay_note_body(const Note *n, float height);

/* ---- notification daemon ---- */
void notifyd_init(void);
int notifyd_fd(void);
void notifyd_pump(void);
void notifyd_closed(uint32_t id, uint32_t reason);
void notifyd_action(uint32_t id, const char *key);

/* ---- snapping ---- */
void snap_bind(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver);
void snap_apply(int region, int toplevel_uid);
void snap_tick(void);
bool snap_pending(void);

/* ---- misc ---- */
void shell_reload(void);
void shell_redraw_all(void);
void shell_power(const char *action);   // lock, sleep, restart, shutdown, signout
bool shell_power_available(const char *action);
void shell_command(const char *line);
void shell_launch(const char *id);
void shell_open_path(const char *path);
void theme_write_labwc(void);

#endif
