#include <string.h>

#include "gfx.h"
#include "ime.h"
#include "unicode.h"
#include "util.h"

static bool wanted; // a field drew itself in this frame
static float cx, cy, ch;
static char preedit[512];
static int preedit_caret = -1;

void ime_field(float x, float y, float height)
{
    Vector2 o = gfx_offset();
    wanted = true;
    cx = x + o.x;
    cy = y + o.y;
    ch = height;
}

const char *ime_preedit(void) { return preedit; }

int ime_compose(const char *text, int at, char *out, size_t n, int *end)
{
    snprintf(out, n, "%.*s%s%s", at, text, preedit, text + at);
    int l = (int)strlen(out), stop = at + (int)strlen(preedit);
    if (end) *end = stop < l ? stop : l;
    int caret = preedit_caret >= 0 && preedit_caret <= (int)strlen(preedit) ? at + preedit_caret : stop;
    return caret < l ? caret : l;
}

void ime_frame_begin(void) { wanted = false; }

bool ime_frame_field(float *x, float *y, float *height)
{
    if (wanted) *x = cx, *y = cy, *height = ch;
    return wanted;
}

void ime_set_preedit(const char *s, int caret)
{
    str_copy(preedit, sizeof preedit, s ? s : "");
    preedit_caret = caret;
}

void ime_commit(Win *w, const char *s)
{
    // Events carry a few bytes each, so long commits go in pieces.
    while (s && *s && w && !w->dead && w->event) {
        Event e = { .type = EV_KEY };
        const char *p = s;
        while (*p) {
            const char *next = p;
            uc_decode(&next);
            if (next - s >= (long)sizeof e.text) break;
            p = next;
        }
        if (p == s) break;
        memcpy(e.text, s, p - s);
        s = p;
        w->event(w, &e);
    }
}
