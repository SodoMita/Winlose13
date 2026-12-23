#include <dirent.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_TRUETYPE_TABLES_H

#include <fontconfig/fontconfig.h>

#include "config.h"
#include "font.h"
#include "rlgl.h"
#include "util.h"

/* ---------------------------------------------------------------- faces */

enum { F_SEGOE, F_ICONS, F_INTER, NFACES = F_INTER + FW_COUNT }; // F_INTER + weight

typedef struct {
    FT_Face face;
    bool tried;
    float em;        // em size for a UI size of 1
    float cap;       // cap height / em
    FT_MM_Var *var;  // variation axes of a variable font
    int em26, wght, opsz; // what the face is set up for now
} Face;

static FT_Library ft;
static Face faces[NFACES];

static const char *inter_files[FW_COUNT] = {
    "Inter-Regular.otf", "Inter-Medium.otf", "Inter-SemiBold.otf", "Inter-Bold.otf",
    "InterDisplay-SemiBold.otf", "InterDisplay-Light.otf",
};
// Segoe's variable weight for each FontWeight. Windows uses no Medium.
static const int segoe_weight[FW_COUNT] = { 400, 400, 600, 700, 600, 300 };

static bool find_in(const char *dir, const char *const *names, char *out, size_t n, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *e;
    bool found = false;
    while (!found && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode))
            found = depth < 4 && find_in(path, names, out, n, depth + 1);
        else
            for (int i = 0; names[i] && !found; i++)
                if (!strcasecmp(e->d_name, names[i])) str_copy(out, n, path), found = true;
    }
    closedir(d);
    return found;
}

// A font installed for the user or the system, by file name.
static bool find_installed(const char *const *names, char *out, size_t n)
{
    char dir[1024];
    snprintf(dir, sizeof dir, "%s/fonts", xdg_data_home());
    if (find_in(dir, names, out, n, 0)) return true;
    const char *home = getenv("HOME");
    snprintf(dir, sizeof dir, "%s/.fonts", home ? home : "");
    return find_in(dir, names, out, n, 0) || find_in("/usr/local/share/fonts", names, out, n, 0) ||
           find_in("/usr/share/fonts", names, out, n, 0);
}

static bool find_fc_font(const char *name, char *out, size_t n, int *face_index)
{
    if (!FcInit()) return false;
    FcPattern *pat = FcNameParse((const FcChar8 *)name);
    if (!pat) return false;
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res = FcResultNoMatch;
    FcPattern *m = FcFontMatch(NULL, pat, &res);
    bool ok = false;
    if (m) {
        FcChar8 *file = NULL;
        int idx = 0;
        if (FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch && file) {
            FcPatternGetInteger(m, FC_INDEX, 0, &idx);
            str_copy(out, n, (const char *)file);
            if (face_index) *face_index = idx;
            ok = out[0] != 0;
        }
        FcPatternDestroy(m);
    }
    FcPatternDestroy(pat);
    return ok;
}

static Face *face_for(int i)
{
    Face *f = &faces[i];
    if (f->tried) return f->face ? f : NULL;
    f->tried = true;
    if (!ft && FT_Init_FreeType(&ft)) return NULL;

    static const char *const segoe[] = { "SegoeUI-VF.ttf", "SegUIVar.ttf", NULL }; // download, Windows
    static const char *const icons[] = { "SegoeFluentIcons.ttf", "Segoe Fluent Icons.ttf", "SegoeIcons.ttf", NULL };
    char path[1024] = "";
    int face_index = 0;
    const char *family = cfg.font_family[0] ? cfg.font_family : "system";

    if (i == F_ICONS) {
        if (!find_installed(icons, path, sizeof path)) return NULL;
    } else if (i == F_SEGOE) {
        if (!strcmp(family, "inter")) return NULL; // use per-weight Inter faces
        if (!strcmp(family, "segoe")) {
            if (!find_installed(segoe, path, sizeof path)) return NULL;
        } else if (!strcmp(family, "system")) {
            find_fc_font("sans-serif", path, sizeof path, &face_index);
            if (!path[0] && !find_installed(segoe, path, sizeof path)) return NULL;
        } else {
            /* Custom family name from system fonts. */
            find_fc_font(family, path, sizeof path, &face_index);
            if (!path[0]) find_fc_font("sans-serif", path, sizeof path, &face_index);
            if (!path[0]) return NULL;
        }
    } else {
        snprintf(path, sizeof path, "%s/fonts/%s", asset_dir(), inter_files[i - F_INTER]);
    }

    if (FT_New_Face(ft, path, face_index, &f->face)) {
        f->face = NULL;
        return NULL;
    }
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    bool is_inter = i >= F_INTER || !strncasecmp(base, "Inter", 5);
    f->em = is_inter ? 0.91f : 1.0f; // Inter is tuned to match Segoe's optical size
    const TT_OS2 *os2 = FT_Get_Sfnt_Table(f->face, FT_SFNT_OS2);
    f->cap = os2 && os2->sCapHeight > 0 ? (float)os2->sCapHeight / f->face->units_per_EM : 0.7f;
    if (FT_HAS_MULTIPLE_MASTERS(f->face) && FT_Get_MM_Var(f->face, &f->var)) f->var = NULL;
    return f;
}

