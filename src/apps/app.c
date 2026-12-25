// Window, event loop, context menus and modal dialogs shared by the apps.
#define _GNU_SOURCE
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/inotify.h>
#include <unistd.h>

#include "../mimetypes.h"
#include "../thumbs.h"
#include "../fileclip.h"
#include "app.h"

enum { ID_MENU = 1, ID_OK, ID_CANCEL, ID_ALT, ID_SCRIM, ID_DIALOG };

static const AppDef *def;
Win *app_win;
static Ui ui;
static bool quit;

// Set while a key is handled: a menu it opens starts with its first item lit.
static bool from_key;
static int config_watch = -1, config_dir_watch = -1, config_parent_watch = -1;
static bool config_watch_setup, config_changed;
static char config_dir[700], config_name[128];

static struct {
    bool active;
    MenuItem items[20];
    char labels[20][160];
    int n;
    float x, y;
    Rectangle r;
    void (*action)(int);
} menu;

static struct {
    bool active, prompt, danger;
    char title[200], message[1200], ok[96], alt[96]; // translations are longer
    bool single; // only the OK button
    TextField field;
    void (*done_text)(const char *);
    void (*done)(void);
    void (*other)(void);
} dialog;

static int config_watch_fd(void)
{
    if (config_watch_setup) return config_watch;
    config_watch_setup = true;
    char path[700], parent[700];
    config_path(path, sizeof path);
    str_copy(config_dir, sizeof config_dir, path);
    char *slash = strrchr(config_dir, '/');
    if (!slash) return -1;
    str_copy(config_name, sizeof config_name, slash + 1);
    if (slash == config_dir) slash[1] = 0;
    else *slash = 0;
    str_copy(parent, sizeof parent, config_dir);
    slash = strrchr(parent, '/');
    if (slash == parent) slash[1] = 0;
    else if (slash) *slash = 0;
    else str_copy(parent, sizeof parent, ".");
    config_watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (config_watch < 0) {
        fprintf(stderr, "winlose-app: cannot initialize settings watcher\n");
        return -1;
    }
    uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF;
    config_dir_watch = inotify_add_watch(config_watch, config_dir, mask);
    config_parent_watch = inotify_add_watch(config_watch, parent, mask);
    if (config_dir_watch < 0 && config_parent_watch < 0) {
        fprintf(stderr, "winlose-app: cannot watch settings folder %s\n", config_dir);
        close(config_watch);
        config_watch = -1;
        return -1;
    }
    config_changed = true;
    return config_watch;
}

static void config_watch_pump(void)
{
    if (config_watch < 0) return;
    union {
        struct inotify_event align;
        char data[4096];
    } events;
    for (;;) {
        ssize_t n = read(config_watch, events.data, sizeof events.data);
        if (n > 0) {
            for (char *p = events.data; p < events.data + n;) {
                struct inotify_event *e = (struct inotify_event *)p;
                if (e->mask & IN_Q_OVERFLOW) config_changed = true;
                else if (e->wd == config_dir_watch && (e->mask & IN_IGNORED)) {
                    config_dir_watch = -1;
                    config_changed = true;
                } else if (e->wd == config_parent_watch && (e->mask & IN_IGNORED)) {
                    config_parent_watch = -1;
                    config_changed = true;
                } else if (e->wd == config_parent_watch && e->len && !strcmp(e->name, config_name)) {
                    config_dir_watch = inotify_add_watch(config_watch, config_dir,
                        IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF);
                    config_changed = true;
                } else if (e->wd == config_dir_watch &&
                           (!e->len || !strcmp(e->name, "settings.ini") || !strcmp(e->name, "icons.conf"))) {
                    config_changed = true;
                }
                p += sizeof *e + e->len;
            }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN) {
            fprintf(stderr, "winlose-app: settings folder watch failed\n");
            close(config_watch);
            config_watch = -1;
        }
        break;
    }
    if (config_dir_watch < 0 && config_parent_watch < 0) {
        fprintf(stderr, "winlose-app: settings folder watch is unavailable\n");
        close(config_watch);
        config_watch = -1;
    }
}

