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

#include <hb.h>
#include <hb-ot.h>

#include "config.h"
#include "font.h"
#include "rlgl.h"
#include "unicode.h"
#include "util.h"

/* ---------------------------------------------------------------- faces */

// F_INTER + weight; fallbacks cover scripts the UI font lacks, such as Chinese.
#define NFALLBACK 16
enum { F_SEGOE, F_ICONS, F_INTER, F_FALLBACK = F_INTER + FW_COUNT, NFACES = F_FALLBACK + NFALLBACK };

typedef struct {
    FT_Face face;
    bool tried;
    float em;        // em size for a UI size of 1
    float cap;       // cap height / em
    FT_MM_Var *var;  // variation axes of a variable font
    int em26, wght, opsz; // what the face is set up for now
    char path[1024];
    int index;
    hb_font_t *hb;   // for shaping, created when first needed
    bool bold, cjk;  // fallbacks: what they were chosen for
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

static bool open_face(Face *f, const char *path, int face_index, bool inter)
{
    if (FT_New_Face(ft, path, face_index, &f->face)) {
        f->face = NULL;
        return false;
    }
    str_copy(f->path, sizeof f->path, path);
    f->index = face_index;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    // Inter is tuned to match Segoe's optical size.
    f->em = inter || !strncasecmp(base, "Inter", 5) ? 0.91f : 1.0f;
    const TT_OS2 *os2 = FT_Get_Sfnt_Table(f->face, FT_SFNT_OS2);
    f->cap = os2 && os2->sCapHeight > 0 ? (float)os2->sCapHeight / f->face->units_per_EM : 0.7f;
    if (FT_HAS_MULTIPLE_MASTERS(f->face) && FT_Get_MM_Var(f->face, &f->var)) f->var = NULL;
    return true;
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

    return open_face(f, path, face_index, i >= F_INTER) ? f : NULL;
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

static int nfallback;
static void shape_reset(void);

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
    shape_reset();
    for (int i = 0; i < NFACES; i++) {
        if (faces[i].var && ft) FT_Done_MM_Var(ft, faces[i].var);
        if (faces[i].face) FT_Done_Face(faces[i].face);
        if (faces[i].hb) hb_font_destroy(faces[i].hb);
        faces[i] = (Face){ 0 };
    }
    nfallback = 0;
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
static void face_params(const Face *f, float size, int scale, int *em26, int *wght, int *opsz)
{
    *em26 = (int)lroundf(size * f->em * scale * 64);
    *opsz = 0; // the optical size in quarter points, as Windows picks it
    if (f->var) *opsz = (int)lroundf(size * 3), *opsz = *opsz < 20 ? 20 : *opsz > 144 ? 144 : *opsz;
    else *wght = 0;
}

static const Glyph *glyph(Face *f, int wght, float size, int scale, FT_UInt gi)
{
    int em26, opsz;
    face_params(f, size, scale, &em26, &wght, &opsz);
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

/* ---------------------------------------------------------------- fallback */

static char cjk_lang[8];

void font_set_language(const char *tag)
{
    const char *lang = !tag ? "" : tag;
    const char *cjk = !strncmp(lang, "ja", 2) ? "ja" : !strncmp(lang, "ko", 2) ? "ko"
                    : !strncasecmp(lang, "zh_TW", 5) || !strncasecmp(lang, "zh_HK", 5) ||
                      !strncasecmp(lang, "zh-TW", 5) || !strncasecmp(lang, "zh-HK", 5) ? "zh-tw" : "zh-cn";
    if (strcmp(cjk, cjk_lang)) {
        str_copy(cjk_lang, sizeof cjk_lang, cjk);
        font_reload();
    }
}

static const char *language(void)
{
    if (!cjk_lang[0]) {
        const char *l = getenv("LC_ALL");
        if (!l || !*l) l = getenv("LC_CTYPE");
        if (!l || !*l) l = getenv("LANG");
        str_copy(cjk_lang, sizeof cjk_lang, "zh-cn");
        if (l && !strncmp(l, "ja", 2)) str_copy(cjk_lang, sizeof cjk_lang, "ja");
        if (l && !strncmp(l, "ko", 2)) str_copy(cjk_lang, sizeof cjk_lang, "ko");
        if (l && (!strncmp(l, "zh_TW", 5) || !strncmp(l, "zh_HK", 5))) str_copy(cjk_lang, sizeof cjk_lang, "zh-tw");
    }
    return cjk_lang;
}

// Whether f has a glyph for each codepoint of the n bytes at s (joiners need none).
static bool covers(const Face *f, const char *s, int n)
{
    for (const char *p = s; p < s + n;) {
        unsigned c = uc_decode(&p);
        if (c == 0x200C || c == 0x200D || (c >= 0xFE00 && c <= 0xFE0F)) continue;
        if (!FT_Get_Char_Index(f->face, c)) return false;
    }
    return true;
}

// The file fontconfig would use for `cp`, if it has an outline for it.
static bool match_font(unsigned cp, bool bold, char *path, size_t n, int *index)
{
    if (!FcInit()) return false;
    FcPattern *pat = FcPatternCreate();
    FcCharSet *cs = FcCharSetCreate();
    FcCharSetAddChar(cs, cp);
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)"sans-serif");
    FcPatternAddCharSet(pat, FC_CHARSET, cs);
    FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    if (bold) FcPatternAddInteger(pat, FC_WEIGHT, FC_WEIGHT_BOLD);
    if (uc_is_cjk(cp)) FcPatternAddString(pat, FC_LANG, (const FcChar8 *)language());
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res = FcResultNoMatch;
    FcPattern *m = FcFontMatch(NULL, pat, &res);
    bool ok = false;
    FcChar8 *file = NULL;
    FcCharSet *has = NULL;
    FcBool scalable = FcFalse;
    if (m && FcPatternGetCharSet(m, FC_CHARSET, 0, &has) == FcResultMatch && FcCharSetHasChar(has, cp) &&
        FcPatternGetBool(m, FC_SCALABLE, 0, &scalable) == FcResultMatch && scalable &&
        FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) {
        str_copy(path, n, (const char *)file);
        *index = 0;
        FcPatternGetInteger(m, FC_INDEX, 0, index);
        ok = true;
    }
    if (m) FcPatternDestroy(m);
    FcCharSetDestroy(cs);
    FcPatternDestroy(pat);
    return ok;
}

// A face for the character at s, which the UI fonts do not have.
static Face *fallback(const char *s, int n, unsigned first, bool bold)
{
    static struct { unsigned key; int face; } seen[1024]; // by codepoint and weight
    unsigned key = (first << 1 | bold) + 1, slot = (key * 2654435761u) >> 22;
    if (seen[slot].key == key) {
        Face *f = seen[slot].face < 0 ? NULL : &faces[seen[slot].face];
        if (!f) return NULL;
        if (f->face && covers(f, s, n)) return f;
    }
    bool cjk = uc_is_cjk(first);
    Face *found = NULL;
    for (int i = 0; i < nfallback && !found; i++) {
        Face *f = &faces[F_FALLBACK + i];
        if (f->bold == bold && f->cjk == cjk && covers(f, s, n)) found = f;
    }
    char path[1024];
    int index;
    if (!found && match_font(first, bold, path, sizeof path, &index)) {
        for (int i = 0; i < nfallback && !found; i++) {
            Face *f = &faces[F_FALLBACK + i];
            if (f->index == index && !strcmp(f->path, path)) found = f;
        }
        if (!found && nfallback < NFALLBACK) {
            Face *f = &faces[F_FALLBACK + nfallback];
            if (open_face(f, path, index, false)) {
                f->tried = true;
                f->bold = bold;
                f->cjk = cjk;
                nfallback++;
                found = f;
            }
        }
    }
    seen[slot].key = key;
    seen[slot].face = found ? (int)(found - faces) : -1;
    return found;
}

/* ---------------------------------------------------------------- shaping */

typedef struct {
    Face *face;  // NULL for a tab, which only advances
    unsigned gi;
    float x, y;  // physical pixels: from the start, and up from the baseline
    float advance;
    int cluster; // byte offset of the character
} Placed;

typedef struct {
    Placed *g;
    int n, cap;
    float width; // physical pixels
} Shaped;

static void add_placed(Shaped *out, Placed p)
{
    if (out->n == out->cap) {
        int cap = out->cap ? out->cap * 2 : 64;
        Placed *g = realloc(out->g, sizeof *g * cap);
        if (!g) return;
        out->g = g;
        out->cap = cap;
    }
    out->g[out->n++] = p;
}

static hb_font_t *hb_for(Face *f)
{
    if (!f->hb) {
        hb_blob_t *blob = hb_blob_create_from_file_or_fail(f->path);
        if (!blob) return NULL;
        hb_face_t *face = hb_face_create(blob, f->index & 0xFFFF);
        f->hb = hb_font_create(face);
        hb_ot_font_set_funcs(f->hb);
        hb_face_destroy(face);
        hb_blob_destroy(blob);
    }
    return f->hb;
}

// Latin, Cyrillic and Greek are set without kerning or ligatures, as Windows
// does, so text fields measure exactly what they draw.
static bool plain_script(hb_script_t s)
{
    return s == HB_SCRIPT_LATIN || s == HB_SCRIPT_CYRILLIC || s == HB_SCRIPT_GREEK || s == HB_SCRIPT_COMMON;
}

static void shape_run(Face *f, Face *primary, FontWeight w, float size, int scale, const char *s, int len,
                      int from, int to, hb_script_t script, Shaped *out)
{
    static hb_buffer_t *buf;
    if (!buf) buf = hb_buffer_create();
    hb_font_t *font = hb_for(f);
    if (!font) return;
    int em26, opsz, wght = segoe_weight[w];
    face_params(f, size, scale, &em26, &wght, &opsz);
    hb_font_set_scale(font, em26, em26);
    if (f->var) {
        hb_variation_t at[2] = { { HB_TAG('w', 'g', 'h', 't'), (float)wght }, { HB_TAG('o', 'p', 's', 'z'), opsz / 4.0f } };
        hb_font_set_variations(font, at, 2);
    }
    hb_buffer_clear_contents(buf);
    hb_buffer_add_utf8(buf, s, len, from, to - from);
    hb_buffer_set_script(buf, script);
    hb_buffer_set_language(buf, hb_language_from_string(language(), -1));
    hb_buffer_guess_segment_properties(buf);
    static const hb_feature_t plain[] = {
        { HB_TAG('k', 'e', 'r', 'n'), 0, 0, (unsigned)-1 }, { HB_TAG('l', 'i', 'g', 'a'), 0, 0, (unsigned)-1 },
        { HB_TAG('c', 'l', 'i', 'g'), 0, 0, (unsigned)-1 }, { HB_TAG('c', 'a', 'l', 't'), 0, 0, (unsigned)-1 },
    };
    hb_shape(font, buf, plain, plain_script(script) ? 4 : 0);
    unsigned n;
    const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &n);
    const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &n);
    for (unsigned i = 0; i < n; i++) {
        Placed p = { f, info[i].codepoint, out->width + pos[i].x_offset / 64.0f, pos[i].y_offset / 64.0f,
                     pos[i].x_advance / 64.0f, (int)info[i].cluster };
        if (!p.gi) { // no font has it
            p.face = primary;
            p.gi = FT_Get_Char_Index(primary->face, '?');
            const Glyph *q = glyph(primary, segoe_weight[w], size, scale, p.gi);
            p.advance = q ? q->adv : 0;
        }
        out->width += p.advance;
        add_placed(out, p);
    }
}

