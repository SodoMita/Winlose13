// Font family picker: lists system font families (fontconfig), plus built-ins.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <fontconfig/fontconfig.h>

#include "app.h"
#include "config.h"
#include "font.h"
#include "util.h"

#define PAD 16
#define ROW_H 32

enum { ID_FIND = 10, ID_ROW, ID_DEFAULT, ID_CANCEL, ID_APPLY };

typedef struct { char *label, *value; } Item;

static Item *items;
static int nitems, capitems;
static int sel = -1;
static float scroll, scroll_max, view_h;
static Smooth smooth;
static TextField search;
static int loading = 2;

static void add_item(const char *label, const char *value)
{
    if (nitems == capitems) items = realloc(items, (size_t)(capitems = capitems * 2 + 128) * sizeof *items);
    items[nitems].label = strdup(label);
    items[nitems].value = strdup(value);
    nitems++;
}

static int item_cmp(const void *a, const void *b)
{
    const Item *x = a, *y = b;
    return strcasecmp(x->label, y->label);
}

static bool is_builtin(const char *v)
{
    return !strcmp(v, "system") || !strcmp(v, "segoe") || !strcmp(v, "inter");
}

static void rebuild(void)
{
    for (int i = 0; i < nitems; i++) { free(items[i].label); free(items[i].value); }
    nitems = 0;

    if (!search.text[0] || str_icontains("System default sans-serif", search.text) || str_icontains(_("System default (sans-serif)"), search.text))
        add_item(_("System default (sans-serif)"), "system");
    if (!search.text[0] || str_icontains("Segoe UI Winlose13", search.text) || str_icontains(_("Segoe UI (Winlose13)"), search.text))
        add_item(_("Segoe UI (Winlose13)"), "segoe");
    if (!search.text[0] || str_icontains("Inter bundled", search.text) || str_icontains(_("Inter (bundled)"), search.text))
        add_item(_("Inter (bundled)"), "inter");

    if (FcInit()) {
        FcPattern *pat = FcPatternCreate();
        FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, FC_STYLE, NULL);
        FcFontSet *fs = FcFontList(NULL, pat, os);
        if (os) FcObjectSetDestroy(os);
        if (pat) FcPatternDestroy(pat);
        if (fs) {
            int start = nitems;
            for (int i = 0; i < fs->nfont; i++) {
                FcChar8 *family = NULL;
                if (FcPatternGetString(fs->fonts[i], FC_FAMILY, 0, &family) != FcResultMatch || !family) continue;
                const char *name = (const char *)family;
                if (!name[0] || name[0] == '.') continue;
                if (!strcmp(name, "sans-serif") || !strcmp(name, "serif") || !strcmp(name, "monospace")) continue;
                if (search.text[0] && !str_icontains(name, search.text)) continue;
                bool dup = false;
                for (int j = 0; j < nitems; j++) if (!strcmp(items[j].value, name)) { dup = true; break; }
                if (!dup) add_item(name, name);
            }
            if (nitems > start) qsort(items + start, (size_t)(nitems - start), sizeof *items, item_cmp);
            FcFontSetDestroy(fs);
        }
    }

    sel = -1;
    for (int i = 0; i < nitems; i++)
        if (!strcmp(items[i].value, cfg.font_family)) { sel = i; break; }
}

static void apply(void)
{
    if (sel < 0 || sel >= nitems) return;
    str_copy(cfg.font_family, sizeof cfg.font_family, items[sel].value);
    config_save();
    font_reload();
    shell_send("reload");
}

static void choose_system(void)
{
    str_copy(cfg.font_family, sizeof cfg.font_family, "system");
    config_save();
    font_reload();
    shell_send("reload");
    rebuild();
}

