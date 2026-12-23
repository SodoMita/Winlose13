// Two system screens: Run (Win+R) and the Ctrl+Alt+Del security options.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "shell.h"

/* ---------------------------------------------------------------- Run */

enum { ID_RUN_OK = 850, ID_RUN_CANCEL, ID_RUN_CLOSE };

#define HISTORY 10

static TextField field;
static char history[HISTORY][512];
static int nhistory, at; // at: entry shown in the field, -1 = typed
static char error[240];

static void history_path(char *out, size_t n) { snprintf(out, n, "%s/winlose13/run-history", xdg_state_home()); }

static void load_history(void)
{
    nhistory = 0;
    char path[700];
    history_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (nhistory < HISTORY && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0]) str_copy(history[nhistory++], sizeof history[0], line);
    }
    fclose(f);
}

static void save_history(const char *latest)
{
    char dir[600], path[700];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_state_home());
    mkdir_p(dir);
    history_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%s\n", latest);
    for (int i = 0, n = 1; i < nhistory && n < HISTORY; i++)
        if (strcmp(history[i], latest)) fprintf(f, "%s\n", history[i]), n++;
    fclose(f);
}

// The Windows names people type there, for the matching Winlose13 program.
static const struct {
    const char *name, *cmd;
} aliases[] = {
    { "explorer", "winlose-app files" },       { "cmd", "winlose-terminal" },
    { "powershell", "winlose-terminal" },      { "wt", "winlose-terminal" },
    { "notepad", "winlose-app notepad" },      { "calc", "winlose-app calc" },
    { "taskmgr", "winlose-app monitor" },      { "control", "winlose-app settings" },
    { "ms-settings:", "winlose-app settings" }, { "winver", "winlose-app settings about" },
};

// Opens what was typed. False (with error set) if there is nothing by that name.
static bool run(const char *what)
{
    char line[1100];
    str_copy(line, sizeof line, what);
    size_t len = strlen(line);
    while (len && line[len - 1] == ' ') line[--len] = 0;
    char *s = line;
    while (*s == ' ') s++;
    if (!*s) return false;

    for (size_t i = 0; i < sizeof aliases / sizeof *aliases; i++)
        if (!strcasecmp(s, aliases[i].name)) {
            spawn(aliases[i].cmd);
            return true;
        }
    if (strstr(s, "://") || !strncasecmp(s, "www.", 4)) {
        char q[2300], cmd[2400];
        shell_quote(q, sizeof q, s);
        snprintf(cmd, sizeof cmd, "exec xdg-open %s", q);
        spawn(cmd);
        return true;
    }
    char path[1200];
    if (s[0] == '~' && (!s[1] || s[1] == '/')) snprintf(path, sizeof path, "%s%s", home_dir(), s + 1);
    else str_copy(path, sizeof path, s);
    struct stat st;
    if ((path[0] == '/' || path[0] == '.') && !stat(path, &st)) {
        if (S_ISREG(st.st_mode) && !access(path, X_OK)) {
            char q[2500];
            shell_quote(q, sizeof q, path);
            spawn(q);
        } else
            open_path(path);
        return true;
    }
    char first[256];
    snprintf(first, sizeof first, "%.*s", (int)strcspn(s, " "), s);
    // A program with a menu entry starts the way the entry says (in a terminal if need be).
    for (int i = 0; i < apps_count(); i++) {
        const App *a = apps_get(i);
        if (!strcmp(s, first) && (!strcasecmp(a->id, first) || !strcasecmp(a->name, s))) {
            apps_launch(a);
            return true;
        }
    }
    if (have_cmd(first)) {
        spawn(s);
        return true;
    }
    snprintf(error, sizeof error, _("Cannot find \"%.80s\". Check the name and try again."), s);
    return false;
}

static void accept_run(void)
{
    char what[1024];
    str_copy(what, sizeof what, field.text);
    if (!what[0]) return;
    if (run(what)) {
        save_history(what);
        popup_close();
    } else
        field.select_all = true;
}