static void set_up(Face *f, int em26, int wght, int opsz)
{
    if (f->var && (f->wght != wght || f->opsz != opsz)) {
        FT_Fixed at[16];
        FT_UInt n = f->var->num_axis > 16 ? 16 : f->var->num_axis;
        for (FT_UInt a = 0; a < n; a++) {
            const FT_Var_Axis *axis = &f->var->axis[a];
            FT_Fixed v = axis->def;
            if (axis->tag == FT_MAKE_TAG('w', 'g', 'h', 't')) v = (FT_Fixed)wght << 16;
            if (axis->tag == FT_MAKE_TAG('o', 'p', 's', 'z')) v = (FT_Fixed)opsz << 14; // quarters of a point
            at[a] = v < axis->minimum ? axis->minimum : v > axis->maximum ? axis->maximum : v;
        }
        FT_Set_Var_Design_Coordinates(f->face, n, at);
        f->wght = wght;
        f->opsz = opsz;
        f->em26 = 0;
    }
    if (f->em26 != em26) {
        FT_Set_Char_Size(f->face, 0, em26, 72, 72); // at 72 dpi a point is a pixel
        f->em26 = em26;
    }
}

/* ---------------------------------------------------------------- render settings */

typedef struct {
    bool antialias;
    bool hinting;
    int hint_style;   // FC_HINT_*
    int rgba;         // FC_RGBA_*
    bool smooth;      // SDF-similar: no hinting, linear filtering
} FontSettings;

static FontSettings font_settings;
static bool font_settings_ready;

static void font_settings_load(void)
{
    font_settings = (FontSettings){ .antialias = true, .hinting = true, .hint_style = FC_HINT_SLIGHT,
                                    .rgba = FC_RGBA_UNKNOWN, .smooth = false };
    font_settings_ready = true;

    const char *mode = cfg.font_render[0] ? cfg.font_render : "system";
    if (!strcmp(mode, "smooth") || !strcmp(mode, "sdf")) {
        font_settings.smooth = true;
        font_settings.hinting = false;
        font_settings.hint_style = FC_HINT_NONE;
        font_settings.rgba = FC_RGBA_NONE;
        return;
    }
    if (!strcmp(mode, "sharp")) {
        /* No hinting: preserves pixelated/straight-line fonts as designed. */
        font_settings.hinting = false;
        font_settings.hint_style = FC_HINT_NONE;
        font_settings.antialias = true;
        return;
    }

    /* "system" (default): follow fontconfig/font settings. */
    if (!FcInit()) return;
    FcPattern *pat = FcPatternCreate();
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res = FcResultNoMatch;
    FcPattern *m = FcFontMatch(NULL, pat, &res);
    if (m) {
        FcBool b = FcTrue;
        if (FcPatternGetBool(m, FC_ANTIALIAS, 0, &b) == FcResultMatch) font_settings.antialias = (b != FcFalse);
        if (FcPatternGetBool(m, FC_HINTING, 0, &b) == FcResultMatch) font_settings.hinting = (b != FcFalse);
        int v = FC_HINT_SLIGHT;
        if (FcPatternGetInteger(m, FC_HINT_STYLE, 0, &v) == FcResultMatch) font_settings.hint_style = v;
        if (FcPatternGetInteger(m, FC_RGBA, 0, &v) == FcResultMatch) font_settings.rgba = v;
        FcPatternDestroy(m);
    }
    FcPatternDestroy(pat);
}

