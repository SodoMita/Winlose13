// winlose-shell: desktop, taskbar, Start menu and flyouts for labwc.
//
//   winlose-shell              run the shell
//   winlose-shell <command>    send a command to the running shell
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "shell.h"

int screen_width = 1280, screen_height = 720;
static int screen_scale = 1;
static bool floating_now;
static int server = -1;
static char socket_path[512];
static volatile sig_atomic_t quit;

static void registry_hook(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    toplevel_bind(reg, name, iface, ver);
    snap_bind(reg, name, iface, ver);
    clipboard_bind(reg, name, iface, ver);
}

static void on_signal(int sig) { quit = 1; }

static bool screen_stale;
static void on_output_changed(void) { screen_stale = true; }

static void update_screen(void)
{
    int w = 0, h = 0, hz = 0, scale = 1;
    if (wl_output_describe(0, &w, &h, &hz, &scale) && w > 0 && h > 0) {
        screen_scale = scale > 0 ? scale : 1;
        screen_width = w / screen_scale;
        screen_height = h / screen_scale;
    }
}

static int shown_w, shown_h, shown_s; // screen the wallpaper was last prepared for

static void apply_wallpaper(void)
{
    wallpaper_load(screen_width, screen_height, screen_scale);
    shown_w = screen_width;
    shown_h = screen_height;
    shown_s = screen_scale;
}

void shell_redraw_all(void)
{
    taskbar_redraw();
    desktop_redraw();
    popup_redraw();
    toasts_update();
}

void shell_reload(void)
{
    theme_set(cfg.dark, config_accent());
    theme_write_labwc();
    apply_wallpaper();
    desktop_refresh();
    if (floating_now != cfg.floating_taskbar) { // exclusive zone changes
        floating_now = cfg.floating_taskbar;
        taskbar_recreate();
    }
    shell_redraw_all();
}

void shell_launch(const char *id) { apps_launch_id(id); }
void shell_open_path(const char *path) { open_path(path); }

bool shell_power_available(const char *a)
{
    if (!strcmp(a, "lock")) return have_cmd("swaylock") || have_cmd("gtklock");
    if (!strcmp(a, "signout")) return getenv("LABWC_PID") != NULL;
    if (!strcmp(a, "switch")) // another user's sign-in, through the display manager
        return (getenv("XDG_SEAT_PATH") && have_cmd("dbus-send")) || have_cmd("gdmflexiserver");
    return dir_exists("/run/systemd/system") && have_cmd("systemctl");
}

void shell_power(const char *a)
{
    popup_close();
    if (!shell_power_available(a)) {
        note_add(0, "System", "info", "Not available on this system",
                 !strcmp(a, "lock") ? "Install swaylock to lock the screen." : "This session has no system service for that.",
                 6000, false, false);
        return;
    }
    if (!strcmp(a, "lock")) {
        if (have_cmd("swaylock")) {
            char wall[700], q[800], cmd[900];
            config_wallpaper_path(wall, sizeof wall);
            shell_quote(q, sizeof q, wall);
            snprintf(cmd, sizeof cmd, "exec swaylock -f -s fill -i %s", q);
            spawn(cmd);
        } else
            spawn("exec gtklock -d");
    } else if (!strcmp(a, "sleep")) spawn("exec systemctl suspend");
    else if (!strcmp(a, "restart")) spawn("exec systemctl reboot");
    else if (!strcmp(a, "shutdown")) spawn("exec systemctl poweroff");
    else if (!strcmp(a, "switch")) {
        if (getenv("XDG_SEAT_PATH") && have_cmd("dbus-send"))
            spawn("exec dbus-send --system --type=method_call --dest=org.freedesktop.DisplayManager "
                  "\"$XDG_SEAT_PATH\" org.freedesktop.DisplayManager.Seat.SwitchToGreeter");
        else spawn("exec gdmflexiserver");
    }
    else if (!strcmp(a, "signout")) {
        int pid = atoi(getenv("LABWC_PID"));
        if (pid > 1) kill(pid, SIGTERM);
    }
}

static void nudge(float *value, float by, void (*set)(float))
{
    float v = *value + by;
    set(v < 0 ? 0 : v > 1 ? 1 : v);
}

// The window with this app_id and title, the most recently used one first.
static Toplevel *find_window(const char *app_id, const char *title)
{
    Toplevel *best = NULL;
    bool best_title = false;
    for (Toplevel *t = toplevels; t; t = t->next) {
        if (strcmp(t->app_id, app_id)) continue;
        bool same = !strcmp(t->title, title);
        if (!best || (same && !best_title) || (same == best_title && t->focus_seq > best->focus_seq)) {
            best = t;
            best_title = same;
        }
    }
    return best;
}