static void open_run(void)
{
    if (!apps_count()) apps_scan();
    load_history();
    at = nhistory ? 0 : -1;
    tf_set(&field, nhistory ? history[0] : "");
    field.select_all = field.text[0] != 0;
    error[0] = 0;
}

static void paint_field_run(Rectangle r, const void *data)
{
    tf_draw(r, &field, "", true, 13.5f, 10);
}

static void paint_logo(Rectangle r, const void *data) { gfx_appicon("start", r.x, r.y, r.width); }

static void paint_run_help(Rectangle r, const void *data)
{
    // i18n: the Run dialog's explanation, two lines at most
    gfx_text_wrap(FW_REGULAR, 13, r.x, r.y, r.width, 2, T.text,
                  _("Type the name of a program, folder, document or web address, and it will be opened for you."));
}

static void draw_run(Win *w, Ui *u, float t)
{
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    float pw = fminf(400, W - 16);
    float ph = error[0] ? 228 : 196;
    float x = 8, y = H - TASKBAR_ZONE - ph - 8 + (1 - t) * 24;

    lay_begin(u, W, H);
    Decor panel = panel_decor(8);
    panel.fill = gfx_fade(T.window, 0.55f);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) } },
                   .floating = AT(x, y), .custom = lay_decor(panel) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(36) }, .padding = { 14, 4, 0, 0 }, .childGap = 8,
                                   .childAlignment.y = CENTER_Y } }) {
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(16), FIXED(16) },
                           .custom = lay_decor((Decor){ .paint = paint_logo }) }) {}
            lay_label(FW_REGULAR, 12, T.text, _("Run"));
            lay_icon_button(32, 28, ID_RUN_CLOSE, 0, "close", 10, true);
        }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIT }, .padding = { 20, 20, 6, 0 },
                                   .childGap = 6 } }) {
            static const int help;
            lay_paint(FIXED(pw - 40), FIXED(33), paint_run_help, &help, sizeof help);
            lay_space(FIXED(0), FIXED(8));
            CLAY_AUTO_ID({ .layout = { .childGap = 12, .childAlignment.y = CENTER_Y } }) {
                float open_w = fmaxf(38, ceilf(gfx_text_w(FW_REGULAR, 13, _("Open:"))));
                lay_text(FW_REGULAR, 13, T.text, _("Open:"));
                CLAY_AUTO_ID({ .layout.sizing = { FIXED(pw - 40 - 12 - open_w), FIXED(32) },
                               .custom = lay_decor((Decor){ .paint = paint_field_run, .hit = ID_PANEL,
                                                            .text = true }) }) {}
            }
            if (error[0]) {
                lay_space(FIXED(0), FIXED(4));
                lay_label(FW_REGULAR, 12, T.danger, error);
            }
        }
        lay_space(FIXED(0), GROW);
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 20, 20, 0, 16 }, .childGap = 8,
                                   .childAlignment.x = CLAY_ALIGN_X_RIGHT } }) {
            lay_button(96, 32, ID_RUN_OK, 0, _("OK"), NULL, true);
            lay_button(96, 32, ID_RUN_CANCEL, 0, _("Cancel"), NULL, false);
        }
    }
    lay_end();
    popup_fit_rect((Rectangle){ 8, H - TASKBAR_ZONE - ph - 36, pw, ph + 44 });
}

static void click_run(Ui *u, const Hit *h, const Event *e)
{
    if (h->id == ID_RUN_OK) accept_run();
    else if (h->id == ID_RUN_CANCEL || h->id == ID_RUN_CLOSE) popup_close();
}

static bool key_run(const Event *e)
{
    if (e->sym == XKB_KEY_Up || e->sym == XKB_KEY_Down) { // through earlier commands
        int to = at + (e->sym == XKB_KEY_Up ? 1 : -1);
        if (to >= 0 && to < nhistory) {
            at = to;
            tf_set(&field, history[at]);
            field.select_all = true;
        }
        popup_focus_hide();
        return true;
    }
    if (popup_focus(NULL, NULL)) return false;
    if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) {
        accept_run();
        return true;
    }
    if (e->sym == XKB_KEY_Tab || e->sym == XKB_KEY_ISO_Left_Tab) return false;
    bool used = tf_key(&field, e);
    if (used) error[0] = 0;
    return used;
}