static int timeout_deadline(double deadline, double now)
{
    if (deadline <= 0) return -1;
    double ms = (deadline - now) * 1000;
    return ms <= 0 ? 0 : (int)ceil(ms);
}

void app_redraw(void) { win_redraw(app_win); }
void app_quit(void) { quit = true; }

void app_set_title(const char *title)
{
    if (app_win) win_set_title(app_win, title);
}

void app_menu(float x, float y, const MenuItem *items, int n, void (*action)(int))
{
    if (n > 20) n = 20;
    for (int i = 0; i < n; i++) {
        menu.items[i] = items[i];
        str_copy(menu.labels[i], sizeof menu.labels[i], items[i].label ? items[i].label : "");
        menu.items[i].label = menu.labels[i];
    }
    menu.n = n;
    menu.x = x;
    menu.y = y;
    menu.action = action;
    menu.active = true;
    for (int i = 0; from_key && i < n; i++) {
        if (items[i].separator || items[i].disabled) continue;
        ui.hover_id = ID_MENU;
        ui.hover_arg = items[i].id;
        break;
    }
    app_redraw();
}

static void dialog_finish(int choice);
static void request_close(void);

static void menu_choose(int id)
{
    void (*action)(int) = menu.action;
    menu.active = false;
    if (action) action(id);
}

static void key_event(Win *w, const Event *e)
{
    if (e->sym == XKB_KEY_F11) {
        win_set_fullscreen(w, !w->fullscreen);
        return;
    }
    if (dialog.active) {
        if (e->sym == XKB_KEY_Escape) dialog_finish(ID_CANCEL);
        else if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) dialog_finish(ID_OK);
        else if (dialog.prompt) tf_key(&dialog.field, e);
        app_redraw();
        return;
    }
    bool context = e->sym == XKB_KEY_Menu || (e->sym == XKB_KEY_F10 && (e->mods & MOD_SHIFT));
    if (menu.active) {
        if (e->sym == XKB_KEY_Escape || context) menu.active = false;
        else if (!def->menu_nav || !def->menu_nav(e)) {
            bool used;
            int id = menu_key(&ui, e, menu.items, menu.n, ID_MENU, &used);
            if (id) menu_choose(id);
        }
        app_redraw();
        return;
    }
    if (context && def->keyboard_menu && def->keyboard_menu(&ui)) app_redraw();
    else if (def->key && def->key(e)) app_redraw();
    else if ((e->mods & MOD_CTRL) && e->sym == XKB_KEY_w) request_close();
}

static void dialog_open(const char *title, const char *message, const char *ok, bool danger)
{
    memset(&dialog, 0, sizeof dialog);
    dialog.active = true;
    dialog.danger = danger;
    str_copy(dialog.title, sizeof dialog.title, title);
    str_copy(dialog.message, sizeof dialog.message, message);
    str_copy(dialog.ok, sizeof dialog.ok, ok);
    menu.active = false;
    app_redraw();
}

void app_prompt(const char *title, const char *initial, const char *ok, void (*done)(const char *))
{
    dialog_open(title, "", ok, false);
    dialog.prompt = true;
    dialog.done_text = done;
    tf_set(&dialog.field, initial);
    dialog.field.select_all = initial[0] != 0;
}

void app_prompt_select(int bytes)
{
    if (!dialog.prompt || bytes <= 0) return;
    dialog.field.select_all = false;
    dialog.field.sel_len = dialog.field.cursor = bytes;
}

void app_confirm(const char *title, const char *message, const char *ok, bool danger, void (*done)(void))
{
    dialog_open(title, message, ok, danger);
    dialog.done = done;
}

void app_confirm3(const char *title, const char *message, const char *ok, const char *alt, void (*done)(void),
                  void (*other)(void))
{
    dialog_open(title, message, ok, false);
    str_copy(dialog.alt, sizeof dialog.alt, alt);
    dialog.done = done;
    dialog.other = other;
}