// Lays out s (NUL-terminated, len bytes) from x = 0.
static void shape(Face *primary, Face *inter, FontWeight w, float size, int scale, const char *s, int len,
                  Shaped *out)
{
    out->n = 0;
    out->width = 0;
    bool bold = w == FW_SEMIBOLD || w == FW_BOLD;
    Face *run = NULL;
    hb_script_t script = HB_SCRIPT_COMMON;
    int from = 0;
    hb_unicode_funcs_t *uf = hb_unicode_funcs_get_default();
    for (int i = 0, next; i <= len; i = next) {
        Face *f = NULL;
        hb_script_t sc = HB_SCRIPT_COMMON;
        next = i < len ? uc_next_grapheme(s, i) : len + 1;
        if (i < len && s[i] != '\t' && s[i] != '\n' && s[i] != '\r') {
            const char *p = s + i;
            unsigned first = uc_decode(&p);
            // Chinese punctuation is in the UI font too, but has to match the text.
            if (uc_is_cjk(first)) f = fallback(s + i, next - i, first, bold);
            if (!f && first < 0x80) f = primary;
            if (!f && covers(primary, s + i, next - i)) f = primary;
            if (!f && inter && inter != primary && covers(inter, s + i, next - i)) f = inter;
            if (!f) f = fallback(s + i, next - i, first, bold);
            if (!f) f = primary;
            for (p = s + i; p < s + next && sc == HB_SCRIPT_COMMON;) {
                hb_script_t c = hb_unicode_script(uf, uc_decode(&p));
                if (c != HB_SCRIPT_INHERITED && c != HB_SCRIPT_UNKNOWN) sc = c;
            }
        }
        if (run && f == run && (sc == HB_SCRIPT_COMMON || script == HB_SCRIPT_COMMON || sc == script)) {
            if (script == HB_SCRIPT_COMMON) script = sc;
            continue;
        }
        if (run) shape_run(run, primary, w, size, scale, s, len, from, i, script, out);
        run = f;
        script = sc;
        from = i;
        if (i < len && s[i] == '\t') { // four spaces
            const Glyph *space = glyph(primary, segoe_weight[w], size, scale, FT_Get_Char_Index(primary->face, ' '));
            Placed p = { NULL, 0, out->width, 0, space ? space->adv * 4 : 0, i };
            out->width += p.advance;
            add_placed(out, p);
        }
    }
}

