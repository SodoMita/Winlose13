// Image viewer: fit / zoom / pan, browse the folder, rotate, set wallpaper.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "app.h"
#include "../recent.h"

#define TOOL_H 52

enum { ID_PREV = 10, ID_NEXT, ID_ZIN, ID_ZOUT, ID_FIT, ID_ROTATE, ID_WALL, ID_CANVAS };

static char **files;
static int nfiles, current;
static Texture2D tex;
static Image image;
static float zoom = 0, pan_x, pan_y;    // zoom 0 = fit to window
static float press_x, press_y, start_pan_x, start_pan_y;
static char failed[1200];

static bool is_picture(const char *name)
{
    const char *d = strrchr(name, '.');
    return d && (!strcasecmp(d, ".webp") || !strcasecmp(d, ".png") || !strcasecmp(d, ".jpg") || !strcasecmp(d, ".jpeg") ||
                 !strcasecmp(d, ".gif") || !strcasecmp(d, ".qoi"));
}

static int by_name(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }

static void retitle(void)
{
    if (!nfiles) {
        app_set_title(_("Photos"));
        return;
    }
    char title[300];
    const char *base = strrchr(files[current], '/');
    // i18n: a picture's name in the window title
    snprintf(title, sizeof title, _("%s — Photos"), base ? base + 1 : files[current]);
    app_set_title(title);
}

static void show(int i)
{
    if (!nfiles) return;
    current = (i + nfiles) % nfiles;
    if (tex.id) UnloadTexture(tex);
    tex = (Texture2D){ 0 };
    if (image.data) UnloadImage(image);
    image = gfx_load_image(files[current]);
    failed[0] = 0;
    if (!image.data) str_copy(failed, sizeof failed, files[current]);
    else {
        if (image.width > 4096 || image.height > 4096) {
            float k = 4096.0f / fmaxf(image.width, image.height);
            ImageResize(&image, (int)(image.width * k), (int)(image.height * k));
        }
        tex = LoadTextureFromImage(image);
        SetTextureFilter(tex, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(tex, TEXTURE_WRAP_CLAMP);
    }
    zoom = 0;
    pan_x = pan_y = 0;
    retitle();
    app_redraw();
}

static void add_file(const char *p)
{
    files = realloc(files, sizeof *files * (nfiles + 1));
    files[nfiles++] = strdup(p);
}

static void open_target(const char *target)
{
    char dir[1200], file[1200] = "";
    str_copy(dir, sizeof dir, target);
    if (!dir_exists(dir)) {
        str_copy(file, sizeof file, target);
        char *s = strrchr(dir, '/');
        if (s) *s = 0;
        else str_copy(dir, sizeof dir, ".");
    }
    DIR *d = opendir(dir[0] ? dir : "/");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' || !is_picture(e->d_name)) continue;
            char p[1500];
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            add_file(p);
        }
        closedir(d);
    }
    qsort(files, nfiles, sizeof *files, by_name);
    int index = 0;
    for (int i = 0; i < nfiles; i++)
        if (!strcmp(files[i], file)) index = i;
    if (file[0] && (!nfiles || strcmp(files[index], file))) {
        add_file(file);
        index = nfiles - 1;
    }
    show(index);
    if (file[0] && file_exists(file)) recent_opened("winlose-photos", file);
}

// In full screen (F11) only the picture is shown, edge to edge.
static float bar_h(void) { return app_win->fullscreen ? 0 : TOOL_H; }

static float fit_zoom(float w, float h)
{
    if (!tex.id) return 1;
    float margin = app_win->fullscreen ? 0 : 32;
    return fminf(1.0f, fminf((w - margin) / tex.width, (h - margin) / tex.height));
}