void app_alert(const char *title, const char *message) { dialog_open(title, message, _("OK"), false); }

void app_notice(const char *title, const char *message, const char *ok, void (*done)(void))
{
    dialog_open(title, message, ok, false);
    dialog.done = done;
    dialog.single = true;
}

float app_command_width(const char *label, bool menu)
{
    return (label ? gfx_text_w(FW_REGULAR, 12.5f, label) + 40 : 32) + (menu ? 14 : 0);
}

void app_command(Ui *u, int id, const char *glyph, const char *label, bool menu, bool enabled)
{
    Color c = enabled ? T.text : T.text3;
    Decor bg = { .radius = 4, .hit = enabled ? id : 0, .fill = enabled && ui_hot(u, id, 0) ? T.subtle : BLANK };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(app_command_width(label, menu)), FIXED(30) }, .padding = { 8, 0, 0, 0 },
                               .childGap = 6, .childAlignment.y = CENTER_Y },
                   .custom = lay_decor(bg) }) {
        lay_glyph(glyph, 16, c);
        if (label) lay_text(FW_REGULAR, 12.5f, c, label);
        if (menu) lay_glyph("chevron-down", 8, T.text3);
    }
}

void app_symbol(const char *glyph, float size, Color tint)
{
    if (glyph[0] != '@') lay_glyph(glyph, size, tint);
    else if (glyph[1] == '/') lay_file(glyph + 1, true, size);
    else lay_appicon(glyph + 1, size);
}

void app_nav_item(Ui *u, float width, float height, int id, int arg, const char *glyph, const char *label,
                  bool selected, unsigned rgb)
{
    Color tint = !rgb ? T.text : T.dark ? gfx_mix(gfx_rgb(rgb), WHITE, 0.35f) : gfx_rgb(rgb);
    Decor bg = { .radius = 4, .hit = id, .arg = arg,
                 .fill = selected || ui_hot(u, id, arg) ? T.subtle : BLANK };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIXED(height) }, .padding = { label ? 13 : 0, label ? 6 : 0, 0, 0 },
                               .childGap = 11,
                               .childAlignment = { label ? CLAY_ALIGN_X_LEFT : CENTER_X, CENTER_Y } },
                   .custom = lay_decor(bg) }) {
        if (selected)
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(3), FIXED(16) },
                           .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .clipTo = CLAY_CLIP_TO_ATTACHED_PARENT,
                                         .attachPoints = { CLAY_ATTACH_POINT_LEFT_CENTER,
                                                           CLAY_ATTACH_POINT_LEFT_CENTER } },
                           .custom = lay_decor((Decor){ .radius = 1.5f, .fill = T.accent }) }) {}
        app_symbol(glyph, 16, tint);
        if (label) lay_label(FW_REGULAR, 14, T.text, label);
    }
}

static void dialog_finish(int choice) // ID_OK, ID_ALT or ID_CANCEL
{
    dialog.active = false;
    char text[1024];
    str_copy(text, sizeof text, dialog.field.text);
    void (*done)(void) = dialog.done, (*other)(void) = dialog.other;
    void (*done_text)(const char *) = dialog.done_text;
    bool prompt = dialog.prompt;
    app_redraw();
    if (choice == ID_OK) {
        if (prompt && done_text && text[0]) done_text(text);
        else if (done) done();
    } else if (choice == ID_ALT && other)
        other();
}

static void paint_message(Rectangle r, const void *data)
{
    gfx_text_wrap(FW_REGULAR, 13, r.x, r.y, r.width, *(const int *)data, T.text2, dialog.message);
}

static void dialog_buttons(float bw)
{
    bool alert = dialog.single || (!dialog.done && !dialog.done_text);
    if (dialog.danger) {
        Color red = ui_hot(&ui, ID_OK, 0) ? gfx_mix(T.danger, WHITE, 0.1f) : T.danger;
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(bw), FIXED(34) }, .childAlignment.y = CENTER_Y },
                       .custom = lay_decor((Decor){ .radius = 7, .fill = red, .hit = ID_OK }) }) {
            lay_label_center(FW_MEDIUM, 13, WHITE, dialog.ok);
        }
    } else
        lay_button(bw, 34, ID_OK, 0, dialog.ok, NULL, true);
    if (dialog.alt[0]) lay_button(bw, 34, ID_ALT, 0, dialog.alt, NULL, false);
    if (!alert) lay_button(bw, 34, ID_CANCEL, 0, _("Cancel"), NULL, false);
}

