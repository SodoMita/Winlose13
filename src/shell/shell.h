#ifndef WINLOSE_SHELL_H
#define WINLOSE_SHELL_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "../format.h"
#include "../i18n.h"
#include "../ime.h"
#include "../apps.h"
#include "../config.h"
#include "../gfx.h"
#include "../icons.h"
#include "../layout.h"
#include "../sys.h"
#include "../ui.h"
#include "../util.h"
#include "../wl.h"

/* ---- windows (toplevel management) ---- */
typedef struct Toplevel {
    void *handle; // backend handle: foreign-toplevel handle or X11 Window id
    char title[256];
    char app_id[128];
    bool maximized, minimized, activated, fullscreen, ready;
    uint64_t focus_seq;
    int uid;
    struct wl_output *output; // last reported output
    struct Toplevel *next;
} Toplevel;

extern Toplevel *toplevels;
void toplevel_bind(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver);
void toplevel_init_x11(void);
void toplevel_activate(Toplevel *t);
void toplevel_minimize(Toplevel *t);
void toplevel_close(Toplevel *t);
Toplevel *toplevel_by_uid(int uid);
Toplevel *toplevel_last_focused(void);
bool toplevel_fullscreen_focused(void);
bool toplevel_fullscreen_on_output(struct wl_output *output);
void toplevel_show_desktop(void);
void toplevel_minimize_active(void);
void toplevel_minimize_all(void);
void toplevel_minimize_others(void);
void toplevel_restore_all(void);

/* ---- wallpaper ---- */
typedef struct Wallpaper {
    Texture2D full;
    Texture2D blurred;
    char path[700];
    char mode[16];
    int w, h;
    float icon_luma;
} Wallpaper;
void wallpaper_load(Wallpaper *wp, int screen_w, int screen_h, int scale, const char *output_name, bool primary);
void wallpaper_draw(const Wallpaper *wp, int width, int height);
void wallpaper_unload(Wallpaper *wp);
float wallpaper_luma(void); // 0..1 brightness behind the desktop icons (primary)
extern int screen_width, screen_height;   // logical size of the primary output

// Output helpers (multi-display).
typedef struct {
    struct wl_output *handle;
    int x, y, w, h, scale;
    bool primary;
    char name[64];
} ShellOutput;
int shell_outputs(ShellOutput *out, int max);
bool shell_output_at(int px, int py, ShellOutput *out); // output containing point (global logical coords)
bool shell_output_primary(ShellOutput *out);
bool shell_output_for(struct wl_output *handle, ShellOutput *out);
void shell_set_active_output(struct wl_output *handle);
struct wl_output *shell_active_output(void);
bool shell_active_output_info(ShellOutput *out);
void shell_note_launch(void);
bool shell_launch_output_info(ShellOutput *out);
void shell_consume_launch(void);

/* ---- desktop ---- */
void desktop_add_output(struct wl_output *output);
void desktop_remove_all(void);
void desktop_refresh(void);
void desktop_redraw(void);
void desktop_tick(void);    // applies queued filesystem and clipboard events
int desktop_fd(void);
void desktop_pump(void);

/* ---- taskbar ---- */
#define TASKBAR_SURFACE_H 112 // the bar plus room for its tooltips
#define TASKBAR_H 48          // a full-width bar, as on Windows 11
// Screen height the taskbar keeps to itself.
#define TASKBAR_ZONE (cfg.floating_taskbar ? 62 : TASKBAR_H)
void taskbar_init(void);
void taskbar_redraw(void);
void taskbar_recreate(void);
void taskbar_add_output(struct wl_output *output);
void taskbar_remove_output(struct wl_output *output);
void taskbar_activate(int n);             // Win+n: the n-th taskbar app, from 1
void taskbar_new_window(int n);           // Win+Shift+n
void taskbar_quicklink(void);             // the Win+X menu
bool taskbar_pinned(const App *a);
void taskbar_pin(const App *a, bool pin);

