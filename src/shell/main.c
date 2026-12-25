// winlose-shell: desktop, taskbar, Start menu and flyouts for labwc.
//
//   winlose-shell              run the shell
//   winlose-shell <command>    send a command to the running shell
#define _GNU_SOURCE
#include <dirent.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "font.h"
#include "shell.h"
#include "../fileclip.h"

int screen_width = 1280, screen_height = 720;
static int screen_scale = 1;
static bool floating_now;
static int server = -1;
static char socket_path[512];
static volatile sig_atomic_t quit;
static struct wl_output *active_output;
static ShellOutput launch_out;
static bool have_launch_out;
static double launch_at;

static void registry_hook(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    if (wl_is_x11()) return;
    toplevel_bind(reg, name, iface, ver);
    snap_bind(reg, name, iface, ver);
    clipboard_bind(reg, name, iface, ver);
}

static void on_signal(int sig) { quit = 1; }

static void timeout_min(int *timeout, int candidate)
{
    if (candidate >= 0 && (*timeout < 0 || candidate < *timeout)) *timeout = candidate;
}

static int timeout_at(double deadline, double now)
{
    double ms = (deadline - now) * 1000;
    return ms <= 0 ? 0 : (int)ceil(ms);
}

static int timeout_deadline(double deadline, double now)
{
    return deadline > 0 ? timeout_at(deadline, now) : -1;
}

static int next_minute_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int)((60 - now.tv_sec % 60) * 1000 - now.tv_nsec / 1000000);
}

static bool system_status_changed(const SysState *old)
{
    return old->battery != sys.battery || old->charging != sys.charging ||
           old->has_volume != sys.has_volume || old->muted != sys.muted || old->volume != sys.volume ||
           old->has_brightness != sys.has_brightness || old->brightness != sys.brightness ||
           old->net != sys.net || strcmp(old->net_name, sys.net_name) || old->has_wifi != sys.has_wifi ||
           old->wifi_on != sys.wifi_on || old->has_bt != sys.has_bt || old->bt_on != sys.bt_on ||
           old->has_rfkill != sys.has_rfkill || old->airplane != sys.airplane ||
           old->has_night_light != sys.has_night_light || old->disk_used_gb != sys.disk_used_gb ||
           old->disk_total_gb != sys.disk_total_gb;
}

static bool screen_stale;
static void on_output_changed(void) { screen_stale = true; }

static void on_output_added(struct wl_output *output)
{
    desktop_add_output(output);
    taskbar_add_output(output);
}
static void on_output_removed(struct wl_output *output)
{
    taskbar_remove_output(output);
    /* Desktop backgrounds are destroyed by the compositor on output removal;
       we refresh to drop stale references on next redraw. */
    desktop_refresh();
}

int shell_outputs(ShellOutput *out, int max)
{
    WlOutputInfo info[16];
    int n = wl_output_list(info, 16);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        out[i].handle = info[i].handle;
        out[i].x = info[i].x; out[i].y = info[i].y;
        out[i].w = info[i].width; out[i].h = info[i].height;
        out[i].scale = info[i].scale; out[i].primary = info[i].primary;
        str_copy(out[i].name, sizeof out[i].name, info[i].name);
    }
    return n;
}

bool shell_output_for(struct wl_output *handle, ShellOutput *out)
{
    WlOutputInfo info;
    if (!wl_output_info(handle, &info)) return false;
    out->handle = info.handle; out->x = info.x; out->y = info.y;
    out->w = info.width; out->h = info.height; out->scale = info.scale;
    out->primary = info.primary; str_copy(out->name, sizeof out->name, info.name);
    return true;
}

bool shell_output_primary(ShellOutput *out)
{
    ShellOutput all[16];
    int n = shell_outputs(all, 16);
    for (int i = 0; i < n; i++) if (all[i].primary) { *out = all[i]; return true; }
    if (n > 0) { *out = all[0]; return true; }
    out->handle = NULL; out->x = 0; out->y = 0; out->w = screen_width; out->h = screen_height; out->scale = screen_scale; out->primary = true; out->name[0]=0;
    return screen_width > 0;
}