static FontSettings *settings_get(void)
{
    if (!font_settings_ready) font_settings_load();
    return &font_settings;
}

/* ---------------------------------------------------------------- atlas */

#define ATLAS 1024
#define SLOTS 8192

typedef struct {
    uint64_t key;
    uint16_t x, y, w, h;
    int16_t left, top;
    float adv; // physical pixels
} Glyph;

static Glyph cache[SLOTS];
static int ncached;
static Texture2D atlas;
static int pen_x = 1, pen_y = 1, row_h;
static unsigned char coverage[256];

static void atlas_reset(void)
{
    rlDrawRenderBatchActive();
    memset(cache, 0, sizeof cache);
    ncached = 0;
    pen_x = pen_y = 1;
    row_h = 0;
}

void font_reload(void)
{
    font_settings_ready = false;
    if (atlas.id) {
        rlDrawRenderBatchActive();
        UnloadTexture(atlas);
        atlas = (Texture2D){ 0 };
    }
    atlas_reset();
    for (int i = 0; i < NFACES; i++) {
        if (faces[i].var && ft) FT_Done_MM_Var(ft, faces[i].var);
        if (faces[i].face) FT_Done_Face(faces[i].face);
        faces[i] = (Face){ 0 };
    }
}

static void atlas_init(void)
{
    Image img = { .data = calloc(ATLAS * ATLAS, 2), .width = ATLAS, .height = ATLAS, .mipmaps = 1,
                  .format = PIXELFORMAT_UNCOMPRESSED_GRAY_ALPHA };
    atlas = LoadTextureFromImage(img);
    free(img.data);
    SetTextureFilter(atlas, settings_get()->smooth ? TEXTURE_FILTER_BILINEAR : TEXTURE_FILTER_POINT);
    // A little extra contrast, as text rendering on Windows adds.
    for (int i = 0; i < 256; i++) coverage[i] = (unsigned char)lroundf(powf(i / 255.0f, 0.86f) * 255);
}

static FT_Int32 load_flags(const Face *f)
{
    const FontSettings *s = settings_get();
    FT_Int32 flags = FT_LOAD_NO_BITMAP;
    if (f == &faces[F_ICONS]) return flags | FT_LOAD_NO_HINTING; // symbols, not body text

    if (!s->antialias) return flags | FT_LOAD_TARGET_MONO;
    if (!s->hinting || s->hint_style == FC_HINT_NONE) return flags | FT_LOAD_NO_HINTING;
    if (s->hint_style == FC_HINT_SLIGHT) return flags | FT_LOAD_TARGET_LIGHT;
    return flags | FT_LOAD_TARGET_NORMAL;
}

static unsigned char bitmap_alpha(const FT_Bitmap *bm, int x, int y)
{
    if (x < 0 || y < 0 || x >= (int)bm->width || y >= (int)bm->rows) return 0;
    const unsigned char *row = bm->buffer + y * bm->pitch;
    if (bm->pixel_mode == FT_PIXEL_MODE_MONO)
        return (row[x >> 3] & (0x80 >> (x & 7))) ? 255 : 0;
    return row[x];
}