/* ---- taskbar previews ---- */
void preview_over(const char *key, const int *uids, int n, float center_x, struct wl_output *output); // the pointer is on a button
void preview_off(void);                                                    // it left the buttons
void preview_hide(void);
bool preview_visible(void);
void preview_redraw(void);
void preview_tick(void);
double preview_deadline(void);

/* ---- popups ---- */
typedef enum {
    POP_NONE, POP_START, POP_SEARCH, POP_QUICK, POP_CENTER, POP_CALENDAR, POP_WIDGETS, POP_MENU, POP_TASKVIEW, POP_SNAP, POP_RUN,
    POP_CLIPBOARD, POP_SECURITY, POP_ASSIST
} PopupKind;

typedef struct {
    void (*open)(void);
    void (*draw)(Win *w, Ui *u, float t);
    void (*click)(Ui *u, const Hit *h, const Event *e);
    bool (*key)(const Event *e);
    void (*scroll)(const Event *e);
    void (*drag)(const Hit *h, const Event *e);
    void (*context)(Ui *u, const Hit *h, const Event *e);
    void (*release)(Ui *u, const Event *e); // the left button came up (for dragging)
    void (*reveal)(const Hit *h);           // scroll keyboard focus into view
    int first_focus;                        // the id the first arrow key goes to
    // Tab moves between groups (ids by default). Negative groups sit outside
    // the scrolled content, such as a footer.
    int (*group)(int id);
    bool field_above; // Up from the top row goes back to a search box
    bool tab_each;    // Tab stops on every area, not once per group
    bool on_dark;     // the flyout is dark whatever the theme: a white focus ring
} PopupClass;

extern const PopupClass start_popup, quick_popup, center_popup, calendar_popup, widgets_popup, menu_popup, taskview_popup,
    snap_popup, run_popup, clipboard_popup, security_popup, assist_popup;

#define ID_PANEL 1          // background of a popup panel: clicks inside keep it open

// The frosted, shadowed panel of a flyout.
static inline Decor panel_decor(float radius)
{
    if (wl_is_x11()) {
        Color fill = T.panel;
        fill.a = 255;
        return (Decor){ .radius = radius, .fill = fill, .border = 1, .line = T.stroke, .hit = ID_PANEL };
    }
    return (Decor){ .radius = radius, .shadow = 30, .shadow_dy = 10, .glass = 1, .hit = ID_PANEL };
}

PopupKind popup_kind(void);
void popup_open(PopupKind kind);
void popup_toggle(PopupKind kind);
void popup_toggle_from_taskbar(PopupKind kind);
void popup_close(void);
void popup_focus_in(void);
void popup_focus_out(void);
void popup_win_arm(void);  // Win down, before the tap (X11 keyboard grab)
void popup_win_key(void);  // Win tap: aggressively open Start
void popup_tick(void);     // advance timed FSM states, call once per loop
bool popup_just_focus_closed(PopupKind kind);
void popup_redraw(void);
void popup_focus_hide(void);              // drop the keyboard focus ring
bool popup_focus(int *id, int *arg);      // what it is on, if shown
void popup_focus_set(int id, int arg);
void popup_fit_rect(Rectangle r); // shrink positioned popup surface to this output-local rect
struct wl_output *popup_output_handle(void);
void popup_open_on(PopupKind kind, struct wl_output *output);

/* ---- menus ---- */
typedef void (*MenuAction)(int id);
void menu_show(float x, float y, const MenuItem *items, int n, MenuAction action);
void popup_desktop_menu(float x, float y, const MenuItem *items, int n, MenuAction action); // takes no keyboard
void popup_key(const Event *e); // keys for that menu, from the desktop
void popup_menu_by_key(void); // a key opened the menu: light its first item