bool shell_output_at(int px, int py, ShellOutput *out)
{
    ShellOutput all[16];
    int n = shell_outputs(all, 16);
    for (int i = 0; i < n; i++) {
        if (px >= all[i].x && px < all[i].x + all[i].w && py >= all[i].y && py < all[i].y + all[i].h) {
            *out = all[i]; return true;
        }
    }
    return shell_output_primary(out);
}

void shell_set_active_output(struct wl_output *handle) { if (handle) active_output = handle; }
struct wl_output *shell_active_output(void)
{
    if (active_output) return active_output;
    ShellOutput p;
    if (shell_output_primary(&p)) return p.handle;
    return NULL;
}

bool shell_active_output_info(ShellOutput *out)
{
    if (active_output && shell_output_for(active_output, out)) return true;
    return shell_output_primary(out);
}

void shell_note_launch(void)
{
    have_launch_out = shell_active_output_info(&launch_out);
    launch_at = now_s();
}

bool shell_launch_output_info(ShellOutput *out)
{
    if (!have_launch_out || now_s() - launch_at > 8.0) return false;
    *out = launch_out;
    return true;
}

void shell_consume_launch(void)
{
    have_launch_out = false;
}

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
    /* Per-output wallpapers are (re)loaded by each background on draw. */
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

static void sync_backgrounds(void)
{
    bool any_wp = cfg.show_wallpaper;
    for (int i = 0; !any_wp && i < ndisplay_cfgs; i++)
        if (display_cfgs[i].show_wallpaper[0] && !strcmp(display_cfgs[i].show_wallpaper, "true")) any_wp = true;
    if (!any_wp && !cfg.show_desktop) {
        desktop_remove_all();
        return;
    }
    WlOutputInfo outputs[8];
    int n = wl_output_list(outputs, 8);
    for (int i = 0; i < n; i++) desktop_add_output(outputs[i].handle);
}

void shell_reload(void)
{
    theme_set(cfg.dark, config_accent());
    theme_write_labwc();
    sync_backgrounds();
    apply_wallpaper();
    desktop_refresh();
    if (floating_now != cfg.floating_taskbar) { // exclusive zone changes
        floating_now = cfg.floating_taskbar;
        taskbar_recreate();
    }
    shell_redraw_all();
}

void shell_launch(const char *id) { shell_note_launch(); apps_launch_id(id); }
void shell_open_path(const char *path) { open_path(path); }

static int x11_wm_pid(void)
{
    const char *id = getenv("WINLOSE_WM_PID");
    if (id && atoi(id) > 1) return atoi(id);

    DIR *d = opendir("/proc");
    if (!d) return 0;
    int self = getpid(), found = 0;
    for (struct dirent *e; (e = readdir(d)); ) {
        char *end;
        long pid = strtol(e->d_name, &end, 10);
        if (*end || pid <= 1) continue;
        char path[64], buf[512], comm[64] = {0};
        snprintf(path, sizeof path, "/proc/%ld/stat", pid);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        int ppid = 0;
        if (fgets(buf, sizeof buf, f)) {
            char *r = strrchr(buf, ')');
            if (r) sscanf(r + 2, "%*c %d", &ppid);
        }
        fclose(f);
        if (ppid != self) continue;
        snprintf(path, sizeof path, "/proc/%ld/comm", pid);
        f = fopen(path, "r");
        if (f) {
            if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0;
            fclose(f);
        }
        if (!strcmp(comm, "openbox") || !strcmp(comm, "jwm") || !strcmp(comm, "xfwm4") ||
            !strcmp(comm, "marco") || !strcmp(comm, "metacity") || !strcmp(comm, "fluxbox") ||
            !strcmp(comm, "icewm")) { found = (int)pid; break; }
    }
    closedir(d);
    return found;
}