static void paint_row(Rectangle r, const void *data)
{
    (void)r; (void)data;
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height;
    float inner = W - PAD * 2;
    if (loading && !--loading) rebuild();
    (void)paint_row;

    float head = PAD + 26 + 10 + 34 + 10;
    float foot = 56;
    view_h = fmaxf(ROW_H * 3, H - head - foot);
    float content_h = nitems * ROW_H;
    scroll_max = fmaxf(0, content_h - view_h);
    if (smooth_step(&smooth, &scroll, scroll_max)) app_redraw();
    scroll = fmaxf(0, fminf(scroll, scroll_max));

    const char *cur = (!cfg.font_family[0] || !strcmp(cfg.font_family, "system")) ? _("System default")
                    : !strcmp(cfg.font_family, "segoe") ? "Segoe UI" : !strcmp(cfg.font_family, "inter") ? "Inter"
                    : cfg.font_family;

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) }, .padding = { PAD, PAD, PAD, 0 } } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(inner), FIXED(26) }, .childAlignment.y = CENTER_Y } }) {
            lay_label(FW_SEMIBOLD, 17, T.text, _("Font family"));
            lay_space(GROW, FIXED(0));
            lay_label(FW_REGULAR, 12, T.text2, cur);
        }
        lay_space(FIXED(0), FIXED(10));
        lay_field(inner, 34, ID_FIND, (LayField){ .field = &search, .placeholder = _("Search fonts"), .focused = true,
                                                  .size = 13.5f, .pad = 34, .glyph = "search", .glyph_x = 11 });
        lay_space(FIXED(0), FIXED(10));

        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(inner), FIXED(view_h) } },
                       .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
            int first = (int)(scroll / ROW_H);
            int visible = (int)(view_h / ROW_H) + 2;
            lay_space(FIXED(0), FIXED((float)first * ROW_H));
            for (int i = first; i < nitems && i < first + visible; i++) {
                bool on = i == sel;
                bool current = !strcmp(items[i].value, cfg.font_family);
                Decor row = { .radius = 4, .hit = ID_ROW, .arg = i,
                              .fill = on ? T.accent_soft : ui_hot(u, ID_ROW, i) ? T.subtle : BLANK };
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(inner), FIXED(ROW_H) }, .padding = { 10, 10, 0, 0 },
                                           .childAlignment.y = CENTER_Y, .childGap = 8 },
                               .custom = lay_decor(row) }) {
                    lay_label(FW_REGULAR, 13.5f, T.text, items[i].label);
                    lay_space(GROW, FIXED(0));
                    if (current) lay_label(FW_SEMIBOLD, 11.5f, T.accent, _("Current"));
                }
            }
            if (!nitems)
                lay_label_center(FW_REGULAR, 13, T.text2, loading ? _("Loading fonts…") : _("No fonts match"));
        }

        CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(inner), FIXED(foot) }, .childGap = 8, .childAlignment.y = CENTER_Y } }) {
            lay_button(fmaxf(130, ceilf(gfx_text_w(FW_MEDIUM, 13, _("System default"))) + 24), 32, ID_DEFAULT, 0,
                       _("System default"), NULL, false);
            lay_space(GROW, FIXED(0));
            lay_button(96, 32, ID_CANCEL, 0, _("Close"), NULL, false);
            lay_button(96, 32, ID_APPLY, 0, _("Apply"), NULL, sel >= 0);
        }
    }
    lay_end();
    ui_scrollbar((Rectangle){ PAD, head, inner + 8, view_h }, content_h, scroll);
    if (loading) app_redraw();
}

static void click(Ui *u, const Hit *h, const Event *e)
{
    (void)u;
    switch (h->id) {
    case ID_ROW:
        sel = h->arg;
        if (e->clicks >= 2) { apply(); app_quit(); }
        break;
    case ID_DEFAULT: choose_system(); break;
    case ID_CANCEL: app_quit(); break;
    case ID_APPLY: apply(); app_quit(); break;
    }
}

static bool key(const Event *e)
{
    if (e->sym == XKB_KEY_Escape) {
        if (search.text[0]) { tf_set(&search, ""); rebuild(); app_redraw(); }
        else app_quit();
        return true;
    }
    if (e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) {
        if (sel < 0 && nitems > 0) sel = 0;
        apply();
        app_quit();
        return true;
    }
    if (e->sym == XKB_KEY_Down) { if (sel < nitems - 1) { sel++; app_redraw(); } return true; }
    if (e->sym == XKB_KEY_Up) { if (sel > 0) { sel--; app_redraw(); } return true; }

    char before[sizeof search.text];
    str_copy(before, sizeof before, search.text);
    if (!tf_key(&search, e)) return false;
    if (strcmp(before, search.text)) {
        rebuild();
        if (nitems > 0 && search.text[0]) sel = 0;
        app_redraw();
    }
    return true;
}

static void scroll_ev(const Event *e) { smooth_event(&smooth, &scroll, e, scroll_max); }

static void init(int argc, char **argv)
{
    (void)argc; (void)argv;
    config_load();
}

const AppDef fontpicker_app = {
    .name = "fontpick",
    .title = N_("Font family"),
    .width = 520,
    .height = 640,
    .init = init,
    .draw = draw,
    .click = click,
    .key = key,
    .scroll = scroll_ev,
};