/* ---- start menu ---- */
void start_set_search_mode(bool search);
void start_tick(void);
double start_deadline(void);
void start_init(void); // starts listing the user's files
int start_fd(void);    // readable when a list is ready, or -1
void start_pump(void);

/* ---- the linked phone (KDE Connect) ---- */
#define PHONE_NOTES 4
typedef struct {
    char app[48], title[96], text[200];
} PhoneNote;
typedef struct {
    bool known;    // a query has finished
    char id[64];   // empty: none paired
    char name[96];
    bool reachable, charging;
    int battery;   // percent, or -1
    PhoneNote notes[PHONE_NOTES];
    int nnotes;
} Phone;
extern Phone phone;
enum { PHONE_RING, PHONE_MESSAGES, PHONE_CLIPBOARD, PHONE_APP };
bool phone_available(void);
void phone_refresh(void); // ask winlose-phone, in the background
void phone_tick(void);    // ask again when the answer is old
double phone_deadline(void);
int phone_fd(void);       // to poll, or -1
void phone_pump(void);
void phone_do(int action);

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
int toasts_timeout(void);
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
double snap_deadline(void);
void snap_layout(int uid, int layout, int zone); // snap, then Snap Assist for the rest

/* ---- snap assist and window previews ---- */
void assist_start(int uid, const int *zones, int n); // uid is in place; offer windows for zones
void assist_drag(int uid, int width);                // uid was dragged to a side
void assist_pointer(const Event *e);
void assist_tick(void);
double assist_deadline(void);
void window_preview(const Toplevel *t, Rectangle r, float radius);
const char *window_title(const Toplevel *t);
void keys_type(char letter, bool ctrl, bool shift, bool super, bool alt); // through a virtual keyboard

/* ---- clipboard history (Win+V) ---- */
void clipboard_bind(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver);
void clipboard_init(void);
int clipboard_fd(void); // a selection being read, or -1
void clipboard_pump(void);
void clipboard_tick(void);
double clipboard_deadline(void);
double x11_clipboard_deadline(void);

/* ---- misc ---- */
void shell_reload(void);
void shell_redraw_all(void);
void shell_power(const char *action);   // lock, sleep, restart, shutdown, signout, restart-shell
bool shell_power_available(const char *action);
void shell_command(const char *line);
void shell_launch(const char *id);
void shell_open_path(const char *path);
void theme_write_labwc(void);


/* ---- X11 shell implementations (selected at runtime) ---- */
void x11_toplevel_init(void);
void x11_toplevel_activate(Toplevel *t);
void x11_toplevel_minimize(Toplevel *t);
void x11_toplevel_close(Toplevel *t);
Toplevel *x11_toplevel_by_uid(int uid);
Toplevel *x11_toplevel_last_focused(void);
bool x11_toplevel_fullscreen_focused(void);
bool x11_toplevel_fullscreen_on_output(struct wl_output *output);
void x11_toplevel_restore_all(void);
void x11_toplevel_minimize_active(void);
void x11_toplevel_minimize_all(void);
void x11_toplevel_minimize_others(void);
void x11_toplevel_show_desktop(void);
void x11_keys_type(char letter, bool ctrl, bool shift, bool super, bool alt);
void x11_snap_apply(int zone, int uid);
double x11_snap_deadline(void);
void x11_snap_tick(void);
void x11_snap_layout(int uid, int l, int k);
void x11_open_snap(void);
void x11_draw_snap(Win *w, Ui *u, float t);
void x11_click_snap(Ui *u, const Hit *h, const Event *e);
bool x11_key_snap(const Event *e);
void x11_clipboard_init(void);
int x11_clipboard_fd(void);
void x11_clipboard_pump(void);

void x11_clipboard_tick(void);
void x11_open_clipboard(void);
void x11_draw_clipboard(Win *w, Ui *u, float t);
void x11_click_clipboard(Ui *u, const Hit *h, const Event *e);
bool x11_key_clipboard(const Event *e);

#endif
