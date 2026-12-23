// Clipboard history (Win+V): text and pictures copied anywhere, followed
// through wlr-data-control. Kept in memory only and gone when the shell exits.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "shell.h"
#include "../fileclip.h"

#define MAX_CLIPS 25
#define MAX_TEXT (256u * 1024)
#define MAX_IMAGE (12u * 1024 * 1024)

static Texture2D unused[MAX_CLIPS * 2];
static int nunused;
static int nclips;
static struct { char *data; size_t len; bool image, pinned; long long time; Texture2D thumb; } clips[MAX_CLIPS];
static double paste_at;
static bool paste_terminal;

static void forget(int i){
    free(clips[i].data);
    if (clips[i].thumb.id && nunused < (int)(sizeof unused / sizeof *unused)) unused[nunused++] = clips[i].thumb;
    memmove(&clips[i], &clips[i+1], sizeof *clips * (nclips - i - 1));
    nclips--;
}
static void remember(char *data, size_t len, bool image){
    bool pinned = false;
    for (int i=0;i<nclips;i++) if (clips[i].image==image && clips[i].len==len && !memcmp(clips[i].data,data,len)) { pinned=clips[i].pinned; forget(i); break; }
    if (nclips==MAX_CLIPS){ int drop=nclips-1; while(drop>0 && clips[drop].pinned) drop--; forget(drop); }
    memmove(&clips[1], &clips[0], sizeof *clips * nclips);
    clips[0].data=data; clips[0].len=len; clips[0].image=image; clips[0].pinned=pinned; clips[0].time=(long long)time(NULL); clips[0].thumb.id=0;
    nclips++;
    if (popup_kind() == POP_CLIPBOARD) popup_redraw();
}

void x11_clipboard_init(void) { (void)unused; (void)nunused; (void)remember; }

int x11_clipboard_fd(void) { return -1; }
void x11_clipboard_pump(void) {}
bool x11_clipboard_pending(void) { return paste_at > 0; }
void x11_clipboard_tick(void)
{
    if (paste_at > 0 && now_s() >= paste_at) { paste_at = 0; keys_type('v', true, paste_terminal, false, false); }
}

static void use_clip(int i)
{
    if (i < 0 || i >= nclips) return;
    if (clips[i].image) { WlData d = { "image/png", clips[i].data, clips[i].len }; wl_copy_data(&d, 1); }
    else { wl_copy(clips[i].data); }
    Toplevel *t = toplevel_last_focused();
    popup_close();
    if (!t) return;
    const char *id = t->app_id;
    paste_terminal = strcasestr(id, "term") || strcasestr(id, "foot") || strcasestr(id, "kitty") ||
                     strcasestr(id, "alacritty") || strcasestr(id, "konsole");
    paste_at = now_s() + 0.15;
}

enum { ID_CLIP=800, ID_CLIP_PIN, ID_CLIP_DEL, ID_CLIP_CLEAR };
void x11_open_clipboard(void){}

void x11_draw_clipboard(Win *w, Ui *u, float t)
{
    (void)t; float ph = 420; float pw = 360; float x = (float)w->width - pw - 12; float y = (float)w->height - ph - TASKBAR_H - 8;
    lay_begin(u,(float)w->width,(float)w->height);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) }, .padding = {12,12,12,12}, .childGap=8 },
                   .floating = AT(roundf(x), roundf(y)), .custom = lay_decor(panel_decor(12)) }) {
        lay_label(FW_SEMIBOLD, 14, T.text, _("Clipboard"));
        if (nclips==0) lay_label(FW_REGULAR, 13, T.text2, _("Copy something to see it here."));
        else {
            for (int i=0;i<nclips;i++) {
                char pv[120]; pv[0]=0; if(clips[i].image) snprintf(pv,sizeof pv,"%s",_("Picture")); else { size_t j=0; for(size_t k=0;k<clips[i].len && j+1<sizeof pv;k++){ unsigned char ch=(unsigned char)clips[i].data[k]; if(ch=='\r') continue; if(ch=='\n'||ch=='\t') ch=' '; pv[j++]=(char)ch;} pv[j]=0; }
                bool hot = ui_hot(u, ID_CLIP, i);
                CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = {10,10,8,8} },
                               .custom = lay_decor((Decor){ .radius=8, .hit=ID_CLIP, .arg=i, .fill = hot?T.subtle:BLANK }) }) {
                    lay_label(FW_REGULAR, 12, T.text, pv[0]?pv:_("(empty)"));
                }
            }
            lay_space(FIXED(0), GROW);
            lay_button(pw-24, 32, ID_CLIP_CLEAR, 0, _("Clear all"), "delete", false);
        }
    }
    lay_end();
}

void x11_click_clipboard(Ui *u, const Hit *h, const Event *e)
{
    (void)u; (void)e;
    if (h->id == ID_CLIP) use_clip(h->arg);
    else if (h->id == ID_CLIP_CLEAR) { while (nclips > 0) forget(nclips-1); wl_copy_clear(); popup_redraw(); }
}

bool x11_key_clipboard(const Event *e){ (void)e; return false; }