static void draw_dialog(Win *w)
{
    float W = (float)w->width, H = (float)w->height;
    float pw = fminf(420, W - 24);
    // A short window shows fewer lines of the message rather than losing the buttons.
    int room = (int)((H - 16 - 136) / 18.2f), max_lines = room < 1 ? 1 : room > 8 ? 8 : room;
    int lines = dialog.message[0]
                    ? gfx_text_wrap(FW_REGULAR, 13, 0, 0, pw - 48, max_lines, BLANK, dialog.message)
                    : 0;
    float ph = 60 + (dialog.prompt ? 50 : lines * 18.2f + 8) + 68;
    bool alert = dialog.single || (!dialog.done && !dialog.done_text);
    int nbuttons = alert ? 1 : dialog.alt[0] ? 3 : 2;
    float bw = (pw - 48 - (nbuttons - 1) * 8) / (alert ? 2 : nbuttons);

    lay_begin(&ui, W, H);
    Decor scrim = { .fill = gfx_rgba(0x000000, T.dark ? 120 : 70), .hit = ID_SCRIM };
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(H) }, .custom = lay_decor(scrim) }) {}
    Decor panel = { .radius = 12, .shadow = 30, .shadow_dy = 10, .fill = T.dark ? gfx_rgb(0x2B2B2B) : WHITE,
                    .border = 1, .line = T.stroke_strong, .hit = ID_DIALOG };
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) }, .padding = { 24, 24, 22, 0 } },
                   .floating = AT(roundf((W - pw) / 2), roundf((H - ph) / 2)), .custom = lay_decor(panel) }) {
        lay_label(FW_SEMIBOLD, 17, T.text, dialog.title);
        if (dialog.prompt) {
            lay_space(FIXED(0), FIXED(19));
            lay_field(pw - 48, 34, ID_DIALOG, // the panel's id: clicks stay inert
                      (LayField){ .field = &dialog.field, .placeholder = "", .focused = true, .size = 13.5f, .pad = 10 });
        } else if (lines) {
            lay_space(FIXED(0), FIXED(17));
            lay_paint(FIXED(pw - 48), FIXED(lines * 18.2f), paint_message, &max_lines, sizeof max_lines);
        }
        Decor foot = { .radius = 11, .fill = T.dark ? gfx_rgb(0x202020) : gfx_rgb(0xF3F3F3) };
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(pw - 2), FIXED(61) }, .padding = { 23, 23, 14, 0 }, .childGap = 8,
                                   .childAlignment.x = CLAY_ALIGN_X_RIGHT },
                       .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .offset = { 1, -1 },
                                     .attachPoints = { CLAY_ATTACH_POINT_LEFT_BOTTOM, CLAY_ATTACH_POINT_LEFT_BOTTOM } },
                       .custom = lay_decor(foot) }) {
            dialog_buttons(bw);
        }
    }
    lay_end();
}

static void draw(Win *w)
{
    ui_reset(&ui);
    gfx_fill((Rectangle){ 0, 0, (float)w->width, (float)w->height }, T.window);
    def->draw(w, &ui);
    if (dialog.active) draw_dialog(w);
    if (menu.active) {
        float mw = menu_width(menu.items, menu.n), mh = fminf(menu_height(menu.items, menu.n), w->height - 8);
        float x = fminf(menu.x, w->width - mw - 4), y = menu.y + mh > w->height - 4 ? menu.y - mh : menu.y;
        menu.r = (Rectangle){ roundf(fmaxf(4, x)), roundf(fmaxf(4, y)), mw, mh };
        gfx_shadow(menu.r, 10, 18, 6, T.shadow);
        gfx_rect(menu.r, 10, T.dark ? gfx_rgb(0x2C2C2C) : gfx_rgb(0xF9F9F9));
        ui_hit(&ui, menu.r, ID_DIALOG, 0);
        menu_draw(&ui, menu.r, menu.items, menu.n, ID_MENU, 0);
    }
}