// Shaping the same label every frame would be wasted work.
#define SHAPE_SLOTS 1024
#define SHAPE_LONG 512
static struct {
    uint64_t key;
    char *text;
    Shaped shaped;
} shape_cache[SHAPE_SLOTS];

static void shape_reset(void)
{
    for (int i = 0; i < SHAPE_SLOTS; i++) {
        free(shape_cache[i].text);
        free(shape_cache[i].shaped.g);
        memset(&shape_cache[i], 0, sizeof shape_cache[i]);
    }
}

static const Shaped *shaped(Face *primary, Face *inter, FontWeight w, float size, int scale, const char *s)
{
    size_t len = strlen(s);
    if (len > SHAPE_LONG) {
        static Shaped long_text;
        shape(primary, inter, w, size, scale, s, (int)len, &long_text);
        return &long_text;
    }
    uint64_t key = 1469598103934665603ull;
    for (size_t i = 0; i < len; i++) key = (key ^ (unsigned char)s[i]) * 1099511628211ull;
    union { float f; uint32_t u; } bits = { size };
    key = (key ^ (uint64_t)bits.u << 8 ^ (uint64_t)w << 4 ^ (uint64_t)scale) * 1099511628211ull;
    unsigned slot = (unsigned)(key >> 54); // 10 bits
    if (shape_cache[slot].key == key && shape_cache[slot].text && !strcmp(shape_cache[slot].text, s))
        return &shape_cache[slot].shaped;
    free(shape_cache[slot].text);
    shape_cache[slot].text = strdup(s);
    shape_cache[slot].key = key;
    shape(primary, inter, w, size, scale, s, (int)len, &shape_cache[slot].shaped);
    return &shape_cache[slot].shaped;
}

/* ---------------------------------------------------------------- text */

static bool ui_faces(FontWeight w, Face **primary, Face **inter)
{
    *inter = face_for(F_INTER + w);
    *primary = face_for(F_SEGOE);
    if (!*primary) *primary = *inter;
    return *primary != NULL;
}

float font_run(FontWeight w, float size, float x, float y, Color c, const char *s, bool draw, int scale)
{
    Face *primary, *inter;
    if (!ui_faces(w, &primary, &inter)) return 0;
    const Shaped *t = shaped(primary, inter, w, size, scale, s);
    if (draw) {
        int base = (int)lroundf((y + size / 2 + primary->cap * primary->em * size / 2) * scale); // capitals centred
        for (int i = 0; i < t->n; i++) {
            const Placed *p = &t->g[i];
            if (!p->face) continue;
            const Glyph *g = glyph(p->face, segoe_weight[w], size, scale, p->gi);
            if (g) put(g, (int)lroundf(x * scale + p->x), base - (int)lroundf(p->y), scale, c);
        }
    }
    return t->width / scale;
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