const PopupClass run_popup = {
    .open = open_run, .draw = draw_run, .click = click_run, .key = key_run, .first_focus = ID_RUN_OK,
};

/* ---------------------------------------------------------------- Ctrl+Alt+Del */

enum { ID_SEC = 870, ID_SEC_CANCEL, ID_SEC_POWER };

static const char *security_items[] = { N_("Lock"), N_("Sign out"), N_("Task Manager") };

static void open_security(void) {}

static void draw_security(Win *w, Ui *u, float t)
{
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    Color white = WHITE, soft = gfx_rgba(0xFFFFFF, 26);

    lay_begin(u, W, H);
    Decor back = { .fill = gfx_rgba(0x0A1420, (int)(236 * t)), .hit = ID_PANEL };
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) }, .childGap = 6,
                               .childAlignment = { CENTER_X, CENTER_Y } },
                   .custom = lay_decor(back) }) {
        for (int i = 0; i < 3; i++) {
            Decor d = { .radius = 4, .hit = ID_SEC, .arg = i, .fill = ui_hot(u, ID_SEC, i) ? soft : BLANK };
            CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(220), FIXED(44) }, .childAlignment = { CENTER_X, CENTER_Y } },
                           .custom = lay_decor(d) }) {
                lay_text(FW_REGULAR, 16, white, _(security_items[i]));
            }
        }
        lay_space(FIXED(0), FIXED(28));
        Decor cancel = { .radius = 4, .hit = ID_SEC_CANCEL, .border = 1, .line = gfx_rgba(0xFFFFFF, 90),
                         .fill = ui_hot(u, ID_SEC_CANCEL, 0) ? soft : BLANK };
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(140), FIXED(36) }, .childAlignment = { CENTER_X, CENTER_Y } },
                       .custom = lay_decor(cancel) }) {
            lay_text(FW_REGULAR, 13, white, _("Cancel"));
        }
    }
    Decor power = { .radius = 4, .hit = ID_SEC_POWER, .fill = ui_hot(u, ID_SEC_POWER, 0) ? soft : BLANK };
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(44), FIXED(44) }, .childAlignment = { CENTER_X, CENTER_Y } },
                   .floating = AT(W - 68, H - 68), .custom = lay_decor(power) }) {
        lay_glyph("power", 20, white);
    }
    lay_end();
}

enum { S_SLEEP = 1, S_SHUTDOWN, S_RESTART };

static void security_power(int id)
{
    shell_power(id == S_SLEEP ? "sleep" : id == S_SHUTDOWN ? "shutdown" : "restart");
}

static void click_security(Ui *u, const Hit *h, const Event *e)
{
    if (h->id == ID_SEC_CANCEL) popup_close();
    else if (h->id == ID_SEC) {
        if (h->arg == 0) shell_power("lock");
        else if (h->arg == 1) shell_power("signout");
        else {
            popup_close();
            shell_launch("winlose-monitor");
        }
    } else if (h->id == ID_SEC_POWER) {
        MenuItem m[] = {
            { _("Sleep"), "sleep", NULL, S_SLEEP, .disabled = !shell_power_available("sleep") },
            { _("Shut down"), "power", NULL, S_SHUTDOWN, .disabled = !shell_power_available("shutdown") },
            { _("Restart"), "restart", NULL, S_RESTART, .disabled = !shell_power_available("restart") },
        };
        menu_show(h->r.x + h->r.width - 190, h->r.y - menu_height(m, 3) - 6, m, 3, security_power);
    }
}

const PopupClass security_popup = {
    .open = open_security, .draw = draw_security, .click = click_security, .first_focus = ID_SEC,
    .tab_each = true, .on_dark = true,
};