void shell_command(const char *line)
{
    char cmd[1200];
    str_copy(cmd, sizeof cmd, line);
    cmd[strcspn(cmd, "\r\n")] = 0;
    char *arg = strchr(cmd, ' ');
    if (arg) *arg++ = 0;

    static const struct { const char *name; PopupKind kind; } flyouts[] = {
        { "start", POP_START }, { "search", POP_SEARCH }, { "quick", POP_QUICK }, { "center", POP_CENTER },
        { "notifications", POP_CENTER }, { "calendar", POP_CENTER }, { "widgets", POP_WIDGETS },
        { "taskview", POP_TASKVIEW }, { "overview", POP_TASKVIEW }, { "run", POP_RUN },
        { "clipboard", POP_CLIPBOARD }, { "security", POP_SECURITY },
    };
    for (size_t i = 0; i < sizeof flyouts / sizeof *flyouts; i++)
        if (!strcmp(cmd, flyouts[i].name)) {
            popup_toggle(flyouts[i].kind);
            return;
        }

    if (!strcmp(cmd, "snap-window") && arg) { // from a window's maximize button
        char app[128];
        int l, k, off = 0;
        if (sscanf(arg, "%127s %d %d %n", app, &l, &k, &off) >= 3) {
            Toplevel *t = find_window(app, arg + off);
            if (t) snap_layout(t->uid, l, k);
        }
    } else if (!strcmp(cmd, "snap-drag") && arg) {
        char app[128];
        int w, h, off = 0;
        if (sscanf(arg, "%127s %d %d %n", app, &w, &h, &off) >= 3) {
            Toplevel *t = find_window(app, arg + off);
            if (t) assist_drag(t->uid, w);
        }
    } else if (!strcmp(cmd, "snap-assist") && arg) { // after Win+Left or Win+Right
        Toplevel *t = toplevel_last_focused();
        int other = !strcmp(arg, "left");
        if (t) assist_start(t->uid, &other, 1);
    } else if (!strcmp(cmd, "snap")) {
        Toplevel *t = toplevel_last_focused();
        if (arg && t) snap_apply(atoi(arg), t->uid);
        else popup_toggle(POP_SNAP);
    } else if (!strcmp(cmd, "close")) popup_close();
    else if (!strcmp(cmd, "show-desktop")) {
        popup_close();
        toplevel_show_desktop();
    } else if (!strcmp(cmd, "minimize-all")) {
        popup_close();
        toplevel_minimize_all();
    } else if (!strcmp(cmd, "restore-all")) toplevel_restore_all();
    else if (!strcmp(cmd, "minimize-others")) toplevel_minimize_others();
    else if (!strcmp(cmd, "minimize")) toplevel_minimize_active();
    else if (!strcmp(cmd, "quicklink")) taskbar_quicklink();
    else if (!strcmp(cmd, "taskbar") && arg) taskbar_activate(atoi(arg));
    else if (!strcmp(cmd, "new") && arg) taskbar_new_window(atoi(arg));
    else if (!strcmp(cmd, "lock") || !strcmp(cmd, "sleep") || !strcmp(cmd, "restart") || !strcmp(cmd, "shutdown") ||
               !strcmp(cmd, "signout") || !strcmp(cmd, "switch"))
        shell_power(cmd);
    else if (!strcmp(cmd, "reload")) {
        bool night = cfg.night_light;
        config_load();
        icons_reload();
        if (night != cfg.night_light) sys_set_night_light(cfg.night_light);
        shell_reload();
    } else if (!strcmp(cmd, "launch") && arg) shell_launch(arg);
    else if (!strcmp(cmd, "open") && arg) shell_open_path(arg);
    else if (!strcmp(cmd, "volume-up") || !strcmp(cmd, "volume-down") || !strcmp(cmd, "mute")) {
        sys_refresh_audio(); // another mixer may have changed it since the last look
        if (!strcmp(cmd, "mute")) sys_toggle_mute();
        else nudge(&sys.volume, cmd[7] == 'u' ? 0.05f : -0.05f, sys_set_volume);
    } else if (!strcmp(cmd, "brightness-up")) nudge(&sys.brightness, 0.05f, sys_set_brightness);
    else if (!strcmp(cmd, "brightness-down")) nudge(&sys.brightness, -0.05f, sys_set_brightness);
    taskbar_redraw();
    if (popup_kind() == POP_QUICK) popup_redraw(); // its sliders follow
}

static bool server_start(void)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (!shell_socket_path(socket_path, sizeof socket_path) || strlen(socket_path) >= sizeof a.sun_path) return false;
    strcpy(a.sun_path, socket_path);
    server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (server < 0) return false;
    unlink(socket_path);
    if (bind(server, (struct sockaddr *)&a, sizeof a) || listen(server, 8)) {
        close(server);
        server = -1;
        return false;
    }
    return true;
}