// Glyph `gi` of a face at a UI size, rasterised into the atlas on first use.
static const Glyph *glyph(Face *f, int wght, float size, int scale, FT_UInt gi)
{
    int em26 = (int)lroundf(size * f->em * scale * 64);
    int opsz = 0; // the optical size in quarter points, as Windows picks it
    if (f->var) opsz = (int)lroundf(size * 3), opsz = opsz < 20 ? 20 : opsz > 144 ? 144 : opsz;
    else wght = 0;
    uint64_t key = (uint64_t)(f - faces + 1) << 58 | (uint64_t)wght << 48 | (uint64_t)opsz << 40 |
                   (uint64_t)em26 << 20 | gi;
    unsigned slot = (unsigned)((key * 0x9E3779B97F4A7C15ull) >> 51);
    for (unsigned i = slot; cache[i % SLOTS].key; i++)
        if (cache[i % SLOTS].key == key) return &cache[i % SLOTS];

    if (!atlas.id) atlas_init();
    set_up(f, em26, wght, opsz);
    FT_Int32 flags = load_flags(f);
    FT_Render_Mode mode = (!settings_get()->antialias && f != &faces[F_ICONS]) ? FT_RENDER_MODE_MONO
                                                                              : FT_RENDER_MODE_NORMAL;
    if (FT_Load_Glyph(f->face, gi, flags) || FT_Render_Glyph(f->face->glyph, mode)) return NULL;
    const FT_GlyphSlot g = f->face->glyph;
    const FT_Bitmap *bm = &g->bitmap;
    int w = (int)(bm->width + 1) & ~1, h = (int)bm->rows; // even widths keep rows 4-byte aligned
    if (w > ATLAS - 2 || h > ATLAS - 2) return NULL;

    if (pen_x + w + 1 > ATLAS) pen_x = 1, pen_y += row_h + 1, row_h = 0;
    if (pen_y + h + 1 > ATLAS || ncached > SLOTS * 3 / 4) {
        rlDrawRenderBatchActive(); // queued glyphs must be drawn before their pixels change
        atlas_reset();
    }
    if (w && h) {
        unsigned char *px = calloc((size_t)w * h, 2);
        if (!px) return NULL;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                px[(y * w + x) * 2] = 255;
                px[(y * w + x) * 2 + 1] = coverage[bitmap_alpha(bm, x, y)];
            }
        UpdateTextureRec(atlas, (Rectangle){ (float)pen_x, (float)pen_y, (float)w, (float)h }, px);
        free(px);
    }
    Glyph *entry;
    for (unsigned i = slot;; i++)
        if (!cache[i % SLOTS].key) {
            entry = &cache[i % SLOTS];
            break;
        }
    *entry = (Glyph){ key, (uint16_t)pen_x, (uint16_t)pen_y, (uint16_t)w, (uint16_t)h,
                      (int16_t)g->bitmap_left, (int16_t)g->bitmap_top, g->linearHoriAdvance / 65536.0f };
    ncached++;
    if (w && h) pen_x += w + 1;
    if (h > row_h) row_h = h;
    return entry;
}

// (px, py) is the glyph's origin on the baseline, in physical pixels.
static void put(const Glyph *g, int px, int py, int scale, Color c)
{
    if (!g->w || !g->h) return;
    float s = (float)scale;
    Rectangle src = { g->x, g->y, g->w, g->h };
    Rectangle dst = { (px + g->left) / s, (py - g->top) / s, g->w / s, g->h / s };
    DrawTexturePro(atlas, src, dst, (Vector2){ 0, 0 }, 0, c);
}

/* ---------------------------------------------------------------- text */

float font_run(FontWeight w, float size, float x, float y, Color c, const char *s, bool draw, int scale)
{
    Face *inter = face_for(F_INTER + w), *primary = face_for(F_SEGOE);
    if (!primary) primary = inter;
    if (!primary) return 0;
    int base = (int)lroundf((y + size / 2 + primary->cap * primary->em * size / 2) * scale); // capitals centred
    float pen = 0;
    for (const char *p = s; *p;) {
        int n = 0;
        int cp = GetCodepointNext(p, &n);
        p += n > 0 ? n : 1;
        if (cp == '\n') continue;
        bool tab = cp == '\t';
        Face *f = primary;
        FT_UInt gi = FT_Get_Char_Index(f->face, tab ? ' ' : cp);
        if (!gi && inter && inter != primary && (gi = FT_Get_Char_Index(inter->face, cp))) f = inter;
        if (!gi) gi = FT_Get_Char_Index(f->face, '?');
        const Glyph *g = glyph(f, segoe_weight[w], size, scale, gi);
        if (!g) continue;
        if (draw && !tab) put(g, (int)lroundf((x + pen) * scale), base, scale, c);
        pen += g->adv * (tab ? 4 : 1) / scale;
    }
    return pen;
}

bool font_icon(unsigned cp, float x, float y, float size, Color c, int scale)
{
    Face *f = face_for(F_ICONS);
    if (!f) return false;
    FT_UInt gi = FT_Get_Char_Index(f->face, cp);
    const Glyph *g = gi ? glyph(f, 0, size, scale, gi) : NULL;
    if (!g) return false;
    // The icons sit in the em square with the baseline at its bottom.
    float ascent = (float)f->face->ascender / f->face->units_per_EM;
    int px = (int)lroundf(x * scale + (size * scale - g->adv) / 2);
    put(g, px, (int)lroundf((y + size * ascent) * scale), scale, c);
    return true;
}
