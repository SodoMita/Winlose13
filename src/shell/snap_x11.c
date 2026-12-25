// Snap layouts (Super+Z). labwc does the geometry: the shell activates the
// target window and types the matching keybind through a virtual keyboard.
// Zones and keys mirror <regions>/<keybind> in session/labwc/rc.xml.
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

#include "shell.h"
#include "../snaplayouts.h"
#define Font X11Font
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#undef Font

static int portrait;
static int pending_zone = -1;
static double pending_at;
static int target_uid;

static void send_netwm_state(Display *d, Window root, Window w, int action, Atom a, Atom b){
    XEvent ev={0}; ev.xclient.type=ClientMessage; ev.xclient.window=w; ev.xclient.message_type=XInternAtom(d,"_NET_WM_STATE",False);
    ev.xclient.format=32; ev.xclient.data.l[0]=action; ev.xclient.data.l[1]=a; ev.xclient.data.l[2]=b; ev.xclient.data.l[3]=1;
    XSendEvent(d, root, False, SubstructureRedirectMask|SubstructureNotifyMask, &ev);
}

static void move_resize_window(Window w, int x,int y,int ww,int hh){
    Display *d=(Display *)wl_x11_display(); if(!d) return; Window root=DefaultRootWindow(d);
    Atom mv = XInternAtom(d,"_NET_WM_STATE_MAXIMIZED_VERT",False);
    Atom mh = XInternAtom(d,"_NET_WM_STATE_MAXIMIZED_HORZ",False);
    send_netwm_state(d,root,w,0,mv,mh);
    XMoveResizeWindow(d,w,x,y,(unsigned)ww,(unsigned)hh);
    XFlush(d);
}

void x11_keys_type(char letter, bool ctrl, bool shift, bool super, bool alt)
{
    Display *d=(Display *)wl_x11_display(); if(!d) return;
    int sym = (letter >= 'a' && letter <= 'z') ? (XK_a + (letter - 'a')) : letter;
    KeyCode kc = XKeysymToKeycode(d, (KeySym)sym);
    if(!kc) return;
    KeyCode kctrl=XKeysymToKeycode(d,XK_Control_L);
    KeyCode kshift=XKeysymToKeycode(d,XK_Shift_L);
    KeyCode ksuper=XKeysymToKeycode(d,XK_Super_L);
    KeyCode kalt=XKeysymToKeycode(d,XK_Alt_L);
    if(ctrl) XTestFakeKeyEvent(d,kctrl,True,0);
    if(shift) XTestFakeKeyEvent(d,kshift,True,0);
    if(super) XTestFakeKeyEvent(d,ksuper,True,0);
    if(alt) XTestFakeKeyEvent(d,kalt,True,0);
    XTestFakeKeyEvent(d,kc,True,0);
    XTestFakeKeyEvent(d,kc,False,0);
    if(alt) XTestFakeKeyEvent(d,kalt,False,0);
    if(super) XTestFakeKeyEvent(d,ksuper,False,0);
    if(shift) XTestFakeKeyEvent(d,kshift,False,0);
    if(ctrl) XTestFakeKeyEvent(d,kctrl,False,0);
    XFlush(d);
}

void x11_snap_apply(int zone, int uid)
{
    Toplevel *t = toplevel_by_uid(uid);
    if (!t || zone < 0 || zone >= (int)(sizeof zones / sizeof *zones)) return;
    toplevel_activate(t);
    pending_zone = zone; target_uid = uid; pending_at = now_s() + 0.05;
}

double x11_snap_deadline(void) { return pending_zone >= 0 ? pending_at : 0; }

void x11_snap_tick(void)
{
    if (pending_zone < 0 || now_s() < pending_at) return;
    Toplevel *t = toplevel_by_uid(target_uid);
    if (t) {
        const Zone *z = &zones[pending_zone];
        int sw = screen_width, sh = screen_height;
        int x = (int)(z->x * sw);
        int y = (int)(z->y * sh);
        int ww = (int)(z->w * sw);
        int hh = (int)(z->h * sh);
        if (y + hh >= sh - 2) hh = sh - TASKBAR_ZONE - y;
        move_resize_window((Window)t->handle, x, y, ww, hh);
    }
    pending_zone = -1;
}

void x11_snap_layout(int uid, int l, int k)
{
    if (l < 0 || l >= NLAYOUT || k < 0 || k >= LAYOUT_MAX || !toplevel_by_uid(uid)) return;
    int rest[LAYOUT_MAX], n = 0, side = screen_height > screen_width;
    for (int j = 0; j < LAYOUT_MAX && layouts[side][l][j] >= 0; j++)
        if (j != k) rest[n++] = layouts[side][l][j];
    x11_snap_apply(layouts[side][l][k], uid);
    assist_start(uid, rest, n);
}