static void set_zoom(float z, float anchor_x, float anchor_y)
{
    if (!tex.id) return;
    float W = app_win->width, H = app_win->height - bar_h();
    float old = zoom > 0 ? zoom : fit_zoom(W, H);
    z = fminf(8.0f, fmaxf(0.05f, z));
    float cx = W / 2 + pan_x, cy = H / 2 + pan_y;
    pan_x += (anchor_x - cx) * (1 - z / old);
    pan_y += (anchor_y - cy) * (1 - z / old);
    zoom = z;
}

static void set_wallpaper(void)
{
    char *real = realpath(files[current], NULL);
    config_load();
    str_copy(cfg.wallpaper, sizeof cfg.wallpaper, real ? real : files[current]);
    free(real);
    config_save();
    shell_send("reload");
    app_alert(_("Wallpaper changed"), _("This picture is now your desktop background."));
}

static void tool(int id, const char *glyph, bool enabled)
{
    lay_icon_button(36, 34, id, 0, glyph, 17, enabled);
}

static void gap(float w) { lay_space(FIXED(w), FIXED(0)); }

static void paint_canvas(Rectangle canvas, const void *data)
{
    (void)data;
    if (tex.id) {
        float z = zoom > 0 ? zoom : fit_zoom(canvas.width, canvas.height);
        float tw = tex.width * z, th = tex.height * z;
        Rectangle dst = { roundf(canvas.x + (canvas.width - tw) / 2 + pan_x),
                          roundf(canvas.y + (canvas.height - th) / 2 + pan_y), tw, th };
        gfx_push_clip(canvas);
        DrawTexturePro(tex, (Rectangle){ 0, 0, (float)tex.width, (float)tex.height }, dst, (Vector2){ 0, 0 }, 0, WHITE);
        gfx_pop_clip();
    } else
        gfx_text_center(FW_REGULAR, 14, canvas, T.text2,
                        failed[0] ? _("This picture can't be opened.") : _("There are no pictures in this folder."));
}

// Prev/next on the left, the file details, then the tools on the right.
static void toolbar(float W)
{
    // Narrow windows shorten "Set as wallpaper" to an icon and drop the file details.
    bool narrow = W < 440;
    float x = W - (narrow ? 46 : 146); // where the wallpaper button starts
    bool zoom_tools = x - 166 >= 88;    // the scroll wheel and +/- keys zoom too
    float room = x - (zoom_tools ? 166 : 86) - 8 - 94;
    char info[96] = "";
    if (nfiles) {
        snprintf(info, sizeof info, _("%d of %d"), current + 1, nfiles);
        if (tex.id) {
            char full[96];
            snprintf(full, sizeof full, "%s  ·  %d × %d", info, tex.width, tex.height);
            if (gfx_text_w(FW_REGULAR, 12.5f, full) <= room) str_copy(info, sizeof info, full);
        }
        if (gfx_text_w(FW_REGULAR, 12.5f, info) > room) info[0] = 0;
    }

    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(TOOL_H - 1) }, .padding = { 10, 10, 9, 0 } } }) {
        tool(ID_PREV, "chevron-left", nfiles > 1);
        gap(2);
        tool(ID_NEXT, "chevron-right", nfiles > 1);
        gap(10);
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 0, 0, 11, 0 } } }) {
            if (info[0]) lay_text(FW_REGULAR, 12.5f, T.text2, info);
        }
        if (zoom_tools) {
            tool(ID_ZOUT, "minus", tex.id != 0);
            gap(4);
            tool(ID_ZIN, "plus", tex.id != 0);
            gap(4);
        }
        tool(ID_FIT, "maximize", tex.id != 0);
        gap(4);
        tool(ID_ROTATE, "refresh", tex.id != 0);
        gap(10);
        if (narrow)
            tool(ID_WALL, "image", tex.id != 0);
        else
            CLAY_AUTO_ID({ .layout.padding = { 0, 0, 1, 0 } }) {
                lay_button(fmaxf(136, ceilf(gfx_text_w(FW_MEDIUM, 13, _("Set as wallpaper"))) + 24), 32, tex.id ? ID_WALL : 0, 0,
                   _("Set as wallpaper"), NULL, false);
            }
    }
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height;
    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) } } }) {
        if (!w->fullscreen)
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(TOOL_H) } },
                           .custom = lay_decor((Decor){ .fill = T.sidebar }) }) {
                toolbar(W);
                lay_line();
            }
        Decor canvas = { .fill = w->fullscreen ? BLACK : T.dark ? gfx_rgb(0x1F1F1F) : gfx_rgb(0xF3F3F3),
                         .hit = ID_CANVAS, .paint = paint_canvas };
        CLAY_AUTO_ID({ .layout.sizing = { GROW, GROW }, .custom = lay_decor(canvas) }) {}
    }
    lay_end();
}

