// A linked phone beside Start, as Phone Link is on Windows: KDE Connect's
// battery, notifications and actions, read by winlose-phone in the background.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "shell.h"

Phone phone;

static FILE *reader;
static char text[8192];
static size_t len;
static double asked;

bool phone_available(void) { return have_cmd("kdeconnect-cli"); }

void phone_refresh(void)
{
    if (reader) return;
    asked = now_s();
    len = 0;
    reader = popen("exec winlose-phone 2>/dev/null", "r");
    if (reader) fcntl(fileno(reader), F_SETFL, O_NONBLOCK);
}

int phone_fd(void) { return reader ? fileno(reader) : -1; }

// "key<tab>field<tab>field..." lines from winlose-phone.
static void parse(void)
{
    Phone p = { .known = true, .battery = -1 };
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *f[4] = { "", "", "", "" }, *s = line;
        for (int i = 0; i < 4 && s; i++) {
            f[i] = s;
            s = i < 3 ? strchr(s, '\t') : NULL;
            if (s) *s++ = 0;
        }
        if (!strcmp(f[0], "device")) {
            str_copy(p.id, sizeof p.id, f[1]);
            p.reachable = atoi(f[2]) != 0;
            str_copy(p.name, sizeof p.name, f[3]);
        } else if (!strcmp(f[0], "battery")) {
            p.battery = f[1][0] ? atoi(f[1]) : -1;
            p.charging = !strcmp(f[2], "true");
        } else if (!strcmp(f[0], "note") && p.nnotes < PHONE_NOTES) {
            PhoneNote *n = &p.notes[p.nnotes++];
            str_copy(n->app, sizeof n->app, f[1]);
            str_copy(n->title, sizeof n->title, f[2]);
            str_copy(n->text, sizeof n->text, f[3]);
        }
    }
    phone = p;
}

void phone_pump(void)
{
    if (!reader) return;
    for (;;) {
        ssize_t n = read(fileno(reader), text + len, sizeof text - 1 - len);
        if (n > 0 && len + n < sizeof text - 1) {
            len += n;
            continue;
        }
        if (n < 0) return; // more to come
        break;
    }
    text[len] = 0;
    pclose(reader);
    reader = NULL;
    parse();
    if (popup_kind() == POP_START) popup_redraw();
}

void phone_tick(void)
{
    if (now_s() - asked > 15) phone_refresh();
}

double phone_deadline(void)
{
    return asked > 0 ? asked + 15 : 0;
}

void phone_do(int action)
{
    char q[200], cmd[400];
    shell_quote(q, sizeof q, phone.id);
    switch (action) {
    case PHONE_RING: snprintf(cmd, sizeof cmd, "exec kdeconnect-cli -d %s --ring", q); break;
    case PHONE_MESSAGES: snprintf(cmd, sizeof cmd, "exec kdeconnect-sms --device %s", q); break;
    case PHONE_CLIPBOARD: snprintf(cmd, sizeof cmd, "exec kdeconnect-cli -d %s --send-clipboard", q); break;
    default: snprintf(cmd, sizeof cmd, "exec kdeconnect-app"); break;
    }
    spawn(cmd);
}