static void server_accept(void)
{
    int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
    if (fd < 0) return;
    char buf[1200];
    struct pollfd p = { .fd = fd, .events = POLLIN };
    ssize_t n = poll(&p, 1, 100) > 0 ? read(fd, buf, sizeof buf - 1) : 0;
    close(fd);
    if (n > 0) {
        buf[n] = 0;
        shell_command(buf);
    }
}

static int current_minute(void)
{
    time_t now = time(NULL);
    return (int)(now / 60);
}

int main(int argc, char **argv)
{
    env_setup();
    if (argc > 1) {
        char line[1200] = "";
        for (int i = 1; i < argc; i++) {
            size_t len = strlen(line);
            snprintf(line + len, sizeof line - len, "%s%s", i > 1 ? " " : "", argv[i]);
        }
        if (shell_send(line)) return 0;
        fprintf(stderr, "winlose-shell: the shell is not running\n");
        return 1;
    }
    if (shell_send("ping")) {
        fprintf(stderr, "winlose-shell: already running\n");
        return 0;
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    SetTraceLogLevel(LOG_ERROR);
    char settings[700];
    config_path(settings, sizeof settings);
    bool first_run = !file_exists(settings);
    config_load();
    if (!wl_connect(registry_hook)) return 1;
    gfx_init();
    theme_set(cfg.dark, config_accent());
    theme_write_labwc();
    wl_display_roundtrip(g_display); // output modes and window list
    update_screen();
    apply_wallpaper();
    apps_scan();
    sys_sample_load();
    sys_refresh();
    if (cfg.night_light && sys.has_night_light) sys_set_night_light(true);

    struct wl_output *outputs[8];
    int n = wl_outputs(outputs, 8);
    for (int i = 0; i < n; i++) desktop_add_output(outputs[i]);
    wl_output_added_hook = desktop_add_output;
    wl_output_changed_hook = on_output_changed;
    desktop_refresh();
    floating_now = cfg.floating_taskbar;
    taskbar_init();
    start_init();
    notifyd_init();
    clipboard_init();
    if (!server_start()) fprintf(stderr, "winlose-shell: cannot listen for commands\n");

    if (first_run) {
        config_save();
        note_add(0, "Winlose13", "winlose", "Welcome to Winlose13",
                 "Press Super for Start, Super+E for Files and Super+Z for snap layouts.", 9000, false, false);
    }

    double sampled = now_s(), refreshed = now_s();
    int minute = current_minute();
    while (!quit) {
        struct pollfd fds[5];
        int nfds = 0;
        if (server >= 0) fds[nfds++] = (struct pollfd){ .fd = server, .events = POLLIN };
        int dbus = notifyd_fd();
        if (dbus >= 0) fds[nfds++] = (struct pollfd){ .fd = dbus, .events = POLLIN };
        int clip = clipboard_fd();
        if (clip >= 0) fds[nfds++] = (struct pollfd){ .fd = clip, .events = POLLIN };
        int linked = phone_fd();
        if (linked >= 0) fds[nfds++] = (struct pollfd){ .fd = linked, .events = POLLIN };
        int listed = start_fd();
        if (listed >= 0) fds[nfds++] = (struct pollfd){ .fd = listed, .events = POLLIN };
        if (!wl_iterate(fds, nfds, snap_pending() || assist_pending() || clipboard_pending() || preview_pending() ? 30 : 250)) break;
        if (server >= 0 && (fds[0].revents & POLLIN)) server_accept();
        notifyd_pump();
        clipboard_pump();
        phone_pump();
        start_pump();
        snap_tick();
        assist_tick();
        preview_tick();
        clipboard_tick();
        toasts_tick();
        if (screen_stale) { // resolution, scale or rotation changed
            screen_stale = false;
            update_screen();
            // Compare with what was last applied: the desktop surface may have
            // been reconfigured, and so have set the new size, already.
            if (screen_width != shown_w || screen_height != shown_h || screen_scale != shown_s) {
                popup_close();
                apply_wallpaper();
                shell_redraw_all();
            }
        }

        double now = now_s();
        if (now - sampled >= 1) {
            sampled = now;
            sys_sample_load();
            bool new_minute = current_minute() != minute;
            minute = current_minute();
            if (cfg.show_widgets || new_minute) taskbar_redraw();
            if (popup_kind() == POP_WIDGETS || (new_minute && popup_kind() == POP_CENTER)) popup_redraw();
            if (popup_kind() == POP_START) start_tick();
            desktop_tick(); // only rescans when the folder changed
        }
        if (now - refreshed >= 5) {
            refreshed = now;
            sys_refresh();
            taskbar_redraw();
            if (popup_kind() == POP_QUICK) popup_redraw();
        }
    }

    if (server >= 0) {
        close(server);
        unlink(socket_path);
    }
    wl_disconnect();
    return 0;
}