static void rotate(void)
{
    if (!image.data) return;
    ImageRotateCW(&image);
    UnloadTexture(tex);
    tex = LoadTextureFromImage(image);
    SetTextureFilter(tex, TEXTURE_FILTER_BILINEAR);
    SetTextureWrap(tex, TEXTURE_WRAP_CLAMP);
    zoom = 0;
    pan_x = pan_y = 0;
}

static void zoom_by(float factor)
{
    float z = zoom > 0 ? zoom : fit_zoom(app_win->width, app_win->height - bar_h());
    set_zoom(z * factor, app_win->width / 2.0f, (app_win->height - bar_h()) / 2.0f);
}

static void click(Ui *u, const Hit *h, const Event *e)
{
    switch (h->id) {
    case ID_PREV: show(current - 1); break;
    case ID_NEXT: show(current + 1); break;
    case ID_ZIN: zoom_by(1.25f); break;
    case ID_ZOUT: zoom_by(0.8f); break;
    case ID_FIT: zoom = 0, pan_x = pan_y = 0; break;
    case ID_ROTATE: rotate(); break;
    case ID_WALL: set_wallpaper(); break;
    case ID_CANVAS:
        if (e->clicks == 2 && app_win->fullscreen) win_set_fullscreen(app_win, false);
        else if (e->clicks == 2) {
            if (zoom > 0) zoom = 0, pan_x = pan_y = 0;
            else set_zoom(1, e->x, e->y - bar_h());
        }
        break;
    }
}

static void press(Ui *u, const Hit *h, const Event *e)
{
    press_x = e->x;
    press_y = e->y;
    start_pan_x = pan_x;
    start_pan_y = pan_y;
}

static void drag(const Hit *h, const Event *e)
{
    if (h->id != ID_CANVAS || e->type != EV_MOTION || zoom <= 0) return;
    pan_x = start_pan_x + e->x - press_x;
    pan_y = start_pan_y + e->y - press_y;
}

static bool key(const Event *e)
{
    switch (e->sym) {
    case XKB_KEY_Left: show(current - 1); return true;
    case XKB_KEY_Right: show(current + 1); return true;
    case XKB_KEY_plus:
    case XKB_KEY_equal: zoom_by(1.25f); return true;
    case XKB_KEY_minus: zoom_by(0.8f); return true;
    case XKB_KEY_0: zoom = 0, pan_x = pan_y = 0; return true;
    case XKB_KEY_r: rotate(); return true;
    case XKB_KEY_Escape:
        if (app_win->fullscreen) win_set_fullscreen(app_win, false);
        return true;
    }
    return false;
}

static void scroll_zoom(const Event *e)
{
    float z = zoom > 0 ? zoom : fit_zoom(app_win->width, app_win->height - bar_h());
    if (e->scroll) set_zoom(z * (e->scroll < 0 ? 1.15f : 1 / 1.15f), e->x, e->y - bar_h());
}

static void init(int argc, char **argv)
{
    open_target(argc > 0 ? argv[0] : user_dir("PICTURES"));
}

const AppDef photos_app = {
    .name = "photos", .title = N_("Photos"), .retitle = retitle, .width = 900, .height = 600, .init = init, .draw = draw, .click = click,
    .press = press, .drag = drag, .key = key, .scroll = scroll_zoom,
};