enum { ID_ZONE = 700, ID_MAX };
static int uid;
static int picked = -1;
void x11_open_snap(void) { Toplevel *t = toplevel_last_focused(); uid = t ? t->uid : 0; picked = -1; }

static void x11_layout_box(Ui *u, int l, float tw, float th)
{
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(tw), FIXED(th) } }) {
        for (int k = 0; k < 5 && layouts[portrait][l][k] >= 0; k++) {
            const Zone *z = &zones[layouts[portrait][l][k]];
            int arg = l * 8 + k;
            bool hot = ui_hot(u, ID_ZONE, arg) || picked == l;
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(z->w * tw - 4), FIXED(z->h * th - 4) },
                           .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .offset = { z->x * tw + 2, z->y * th + 2 } },
                           .custom = lay_decor((Decor){ .radius = 6, .border = 1, .hit = ID_ZONE, .arg = arg,
                                                        .fill = hot ? T.accent : T.card_hover,
                                                        .line = hot ? T.accent : T.stroke_strong }) }) {
                if (picked < 0 ? k == 0 : picked == l) {
                    char num[4]; snprintf(num, sizeof num, "%d", picked < 0 ? l + 1 : k + 1);
                    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, GROW }, .childAlignment = { CENTER_X, CENTER_Y } } }) {
                        lay_text(FW_SEMIBOLD, 13, hot ? T.on_accent : T.text2, num);
                    }
                }
            }
        }
    }
}

void x11_draw_snap(Win *w, Ui *u, float t)
{
    float W=(float)win_view_w(w), H=(float)win_view_h(w); portrait = H > W;
    float tw = portrait ? 110 : 150, th = portrait ? 150 : 96, gap = 12;
    float pw = 3 * tw + 2 * gap + 36, ph = 2 * th + gap + 118;
    Toplevel *target = toplevel_by_uid(uid);
    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) } },
                   .floating = AT(roundf((W - pw) / 2), 24 - (1 - t) * 20),
                   .custom = lay_decor(panel_decor(16)) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(48) }, .padding = { 18, 18, 18, 0 }, .childGap = 12 } }) {
            lay_label(FW_SEMIBOLD, 14, T.text, _("Snap layouts"));
            if (target) {
                float title_w = fminf(gfx_text_w(FW_REGULAR, 12, target->title) + 1, pw - 150);
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(title_w), FIT }, .padding = { 0, 0, 1, 0 } } }) { lay_label(FW_REGULAR, 12, T.text3, target->title); }
            }
        }
        if (target) {
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { 18, 18, 0, 0 }, .childGap = (uint16_t)gap } }) {
                for (int row = 0; row < NLAYOUT / 3; row++)
                    CLAY_AUTO_ID({ .layout.childGap = (uint16_t)gap }) { for (int l = row * 3; l < row * 3 + 3; l++) x11_layout_box(u, l, tw, th); }
            }
            lay_space(FIXED(0), FIXED(18));
            CLAY_AUTO_ID({ .layout.padding = { 18, 18, 0, 0 } }) { lay_button(pw - 36, 34, ID_MAX, 0, _("Maximize"), "maximize", false); }
        } else {
            lay_space(FIXED(0), FIXED(12));
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(ph - 80) }, .childAlignment.y = CENTER_Y } }) {
                lay_label_center(FW_REGULAR, 13, T.text2, _("Open a window first, then press Super+Z."));
            }
        }
    }
    lay_end();
    popup_fit_rect((Rectangle){ roundf((W - pw) / 2) - 20, 0, pw + 40, ph + 70 });
}

void x11_click_snap(Ui *u, const Hit *h, const Event *e)
{
    if (h->id == ID_ZONE) { int l = h->arg / 8, k = h->arg % 8, target = uid; popup_close(); x11_snap_layout(target, l, k); }
    else if (h->id == ID_MAX) { Toplevel *t = toplevel_by_uid(uid); popup_close(); if (t) { toplevel_activate(t); move_resize_window((Window)t->handle,0,0,screen_width,screen_height-TASKBAR_ZONE); } }
}

bool x11_key_snap(const Event *e)
{
    int n = e->sym >= XKB_KEY_1 && e->sym <= XKB_KEY_9 ? (int)(e->sym - XKB_KEY_1)
          : e->sym >= XKB_KEY_KP_1 && e->sym <= XKB_KEY_KP_9 ? (int)(e->sym - XKB_KEY_KP_1) : -1;
    if (n < 0 || !toplevel_by_uid(uid)) return false;
    if (picked < 0) { if (n < NLAYOUT) picked = n; return true; }
    int count = 0; while (count < 5 && layouts[portrait][picked][count] >= 0) count++;
    if (n < count) { int l = picked, target = uid; popup_close(); x11_snap_layout(target, l, n); }
    return true;
}