bool shell_power_available(const char *a)
{
    if (!strcmp(a, "lock")) return have_cmd("swaylock") || have_cmd("gtklock");
    if (!strcmp(a, "signout")) return getenv("LABWC_PID") != NULL || x11_wm_pid() > 0;
    if (!strcmp(a, "restart-shell")) return true;
    if (!strcmp(a, "switch")) // another user's sign-in, through the display manager
        return (getenv("XDG_SEAT_PATH") && have_cmd("dbus-send")) || have_cmd("gdmflexiserver");
    return dir_exists("/run/systemd/system") && have_cmd("systemctl");
}

void shell_power(const char *a)
{
    popup_close();
    if (!shell_power_available(a)) {
        note_add(0, _("System"), "info", _("Not available on this system"),
                 !strcmp(a, "lock") ? _("Install swaylock to lock the screen.") : _("This session has no system service for that."),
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
    else if (!strcmp(a, "restart-shell")) {
        char exe[4096];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (n > 0) {
            exe[n] = 0;
            char *const argv[] = { exe, NULL };
            execv(exe, argv);
        }
        execlp("winlose-shell", "winlose-shell", (char *)NULL);
        _exit(127);
    } else if (!strcmp(a, "switch")) {
        if (getenv("XDG_SEAT_PATH") && have_cmd("dbus-send"))
            spawn("exec dbus-send --system --type=method_call --dest=org.freedesktop.DisplayManager "
                  "\"$XDG_SEAT_PATH\" org.freedesktop.DisplayManager.Seat.SwitchToGreeter");
        else spawn("exec gdmflexiserver");
    }
    else if (!strcmp(a, "signout")) {
        const char *id = getenv("LABWC_PID");
        int pid = id ? atoi(id) : 0;
        if (pid <= 1) pid = x11_wm_pid();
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
    if (!strcmp(cmd, "start")) {
        popup_win_key();
        return;
    }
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
               !strcmp(cmd, "signout") || !strcmp(cmd, "switch") || !strcmp(cmd, "restart-shell"))
        shell_power(cmd);
    else if (!strcmp(cmd, "reload")) {
        bool night = cfg.night_light;
        char language[16];
        str_copy(language, sizeof language, i18n_language());
        config_load();
        i18n_init();
        if (strcmp(language, i18n_language())) { // app names are localized too
            apps_scan();
            desktop_refresh();
        }
        font_reload();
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
    i18n_init();
    if (!wl_connect(registry_hook)) return 1;
    gfx_init();
    theme_set(cfg.dark, config_accent());
    theme_write_labwc();
    wl_roundtrip(); // output modes and window list
    update_screen();
    apply_wallpaper();
    apps_scan();
    sys_sample_load();
    sys_refresh();
    if (cfg.night_light && sys.has_night_light) sys_set_night_light(true);

    struct wl_output *outputs[8];
    int n = wl_outputs(outputs, 8);
    for (int i = 0; i < n; i++) desktop_add_output(outputs[i]);
    desktop_refresh();
    floating_now = cfg.floating_taskbar;
    taskbar_init();
    /* Hotplug: keep desktop/taskbars in sync. */
    wl_output_added_hook = on_output_added;
    wl_output_removed_hook = on_output_removed;
    wl_output_changed_hook = on_output_changed;
    start_init();
    notifyd_init();
    if (wl_is_x11()) x11_toplevel_init();
    clipboard_init();
    if (!server_start()) fprintf(stderr, "winlose-shell: cannot listen for commands\n");

    if (first_run) {
        config_save();
        note_add(0, "Winlose13", "winlose", _("Welcome to Winlose13"),
                 _("Press Super for Start, Super+E for Files and Super+Z for snap layouts."), 9000, false, false);
    }

    double sampled = now_s(), refreshed = now_s();
    int minute = current_minute();
    while (!quit) {
        struct pollfd fds[7];
        int nfds = 0;
        int desk_index = -1, fileclip_index = -1;
        if (server >= 0) fds[nfds++] = (struct pollfd){ .fd = server, .events = POLLIN };
        int dbus = notifyd_fd();
        if (dbus >= 0) fds[nfds++] = (struct pollfd){ .fd = dbus, .events = POLLIN };
        int clip = clipboard_fd();
        if (clip >= 0) fds[nfds++] = (struct pollfd){ .fd = clip, .events = POLLIN };
        int linked = phone_fd();
        if (linked >= 0) fds[nfds++] = (struct pollfd){ .fd = linked, .events = POLLIN };
        int listed = start_fd();
        if (listed >= 0) fds[nfds++] = (struct pollfd){ .fd = listed, .events = POLLIN };
        int desk = desktop_fd();
        if (desk >= 0) {
            desk_index = nfds;
            fds[nfds++] = (struct pollfd){ .fd = desk, .events = POLLIN };
        }
        int fileclip = fileclip_fd();
        if (fileclip >= 0) {
            fileclip_index = nfds;
            fds[nfds++] = (struct pollfd){ .fd = fileclip, .events = POLLIN };
        }
        double before_wait = now_s();
        double refresh_period = popup_kind() == POP_QUICK ? 5 : 30;
        int timeout = -1;
        timeout_min(&timeout, timeout_at(refreshed + refresh_period, before_wait));
        timeout_min(&timeout, toasts_timeout());
        timeout_min(&timeout, timeout_deadline(snap_deadline(), before_wait));
        timeout_min(&timeout, timeout_deadline(assist_deadline(), before_wait));
        timeout_min(&timeout, timeout_deadline(preview_deadline(), before_wait));
        timeout_min(&timeout, timeout_deadline(clipboard_deadline(), before_wait));
        if (cfg.show_widgets || cfg.clock_seconds || popup_kind() == POP_WIDGETS)
            timeout_min(&timeout, timeout_at(sampled + 1, before_wait));
        else
            timeout_min(&timeout, next_minute_ms());
        if (popup_kind() == POP_START) timeout_min(&timeout, timeout_deadline(start_deadline(), before_wait));
        if (!wl_iterate(fds, nfds, timeout)) break;
        if (server >= 0 && (fds[0].revents & POLLIN)) server_accept();
        if (desk_index >= 0 && (fds[desk_index].revents & POLLIN)) desktop_pump();
        if (fileclip_index >= 0 && (fds[fileclip_index].revents & POLLIN)) {
            fileclip_pump();
        }
        desktop_tick();
        notifyd_pump();
        clipboard_pump();
        phone_pump();
        start_pump();
<<<<<<< HEAD
        popup_tick();
        toplevel_tick();
=======
>>>>>>> main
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
        refresh_period = popup_kind() == POP_QUICK ? 5 : 30;
        if (now - sampled >= 1) {
            sampled = now;
            if (cfg.show_widgets || popup_kind() == POP_WIDGETS) sys_sample_load();
            bool new_minute = current_minute() != minute;
            minute = current_minute();
            if (cfg.show_widgets || cfg.clock_seconds || new_minute) taskbar_redraw();
            if (popup_kind() == POP_WIDGETS || ((new_minute || cfg.clock_seconds) && (popup_kind() == POP_CENTER || popup_kind() == POP_CALENDAR))) popup_redraw();
            if (popup_kind() == POP_START) start_tick();
        }
        if (now - refreshed >= refresh_period) {
            refreshed = now;
            SysState old = sys;
            sys_refresh();
            if (system_status_changed(&old)) taskbar_redraw();
            if (popup_kind() == POP_QUICK) {
                popup_redraw();
            }
        }
    }

    if (server >= 0) {
        close(server);
        unlink(socket_path);
    }
    wl_disconnect();
    return 0;
}