static void request_close(void)
{
    if (!def->close || def->close()) quit = true;
}

static void event(Win *w, const Event *e)
{
    if (e->type == EV_CONFIGURE || e->type == EV_FOCUS_IN || e->type == EV_FOCUS_OUT) {
        app_redraw();
        return;
    }
    if (e->type == EV_CLOSE) {
        request_close();
        app_redraw();
        return;
    }
    if (e->type == EV_KEY) {
        from_key = true;
        key_event(w, e);
        from_key = false;
        return;
    }
    if (e->type == EV_SCROLL) {
        if (!menu.active && !dialog.active && def->scroll) {
            def->scroll(e);
            app_redraw();
        }
        return;
    }

    Hit h;
    UiResult r = ui_input(&ui, e, &h);
    if (e->type == EV_RELEASE && e->button == MOUSE_BTN_LEFT && def->release && !menu.active && !dialog.active &&
        def->release(&ui, e)) {
        app_redraw();
        return;
    }
    if (r == UI_NONE) return;
    app_redraw();
    if (menu.active) {
        if (r == UI_CLICK && h.id == ID_MENU) {
            menu_choose(h.arg);
        } else if ((r == UI_PRESS || r == UI_CONTEXT) && !CheckCollisionPointRec((Vector2){ e->x, e->y }, menu.r)) {
            menu.active = false;
            ui.pressing = false;
        }
        return;
    }
    if (dialog.active) {
        if (r == UI_CLICK && (h.id == ID_OK || h.id == ID_CANCEL || h.id == ID_ALT)) dialog_finish(h.id);
        return;
    }
    switch (r) {
    case UI_PRESS:
        if (def->press) def->press(&ui, &h, e);
        if (def->drag && h.id) def->drag(&h, e);
        break;
    case UI_DRAG:
        if (def->drag) def->drag(&h, e);
        break;
    case UI_CLICK:
        if (def->click) def->click(&ui, &h, e);
        break;
    case UI_CONTEXT:
        if (def->context) def->context(&ui, &h, e);
        break;
    default: break;
    }
}

// Windows 11 apps reopen at the size they were closed at.
static void window_state(const char *name, int *w, int *h, bool *maximized, bool save)
{
    char dir[700], path[800];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_state_home());
    snprintf(path, sizeof path, "%s/window-%s", dir, name);
    if (save) {
        mkdir_p(dir);
        FILE *f = fopen(path, "w");
        if (!f) return;
        fprintf(f, "%d %d %d\n", *w, *h, *maximized);
        fclose(f);
        return;
    }
    FILE *f = fopen(path, "r");
    if (!f) return;
    int sw, sh, max;
    if (fscanf(f, "%d %d %d", &sw, &sh, &max) == 3 && sw >= 320 && sh >= 240 && sw <= 16384 && sh <= 16384) {
        *w = sw;
        *h = sh;
        *maximized = max != 0;
    }
    fclose(f);
}

static int app_run(const AppDef *d, int argc, char **argv)
{
    SetTraceLogLevel(LOG_ERROR);
    config_load();
    i18n_init();
    long long seen = config_stamp();
    if (!wl_connect(NULL)) return 1;
    gfx_init();
    theme_set(cfg.dark, config_accent());
    def = d;
    char id[64];
    snprintf(id, sizeof id, "winlose-%s", d->shares ? d->shares : d->name);
    int float_w = d->width, float_h = d->height;
    bool maximized = false;
    if (!d->shares) window_state(d->name, &float_w, &float_h, &maximized, false);
    app_win = win_toplevel(id, _(d->title), float_w, float_h, d->shares ? d->shares : d->name);
    if (maximized) win_set_maximized(app_win, true);
    app_win->draw = draw;
    app_win->event = event;
    if (d->init) d->init(argc, argv);

    double ticked = now_s(), checked = ticked;
    long long clip_seen = fileclip_stamp();
    while (!quit) {
        int config = config_watch_fd();
        double now = now_s();
        double tick_deadline = app_win->activated && d->tick_deadline ? d->tick_deadline() : 0;
        int timeout = -1;
        if (app_win->activated) {
            if (d->tick_deadline) timeout = timeout_deadline(tick_deadline, now);
            else if (d->tick) timeout = 500;
            if (config_changed) timeout = 0;
            if (config < 0 && (timeout < 0 || timeout > 5000)) timeout = 5000;
        }
        struct pollfd fds[3];
        int nfds = 0;
        int clip_index = -1, app_index = -1, config_index = -1;
        if (app_win->activated && config >= 0) {
            config_index = nfds;
            fds[nfds++] = (struct pollfd){ .fd = config, .events = POLLIN };
        }
        int clip = fileclip_fd();
        if (app_win->activated && clip >= 0) {
            clip_index = nfds;
            fds[nfds++] = (struct pollfd){ .fd = clip, .events = POLLIN };
        }
        if (app_win->activated && d->watch_fd && d->watch_pump) {
            int fd = d->watch_fd();
            if (fd >= 0) {
                app_index = nfds;
                fds[nfds++] = (struct pollfd){ .fd = fd, .events = POLLIN };
            }
        }
        if (!wl_iterate(fds, nfds, timeout)) break;
        if (config_index >= 0 && (fds[config_index].revents & POLLIN)) config_watch_pump();
        if (clip_index >= 0 && (fds[clip_index].revents & POLLIN)) {
            fileclip_pump();
            if (fileclip_stamp() != clip_seen) {
                clip_seen = fileclip_stamp();
                app_redraw();
            }
        }
        if (app_index >= 0) d->watch_pump();
        if (app_win->configured && !app_win->fullscreen) {
            maximized = app_win->maximized;
            if (!app_win->maximized && !app_win->tiled) {
                float_w = app_win->width;
                float_h = app_win->height;
            }
        }
        now = now_s();
        if (app_win->activated && (config_changed || (config < 0 && now - checked >= 5))) {
            checked = now;
            config_changed = false;
            long long stamp = config_stamp();
            if (stamp != seen) {
                seen = stamp;
                char language[16];
                str_copy(language, sizeof language, i18n_language());
                config_load();
                i18n_init();
                if (strcmp(language, i18n_language())) {
                    if (d->retitle) d->retitle();
                    else app_set_title(_(d->title));
                }
                icons_reload();
                mime_reload();
                theme_set(cfg.dark, config_accent());
                app_redraw();
            }
        }
        if (app_win->activated && d->tick &&
            (d->tick_deadline ? (tick_deadline > 0 && now >= tick_deadline) : now - ticked >= 0.5)) {
            ticked = now;
            d->tick();
        }
    }
    if (!d->shares) window_state(d->name, &float_w, &float_h, &maximized, true);
    thumb_unpublish();
    wl_disconnect();
    return 0;
}

int main(int argc, char **argv)
{
    static const AppDef *all[] = { &files_app,   &settings_app, &notepad_app, &calc_app,
                                   &monitor_app, &photos_app,   &icons_app,    &fontpicker_app };
    env_setup();
    signal(SIGPIPE, SIG_IGN); // a paste may stop reading what we offer
    const char *name = argc > 1 ? argv[1] : "";
    if (!strcmp(name, "translate") && argc > 2) { // for the session's scripts
        config_load();
        i18n_init();
        fputs(tr(argv[2]), stdout);
        return 0;
    }
    for (size_t i = 0; i < sizeof all / sizeof *all; i++)
        if (!strcmp(name, all[i]->name)) return app_run(all[i], argc - 2, argv + 2);
    fprintf(stderr, "usage: winlose-app files|settings|notepad|calc|monitor|photos|icons|fontpick [argument]\n");
    return 2;
}
