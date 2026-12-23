// Icon themes, per-item choices and the drawing of both; see icons.h.
#define _GNU_SOURCE
#include <cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <librsvg/rsvg.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "i18n.h"
#include "config.h"
#include "gfx.h"
#include "icons.h"
#include "rlgl.h"
#include "util.h"

#define LENGTH(a) ((int)(sizeof(a) / sizeof *(a)))

/* ---------------------------------------------------------------- string maps */

typedef struct {
    char *key;
    void *val;
} Slot;

typedef struct {
    Slot *slots;
    size_t cap, n; // cap is a power of two
} Map;

static Slot *map_slot(Slot *slots, size_t cap, const char *key)
{
    uint64_t h = 1469598103934665603ull;
    for (const char *p = key; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ull;
    size_t i = (size_t)h & (cap - 1);
    while (slots[i].key && strcmp(slots[i].key, key)) i = (i + 1) & (cap - 1);
    return &slots[i];
}

static bool map_get(const Map *m, const char *key, void **val)
{
    if (!m->cap) return false;
    Slot *s = map_slot(m->slots, m->cap, key);
    if (!s->key) return false;
    *val = s->val;
    return true;
}

static void map_put(Map *m, const char *key, void *val)
{
    if (m->n * 2 >= m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 64;
        Slot *slots = calloc(cap, sizeof *slots);
        for (size_t i = 0; i < m->cap; i++)
            if (m->slots[i].key) *map_slot(slots, cap, m->slots[i].key) = m->slots[i];
        free(m->slots);
        m->slots = slots;
        m->cap = cap;
    }
    Slot *s = map_slot(m->slots, m->cap, key);
    if (!s->key) {
        s->key = strdup(key);
        m->n++;
    }
    s->val = val;
}

static void map_clear(Map *m, void (*drop)(void *))
{
    for (size_t i = 0; i < m->cap; i++)
        if (m->slots[i].key) {
            if (drop && m->slots[i].val) drop(m->slots[i].val);
            free(m->slots[i].key);
        }
    free(m->slots);
    *m = (Map){ 0 };
}

/* ---------------------------------------------------------------- files */

#define MAX_DATA 24

static char data[MAX_DATA][600]; // the XDG data directories, the user's first
static int ndata;

static void find_data_dirs(void)
{
    ndata = 0;
    str_copy(data[ndata++], sizeof data[0], xdg_data_home());
    const char *dirs = getenv("XDG_DATA_DIRS");
    if (!dirs || !*dirs) dirs = "/usr/local/share:/usr/share";
    while (*dirs && ndata < MAX_DATA) {
        const char *e = strchrnul(dirs, ':');
        if (e > dirs) {
            snprintf(data[ndata], sizeof data[0], "%.*s", (int)(e - dirs), dirs);
            bool seen = false;
            for (int i = 0; i < ndata; i++) seen |= !strcmp(data[i], data[ndata]);
            ndata += !seen;
        }
        dirs = *e ? e + 1 : e;
    }
}

// ~/.icons and the icons folder of every data directory.
static int icon_bases(char out[][600])
{
    int n = 0;
    snprintf(out[n++], 600, "%s/.icons", home_dir());
    for (int i = 0; i < ndata; i++) snprintf(out[n++], 600, "%.580s/icons", data[i]);
    return n;
}

// Where people put themes of their own; only these may be removed.
static bool user_base(const char *base)
{
    char own[600];
    snprintf(own, sizeof own, "%s/.icons", home_dir());
    if (!strcmp(base, own)) return true;
    snprintf(own, sizeof own, "%.580s/icons", xdg_data_home());
    return !strcmp(base, own);
}

static char *read_text(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char *text = NULL;
    size_t len = 0, cap = 0, got;
    do {
        if (cap - len < 4096) text = realloc(text, (cap = cap ? cap * 2 : 16384));
        got = fread(text + len, 1, cap - len - 1, f);
        len += got;
    } while (got && len < (1 << 22));
    fclose(f);
    text[len] = 0;
    return text;
}

// Calls fn for every "key=value" line, with the section it is in. Writes into text.
static void parse_ini(char *text, void (*fn)(const char *section, const char *key, const char *value, void *ud), void *ud)
{
    const char *section = "";
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        line[strcspn(line, "\r")] = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (*line == '#' || !*line) continue;
        if (*line == '[') {
            char *end = strrchr(line, ']');
            if (end) *end = 0;
            section = line + 1;
            continue;
        }
        char *eq = strchr(line, '='), *v;
        if (!eq) continue;
        for (v = eq + 1; *v == ' ' || *v == '\t'; v++) {}
        while (eq > line && (eq[-1] == ' ' || eq[-1] == '\t')) eq--;
        *eq = 0;
        fn(section, line, v, ud);
    }
}

/* ---------------------------------------------------------------- themes */

typedef struct {
    char *sub; // "48x48/apps"
    int size, scale, min, max, threshold;
    char type; // 'F'ixed, 'S'calable or 'T'hreshold
    IconContext context;
} IconDir;

typedef struct {
    char *path; // <base>/<theme>/<sub>
    int dir;    // which IconDir
} RealDir;

typedef struct {
    int size, scale, *order; // indices into real, best first
} SizeOrder;

typedef struct {
    char id[64], inherits[256];
    IconDir *dirs;
    int ndirs, capdirs;
    RealDir *real; // the subdirectories that exist, in every base directory
    int nreal, capreal;
    SizeOrder orders[12];
    int norders, next_order;
} IconSet;

typedef struct {
    char name[64], comment[160], inherits[256];
    char *listed; // ",a,b,c," from Directories and ScaledDirectories
    IconSet *set;
} IndexFile;

static IconContext context_of(const char *s)
{
    static const struct { const char *name; IconContext context; } names[] = {
        { "Applications", ICON_APPS }, { "Apps", ICON_APPS }, { "Places", ICON_PLACES }, { "Devices", ICON_DEVICES },
        { "MimeTypes", ICON_MIMETYPES }, { "Actions", ICON_ACTIONS }, { "Status", ICON_STATUS },
    };
    for (int i = 0; i < LENGTH(names); i++)
        if (!strcasecmp(s, names[i].name)) return names[i].context;
    return ICON_OTHER;
}

static IconDir *add_dir(IconSet *s, const char *sub)
{
    if (s->ndirs == s->capdirs) s->dirs = realloc(s->dirs, (s->capdirs = s->capdirs * 2 + 32) * sizeof *s->dirs);
    IconDir *d = &s->dirs[s->ndirs++];
    *d = (IconDir){ .sub = strdup(sub), .scale = 1, .threshold = 2, .type = 'T', .context = ICON_OTHER };
    return d;
}

static void index_line(const char *section, const char *key, const char *value, void *ud)
{
    IndexFile *x = ud;
    if (!strcmp(section, "Icon Theme")) {
        if (!strcmp(key, "Name")) str_copy(x->name, sizeof x->name, value);
        else if (!strcmp(key, "Comment")) str_copy(x->comment, sizeof x->comment, value);
        else if (!strcmp(key, "Inherits")) str_copy(x->inherits, sizeof x->inherits, value);
        else if (!strcmp(key, "Directories") || !strcmp(key, "ScaledDirectories")) {
            char *old = x->listed, *joined = NULL;
            if (asprintf(&joined, "%s%s,", old ? old : ",", value) >= 0) {
                x->listed = joined;
                free(old);
            }
        }
        return;
    }
    if (!x->set || !section[0]) return;
    IconSet *s = x->set;
    IconDir *d = s->ndirs && !strcmp(s->dirs[s->ndirs - 1].sub, section) ? &s->dirs[s->ndirs - 1] : add_dir(s, section);
    if (!strcmp(key, "Size")) d->size = atoi(value);
    else if (!strcmp(key, "Scale")) d->scale = atoi(value) > 0 ? atoi(value) : 1;
    else if (!strcmp(key, "MinSize")) d->min = atoi(value);
    else if (!strcmp(key, "MaxSize")) d->max = atoi(value);
    else if (!strcmp(key, "Threshold")) d->threshold = atoi(value);
    else if (!strcmp(key, "Type")) d->type = value[0];
    else if (!strcmp(key, "Context")) d->context = context_of(value);
}

// The index.theme of a theme, from the first base directory that has one.
static bool read_index(const char *id, IndexFile *x)
{
    static char bases[MAX_DATA + 1][600];
    int n = icon_bases(bases);
    for (int i = 0; i < n; i++) {
        char path[900];
        snprintf(path, sizeof path, "%s/%s/index.theme", bases[i], id);
        char *text = read_text(path);
        if (!text) continue;
        parse_ini(text, index_line, x);
        free(text);
        return true;
    }
    return false;
}

// Themes without an index.theme (usually a lone hicolor in the home folder):
// take the usual <size>/<context> layout.
static void guess_dirs(IconSet *s, const char *root)
{
    DIR *a = opendir(root);
    struct dirent *e, *f;
    while (a && (e = readdir(a))) {
        int size = atoi(e->d_name);
        bool scalable = !strcmp(e->d_name, "scalable") || !strcmp(e->d_name, "symbolic");
        if (!size && !scalable) continue;
        char path[900];
        snprintf(path, sizeof path, "%s/%s", root, e->d_name);
        DIR *b = opendir(path);
        while (b && (f = readdir(b))) {
            if (f->d_name[0] == '.') continue;
            char sub[600];
            snprintf(sub, sizeof sub, "%s/%s", e->d_name, f->d_name);
            bool seen = false;
            for (int i = 0; i < s->ndirs; i++) seen |= !strcmp(s->dirs[i].sub, sub);
            if (seen) continue;
            IconDir *d = add_dir(s, sub);
            d->size = scalable ? 128 : size;
            d->type = scalable ? 'S' : 'F';
            d->min = 1;
            d->max = 1024;
            d->context = !strcmp(f->d_name, "apps") ? ICON_APPS
                       : !strcmp(f->d_name, "places") ? ICON_PLACES
                       : !strcmp(f->d_name, "mimetypes") ? ICON_MIMETYPES
                       : !strcmp(f->d_name, "actions") ? ICON_ACTIONS : ICON_OTHER;
        }
        if (b) closedir(b);
    }
    if (a) closedir(a);
}

static Map sets; // id -> IconSet*

static IconSet *load_set(const char *id)
{
    void *found;
    if (map_get(&sets, id, &found)) return found;
    IconSet *s = calloc(1, sizeof *s);
    str_copy(s->id, sizeof s->id, id);
    IndexFile x = { .set = s };
    bool indexed = read_index(id, &x);
    str_copy(s->inherits, sizeof s->inherits, x.inherits);

    static char bases[MAX_DATA + 1][600];
    int n = icon_bases(bases);
    if (indexed) { // keep only the listed directories
        int kept = 0;
        for (int i = 0; i < s->ndirs; i++) {
            IconDir d = s->dirs[i];
            char item[300];
            snprintf(item, sizeof item, ",%s,", d.sub);
            if (!x.listed || !strstr(x.listed, item) || d.size <= 0) {
                free(d.sub);
                continue;
            }
            if (d.min <= 0) d.min = d.size;
            if (d.max <= 0) d.max = d.size;
            s->dirs[kept++] = d;
        }
        s->ndirs = kept;
    } else
        for (int i = 0; i < n; i++) {
            char root[700];
            snprintf(root, sizeof root, "%s/%s", bases[i], id);
            guess_dirs(s, root);
        }
    free(x.listed);

    for (int i = 0; i < n; i++) {
        char root[700];
        snprintf(root, sizeof root, "%s/%s", bases[i], id);
        if (!dir_exists(root)) continue;
        for (int k = 0; k < s->ndirs; k++) {
            char path[1000];
            snprintf(path, sizeof path, "%s/%s", root, s->dirs[k].sub);
            if (!dir_exists(path)) continue;
            if (s->nreal == s->capreal) s->real = realloc(s->real, (s->capreal = s->capreal * 2 + 32) * sizeof *s->real);
            s->real[s->nreal++] = (RealDir){ strdup(path), k };
        }
    }
    map_put(&sets, id, s);
    return s;
}

static void drop_set(void *p)
{
    IconSet *s = p;
    for (int i = 0; i < s->ndirs; i++) free(s->dirs[i].sub);
    for (int i = 0; i < s->nreal; i++) free(s->real[i].path);
    for (int i = 0; i < s->norders; i++) free(s->orders[i].order);
    free(s->dirs);
    free(s->real);
    free(s);
}

// How badly a directory suits a size; 0 is a match.
static int distance(const IconDir *d, int size, int scale)
{
    int lo = d->type == 'S' ? d->min : d->type == 'F' ? d->size : d->size - d->threshold;
    int hi = d->type == 'S' ? d->max : d->type == 'F' ? d->size : d->size + d->threshold;
    if (d->scale == scale && size >= lo && size <= hi) return 0;
    int want = size * scale;
    lo *= d->scale;
    hi *= d->scale;
    int far = want < lo ? lo - want + 1 : want > hi ? (want - hi) * 2 + 1 : 1; // scaling down looks better than up
    // An @2x or @3x folder holds a smaller drawing made sharper, so a screen that
    // does not need it takes it last (Breeze's 16@3x is a line symbol).
    return d->scale > scale ? 4000 + far : far;
}

static int by_long(const void *a, const void *b)
{
    long d = *(const long *)a - *(const long *)b;
    return (d > 0) - (d < 0);
}

static const int *size_order(IconSet *s, int size, int scale)
{
    for (int i = 0; i < s->norders; i++)
        if (s->orders[i].size == size && s->orders[i].scale == scale) return s->orders[i].order;
    long *keys = malloc(s->nreal * sizeof *keys);
    int *order = malloc(s->nreal * sizeof *order);
    for (int i = 0; i < s->nreal; i++) {
        const IconDir *d = &s->dirs[s->real[i].dir];
        // On a tie the folder drawn for this scale wins: 16x16@2x is a small drawing, not a 32 px one.
        keys[i] = (long)(distance(d, size, scale) * 2 + (d->scale != scale)) * 100000 + i;
    }
    qsort(keys, s->nreal, sizeof *keys, by_long);
    for (int i = 0; i < s->nreal; i++) order[i] = (int)(keys[i] % 100000);
    free(keys);
    SizeOrder *slot;
    if (s->norders < LENGTH(s->orders)) slot = &s->orders[s->norders++];
    else {
        slot = &s->orders[s->next_order++ % LENGTH(s->orders)];
        free(slot->order);
    }
    *slot = (SizeOrder){ size, scale, order };
    return order;
}

static Map lookups; // "theme, name, size, scale" -> path, or NULL if it has none

static const char *set_find(IconSet *s, const char *name, int size, int scale)
{
    if (!s->nreal) return NULL;
    char key[512];
    snprintf(key, sizeof key, "%s\n%s\n%d\n%d", s->id, name, size, scale);
    void *known;
    if (map_get(&lookups, key, &known)) return known;
    const int *order = size_order(s, size, scale);
    char *found = NULL;
    for (int i = 0; i < s->nreal && !found; i++) {
        static const char *ext[] = { "svg", "png", "svgz" };
        for (int k = 0; k < 3 && !found; k++) {
            char path[1300];
            snprintf(path, sizeof path, "%s/%s.%s", s->real[order[i]].path, name, ext[k]);
            if (!access(path, R_OK)) found = strdup(path);
        }
    }
    map_put(&lookups, key, found);
    return found;
}

static const char *pixmap_find(const char *name)
{
    char key[300];
    snprintf(key, sizeof key, "\npixmaps\n%s", name);
    void *known;
    if (map_get(&lookups, key, &known)) return known;
    char *found = NULL;
    for (int i = 0; i < ndata && !found; i++) {
        static const char *ext[] = { "png", "svg" };
        for (int k = 0; k < 2 && !found; k++) {
            char path[1000];
            snprintf(path, sizeof path, "%s/pixmaps/%s.%s", data[i], name, ext[k]);
            if (!access(path, R_OK)) found = strdup(path);
        }
    }
    map_put(&lookups, key, found);
    return found;
}

/* ---------------------------------------------------------------- state */

#define MAX_CHAIN 24

static struct {
    bool ready, builtin;
    IconSet *chain[MAX_CHAIN]; // the theme, what it inherits, then hicolor
    int nchain;
    IconSet *extra[4]; // themes that applications' icons are often only in
    int nextra;
} st;
static unsigned generation;

static void custom_load(void);

static void chain_add(IconSet **chain, int *n, const char *id)
{
    if (!id[0] || !strcmp(id, "hicolor") || *n >= MAX_CHAIN - 1) return;
    for (int i = 0; i < *n; i++)
        if (!strcmp(chain[i]->id, id)) return;
    IconSet *s = load_set(id);
    chain[(*n)++] = s;
    char list[256];
    str_copy(list, sizeof list, s->inherits);
    for (char *save, *p = strtok_r(list, ", ", &save); p; p = strtok_r(NULL, ", ", &save)) chain_add(chain, n, p);
}

static int make_chain(IconSet **chain, const char *theme) // hicolor is always last
{
    int n = 0;
    if (theme) chain_add(chain, &n, theme);
    chain[n++] = load_set("hicolor");
    return n;
}

static void ensure(void)
{
    if (st.ready) return;
    st.ready = true;
    find_data_dirs();
    custom_load();
    const char *id = cfg.icon_theme;
    st.builtin = !id[0] || !strcmp(id, ICONS_BUILTIN) || !load_set(id)->nreal; // or uninstalled since
    st.nchain = make_chain(st.chain, st.builtin ? NULL : id);
    static const char *others[] = { "Adwaita", "breeze", "Papirus" };
    st.nextra = 0;
    for (int i = 0; i < LENGTH(others); i++) {
        bool in = false;
        for (int k = 0; k < st.nchain; k++) in |= !strcmp(st.chain[k]->id, others[i]);
        IconSet *s = in ? NULL : load_set(others[i]);
        if (s && s->nreal) st.extra[st.nextra++] = s;
    }
}

static const char *find_in(IconSet **chain, int n, const char *const *names, int size)
{
    int scale = gfx_scale();
    for (int t = 0; t < n; t++) // a theme's second choice beats its parent's first, as in GTK and KDE
        for (const char *const *name = names; *name; name++) {
            const char *path = set_find(chain[t], *name, size, scale);
            if (path) return path;
        }
    return NULL;
}

// Application icons may also come from pixmaps or a theme that is not in use.
static const char *find(const char *const *names, int size, bool app)
{
    const char *path = find_in(st.chain, st.nchain, names, size);
    if (path || !app) return path;
    for (const char *const *name = names; *name; name++)
        if ((path = pixmap_find(*name))) return path;
    return find_in(st.extra, st.nextra, names, size);
}

bool icons_themed(void)
{
    ensure();
    return !st.builtin;
}

/* ---------------------------------------------------------------- pictures */

enum { AS_IS, SYMBOL, SYMBOL_IF_PLAIN };

static Map textures; // "path, pixels, mode" -> Texture2D*
static bool tex_dark;
static Color tex_accent;

static void drop_texture(void *p)
{
    Texture2D *t = p;
    if (t->id) UnloadTexture(*t);
    free(t);
}

static void drop_textures(void)
{
    if (!textures.n) return;
    rlDrawRenderBatchActive(); // draws that are still queued use them
    map_clear(&textures, drop_texture);
}

// KDE's icons name their colours (ColorScheme-Text and so on). Give them ours,
// as KDE does, so that they follow dark mode and the accent colour.
static void colour_css(char *out, size_t n)
{
    const struct { const char *name; Color c; } scheme[] = {
        { "Text", T.text }, { "ButtonText", T.text }, { "ViewText", T.text },
        { "Background", T.window }, { "ViewBackground", T.window }, { "ButtonBackground", T.window },
        { "Highlight", T.accent }, { "Accent", T.accent }, { "HighlightedText", T.on_accent },
        { "PositiveText", T.success }, { "NeutralText", T.warning }, { "NegativeText", T.danger },
    };
    size_t len = 0;
    for (int i = 0; i < LENGTH(scheme) && len < n; i++)
        len += snprintf(out + len, n - len, ".ColorScheme-%s{color:#%02x%02x%02x!important}", scheme[i].name,
                        scheme[i].c.r, scheme[i].c.g, scheme[i].c.b);
}

static Image render_svg(const char *path, int px)
{
    Image img = { 0 };
    RsvgHandle *svg = rsvg_handle_new_from_file(path, NULL);
    if (!svg) return img;
    char css[1024];
    colour_css(css, sizeof css);
    rsvg_handle_set_stylesheet(svg, (const guint8 *)css, strlen(css), NULL);
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
    cairo_t *cr = cairo_create(surface);
    RsvgRectangle view = { 0, 0, px, px };
    if (rsvg_handle_render_document(svg, cr, &view, NULL)) {
        cairo_surface_flush(surface);
        const unsigned char *src = cairo_image_surface_get_data(surface);
        int stride = cairo_image_surface_get_stride(surface);
        unsigned char *dst = MemAlloc((unsigned)px * px * 4);
        for (int y = 0; y < px; y++)
            for (int x = 0; x < px; x++) { // premultiplied ARGB to straight RGBA
                uint32_t p;
                memcpy(&p, src + y * stride + x * 4, 4);
                unsigned a = p >> 24, c[3] = { p >> 16 & 255, p >> 8 & 255, p & 255 };
                unsigned char *d = dst + ((size_t)y * px + x) * 4;
                for (int i = 0; i < 3; i++) d[i] = a ? (unsigned char)(c[i] * 255 / a > 255 ? 255 : c[i] * 255 / a) : 0;
                d[3] = (unsigned char)a;
            }
        img = (Image){ dst, px, px, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
    }
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    g_object_unref(svg);
    return img;
}

static Image load_raster(const char *path, int px)
{
    Image img = gfx_load_image(path);
    if (!img.data) return img;
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    int big = img.width > img.height ? img.width : img.height;
    if (big > px) { // scale down here, where the filter is good; scaling up is left to the GPU
        int w = img.width * px / big, h = img.height * px / big;
        ImageResize(&img, w > 0 ? w : 1, h > 0 ? h : 1);
    }
    return img;
}

// True for a drawing in one colour, which can be tinted like a symbol.
static bool one_colour(const Image *img)
{
    const unsigned char *p = img->data;
    long total = (long)img->width * img->height, n = 0, off = 0, sum[3] = { 0 };
    for (long i = 0; i < total; i++)
        if (p[i * 4 + 3] > 96) {
            for (int c = 0; c < 3; c++) sum[c] += p[i * 4 + c];
            n++;
        }
    if (!n) return false;
    for (long i = 0; i < total; i++)
        if (p[i * 4 + 3] > 96)
            for (int c = 0; c < 3; c++)
                if (labs(p[i * 4 + c] - sum[c] / n) > 40) {
                    off++;
                    break;
                }
    return off * 32 < n; // a small mark in a second colour is more than anti-aliasing
}

static const Texture2D *texture(const char *path, float size, int mode)
{
    if (tex_dark != T.dark || ColorToInt(tex_accent) != ColorToInt(T.accent)) {
        drop_textures(); // recoloured icons follow the theme
        tex_dark = T.dark;
        tex_accent = T.accent;
    }
    int px = (int)roundf(size * gfx_scale());
    px = px < 1 ? 1 : px > 512 ? 512 : px;
    char key[1600];
    snprintf(key, sizeof key, "%s\n%d\n%d", path, px, mode);
    void *known;
    if (!map_get(&textures, key, &known)) {
        Texture2D *t = calloc(1, sizeof *t);
        const char *dot = strrchr(path, '.');
        bool svg = dot && (!strcasecmp(dot, ".svg") || !strcasecmp(dot, ".svgz"));
        Image img = svg ? render_svg(path, px) : load_raster(path, px);
        if (img.data && mode == SYMBOL_IF_PLAIN && !one_colour(&img)) {
            UnloadImage(img);
            img = (Image){ 0 };
        }
        if (img.data) {
            unsigned char *p = img.data;
            for (long i = 0; mode != AS_IS && i < (long)img.width * img.height; i++)
                p[i * 4] = p[i * 4 + 1] = p[i * 4 + 2] = 255; // only the shape; tinted when drawn
            *t = LoadTextureFromImage(img);
            SetTextureFilter(*t, TEXTURE_FILTER_BILINEAR);
            SetTextureWrap(*t, TEXTURE_WRAP_CLAMP);
            UnloadImage(img);
        }
        map_put(&textures, key, t);
        known = t;
    }
    const Texture2D *t = known;
    return t->id ? t : NULL;
}

static void draw_texture(const Texture2D *t, float x, float y, float size, Color tint)
{
    float s = (float)gfx_scale();
    float k = size / (float)(t->width > t->height ? t->width : t->height);
    float w = t->width * k, h = t->height * k;
    Rectangle dst = { roundf((x + (size - w) / 2) * s) / s, roundf((y + (size - h) / 2) * s) / s, w, h };
    DrawTexturePro(*t, (Rectangle){ 0, 0, (float)t->width, (float)t->height }, dst, (Vector2){ 0, 0 }, 0,
                   gfx_fade(tint, gfx_alpha));
}

static bool is_symbolic(const char *path)
{
    const char *base = strrchr(path, '/');
    return strstr(base ? base : path, "-symbolic") != NULL;
}

// An icon file as a picture; symbolic icons take the text colour.
static bool draw_path(const char *path, float x, float y, float size)
{
    if (is_symbolic(path)) {
        // Some themes (e.g. Windows XP SVG sets) name colourful icons "*-symbolic";
        // only recolour an icon that is actually a plain symbol.
        const Texture2D *t = texture(path, size, SYMBOL_IF_PLAIN);
        if (t) {
            draw_texture(t, x, y, size, T.text);
            return true;
        }
        t = texture(path, size, AS_IS);
        if (t) {
            draw_texture(t, x, y, size, WHITE);
            return true;
        }
        return false;
    }
    const Texture2D *t = texture(path, size, AS_IS);
    if (t) draw_texture(t, x, y, size, WHITE);
    return t != NULL;
}

/* ---------------------------------------------------------------- your choices */

static Map custom;  // key -> value, NULL once removed
static Map folders; // folder -> the icon in its .directory, or NULL

static void custom_path(char *out, size_t n) { snprintf(out, n, "%s/winlose13/icons.conf", xdg_config_home()); }

static void custom_put(const char *key, const char *value)
{
    void *old;
    if (map_get(&custom, key, &old)) free(old);
    map_put(&custom, key, value ? strdup(value) : NULL);
}

static void custom_load(void)
{
    map_clear(&custom, free);
    char path[700], line[3000];
    custom_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab = strchr(line, '\t');
        if (line[0] == '#' || !tab) continue;
        *tab = 0;
        custom_put(line, tab + 1);
    }
    fclose(f);
}

static int by_string(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

int icons_custom_keys(const char *const **out)
{
    ensure();
    static const char **keys;
    keys = realloc(keys, (custom.n + 1) * sizeof *keys);
    int n = 0;
    for (size_t i = 0; i < custom.cap; i++)
        if (custom.slots[i].key && custom.slots[i].val) keys[n++] = custom.slots[i].key;
    qsort(keys, n, sizeof *keys, by_string);
    *out = keys;
    return n;
}

static bool custom_save(void)
{
    char dir[600], path[700], tmp[720];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_config_home());
    mkdir_p(dir);
    custom_path(path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    fprintf(f, "# Icons chosen in Winlose13: what<TAB>icon name or file\n");
    const char *const *keys;
    int n = icons_custom_keys(&keys);
    for (int i = 0; i < n; i++) fprintf(f, "%s\t%s\n", keys[i], icons_custom(keys[i]));
    return fclose(f) == 0 && rename(tmp, path) == 0;
}

const char *icons_custom(const char *key)
{
    ensure();
    void *v;
    return map_get(&custom, key, &v) ? v : NULL;
}

// The icon KDE keeps in a folder's .directory file.
static const char *directory_icon(const char *folder)
{
    void *known;
    if (map_get(&folders, folder, &known)) return known;
    char path[1600], line[1500], value[1500] = "";
    snprintf(path, sizeof path, "%s/.directory", folder);
    struct stat s;
    FILE *f = stat(path, &s) == 0 && S_ISREG(s.st_mode) ? fopen(path, "r") : NULL;
    bool entry = false;
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') entry = !strcmp(line, "[Desktop Entry]");
        else if (entry && !strncmp(line, "Icon=", 5)) str_copy(value, sizeof value, line + 5);
    }
    if (f) fclose(f);
    char *icon = NULL;
    if (!strncmp(value, "./", 2)) {
        if (asprintf(&icon, "%s/%s", folder, value + 2) < 0) icon = NULL;
    } else if (value[0])
        icon = strdup(value);
    map_put(&folders, folder, icon);
    return icon;
}

// Sets (or with NULL removes) the Icon= line of a folder's .directory.
static bool write_directory_icon(const char *folder, const char *value)
{
    char path[1600], tmp[1620], line[2048];
    snprintf(path, sizeof path, "%s/.directory", folder);
    snprintf(tmp, sizeof tmp, "%s.winlose-tmp", path);
    FILE *in = fopen(path, "r");
    if (!in && !value) return true;
    FILE *out = fopen(tmp, "w");
    if (!out) {
        if (in) fclose(in);
        return false;
    }
    bool entry = false, written = false, other = false; // other: something besides our line
    while (in && fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') {
            entry = !strcmp(line, "[Desktop Entry]");
            other |= !entry;
            fprintf(out, "%s\n", line);
            if (entry && value && !written) written = fprintf(out, "Icon=%s\n", value) > 0;
            continue;
        }
        if (entry && !strncmp(line, "Icon=", 5)) continue;
        other |= line[0] != 0;
        fprintf(out, "%s\n", line);
    }
    if (in) fclose(in);
    if (value && !written) fprintf(out, "[Desktop Entry]\nIcon=%s\n", value);
    bool ok = fclose(out) == 0;
    if (ok && !value && !other) {
        unlink(tmp);
        return unlink(path) == 0;
    }
    if (ok && rename(tmp, path) == 0) return true;
    unlink(tmp);
    return false;
}

bool icons_set_custom(const char *key, const char *value)
{
    ensure();
    const char *stored = value;
    // The list of choices still records a folder whose icon went into .directory.
    if (!strncmp(key, "folder:", 7) && !access(key + 7, W_OK) && write_directory_icon(key + 7, value))
        stored = value ? ".directory" : NULL;
    custom_put(key, stored);
    map_clear(&folders, free);
    return custom_save();
}

static const char *folder_icon(const char *folder)
{
    char key[1500];
    snprintf(key, sizeof key, "folder:%s", folder);
    const char *c = icons_custom(key);
    return c && strcmp(c, ".directory") ? c : directory_icon(folder);
}

/* ---------------------------------------------------------------- kinds */

// What a theme calls the things that have bundled art, best first.
static const struct {
    const char *kind, *label;
    const char *names[6];
} kinds[] = {
    { "start", "Start button", { "start-here" } },
    { "computer", "This computer", { "computer", "computer-laptop", "user-desktop" } },
    { "home", "Home folder", { "user-home", "folder-home", "go-home" } },
    { "trash", "Trash, empty", { "user-trash", "trashcan_empty" } },
    { "trash-full", "Trash, full", { "user-trash-full", "trashcan_full" } },
    { "drive", "Drives", { "drive-harddisk", "drive-harddisk-system" } },
    { "folder", "Folders", { "folder", "inode-directory" } },
    { "folder-desktop", "Desktop folder", { "user-desktop", "folder-desktop" } },
    { "folder-documents", "Documents folder", { "folder-documents" } },
    { "folder-download", "Downloads folder", { "folder-download", "folder-downloads" } },
    { "folder-pictures", "Pictures folder", { "folder-pictures", "folder-images", "folder-image" } },
    { "folder-music", "Music folder", { "folder-music", "folder-sound" } },
    { "folder-videos", "Videos folder", { "folder-videos", "folder-video" } },
    { "file-text", "Text files", { "text-x-generic", "text-plain" } },
    { "file-code", "Source code", { "text-x-script", "text-x-source", "text-x-csrc" } },
    { "file-image", "Pictures", { "image-x-generic" } },
    { "file-audio", "Music and sounds", { "audio-x-generic" } },
    { "file-video", "Videos", { "video-x-generic" } },
    { "file-archive", "Archives", { "package-x-generic", "application-x-archive" } },
    { "file-doc", "Office documents", { "x-office-document", "application-pdf" } },
    { "file", "Other files", { "application-octet-stream", "unknown", "text-x-generic" } },
    { "files", "Files", { "system-file-manager", "org.kde.dolphin", "org.gnome.Nautilus" } },
    { "notepad", "Notepad", { "accessories-text-editor", "org.kde.kwrite", "org.gnome.TextEditor" } },
    { "calc", "Calculator", { "accessories-calculator", "org.gnome.Calculator", "kcalc" } },
    { "photos", "Photos", { "gwenview", "org.gnome.Loupe", "eog", "image-viewer", "multimedia-photo-viewer" } },
    { "settings", "Settings", { "preferences-system", "systemsettings", "org.gnome.Settings" } },
    { "monitor", "Task Manager", { "utilities-system-monitor", "org.kde.plasma-systemmonitor", "org.gnome.SystemMonitor" } },
    { "terminal", "Terminal", { "utilities-terminal", "org.kde.konsole", "org.gnome.Console" } },
    { "app", "Programs without an icon", { "application-x-executable" } },
};

static int kind_index(const char *kind)
{
    for (int i = 0; i < LENGTH(kinds); i++)
        if (!strcmp(kinds[i].kind, kind)) return i;
    return -1;
}

static const char *const *kind_names(const char *kind)
{
    int i = kind_index(kind);
    return i < 0 ? NULL : kinds[i].names;
}

static bool draw_spec(const char *spec, float x, float y, float size) // a chosen icon
{
    if (spec[0] == '/') return draw_path(spec, x, y, size);
    if (!strncmp(spec, "winlose:", 8)) {
        if (!gfx_has_art(spec + 8)) return false;
        gfx_art_builtin(spec + 8, x, y, size);
        return true;
    }
    const char *names[] = { spec, NULL };
    const char *path = find(names, (int)roundf(size), true);
    return path && draw_path(path, x, y, size);
}

bool icons_draw_named(const char *spec, float x, float y, float size)
{
    ensure();
    return draw_spec(spec, x, y, size);
}

static const char *kind_custom(const char *kind)
{
    char key[96];
    snprintf(key, sizeof key, "kind:%s", kind);
    const char *c = icons_custom(key);
    if (c) return c;
    snprintf(key, sizeof key, "app:winlose-%s", kind);
    return icons_custom(key);
}

static bool draw_kind(const char *kind, float x, float y, float size) // false: only the bundled art is left
{
    ensure();
    const char *c = kind_custom(kind);
    if (c && draw_spec(c, x, y, size)) return true;
    // The Start button keeps its logo unless another one is chosen.
    if (st.builtin || !strcmp(kind, "start")) return false;
    const char *const *names = kind_names(kind);
    const char *path = names ? find(names, (int)roundf(size), false) : NULL;
    return path && draw_path(path, x, y, size);
}

void gfx_appicon(const char *name, float x, float y, float size)
{
    if (!draw_kind(name, x, y, size)) gfx_art_builtin(name, x, y, size);
}

/* ---------------------------------------------------------------- file types */

// The shared MIME database, so that a theme can show each type as KDE does.
typedef struct {
    char *pattern, *mime;
    int weight;
} Glob;

typedef struct {
    Glob *v;
    int n, cap;
} Globs;

static Globs suffixes, literals;
static Map generic; // type -> its generic icon name

static void glob_add(Globs *g, const char *pattern, const char *mime, int weight)
{
    if (g->n == g->cap) g->v = realloc(g->v, (g->cap = g->cap * 2 + 256) * sizeof *g->v);
    g->v[g->n++] = (Glob){ strdup(pattern), strdup(mime), weight };
}

static int glob_cmp(const void *a, const void *b)
{
    const Glob *x = a, *y = b;
    int c = strcmp(x->pattern, y->pattern);
    return c ? c : y->weight - x->weight;
}

static void load_mime(void)
{
    static bool loaded;
    if (loaded) return;
    loaded = true;
    char path[900], line[600];
    for (int i = 0; i < ndata; i++) {
        snprintf(path, sizeof path, "%s/mime/globs2", data[i]);
        FILE *f = fopen(path, "r");
        while (f && fgets(line, sizeof line, f)) { // weight:type:pattern[:flags]
            line[strcspn(line, "\r\n")] = 0;
            char *save, *weight = strtok_r(line, ":", &save), *mime = strtok_r(NULL, ":", &save),
                        *pattern = strtok_r(NULL, ":", &save), *flags = strtok_r(NULL, ":", &save);
            if (!pattern || weight[0] == '#') continue;
            bool cs = flags && strstr(flags, "cs");
            for (char *c = pattern; !cs && *c; c++) *c = (char)tolower((unsigned char)*c);
            if (pattern[0] == '*' && pattern[1] == '.' && !strpbrk(pattern + 2, "*?["))
                glob_add(&suffixes, pattern + 1, mime, atoi(weight));
            else if (!strpbrk(pattern, "*?["))
                glob_add(&literals, pattern, mime, atoi(weight));
        }
        if (f) fclose(f);
        snprintf(path, sizeof path, "%s/mime/generic-icons", data[i]);
        f = fopen(path, "r");
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *colon = strchr(line, ':');
            if (!colon) continue;
            *colon = 0;
            void *old;
            if (!map_get(&generic, line, &old)) map_put(&generic, line, strdup(colon + 1));
        }
        if (f) fclose(f);
    }
    if (suffixes.n) qsort(suffixes.v, suffixes.n, sizeof *suffixes.v, glob_cmp);
    if (literals.n) qsort(literals.v, literals.n, sizeof *literals.v, glob_cmp);
}

static const char *glob_find(const Globs *g, const char *pattern) // the heaviest match
{
    int lo = 0, hi = g->n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (strcmp(g->v[mid].pattern, pattern) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo < g->n && !strcmp(g->v[lo].pattern, pattern) ? g->v[lo].mime : NULL;
}

static const char *mime_of(const char *name)
{
    load_mime();
    char lower[256];
    str_copy(lower, sizeof lower, name);
    for (char *c = lower; *c; c++) *c = (char)tolower((unsigned char)*c);
    const char *mime;
    if ((mime = glob_find(&literals, name)) || (mime = glob_find(&literals, lower))) return mime;
    for (const char *dot = strchr(lower, '.'); dot; dot = strchr(dot + 1, '.')) // longest suffix first
        if ((mime = glob_find(&suffixes, name + (dot - lower))) || (mime = glob_find(&suffixes, dot))) return mime;
    return NULL;
}

// Theme names for a file, most specific first.
static void file_names(const char *name, const char *kind, const char *out[9], char buf[2][128])
{
    int n = 0;
    const char *mime = mime_of(name);
    if (mime) {
        str_copy(buf[0], sizeof buf[0], mime);
        for (char *c = buf[0]; *c; c++)
            if (*c == '/') *c = '-';
        out[n++] = buf[0];
        void *other;
        if (map_get(&generic, mime, &other)) out[n++] = other;
        else {
            snprintf(buf[1], sizeof buf[1], "%.*s-x-generic", (int)strcspn(mime, "/"), mime);
            out[n++] = buf[1];
        }
    }
    for (const char *const *k = kind_names(kind); k && *k && n < 8; k++) out[n++] = *k;
    out[n] = NULL;
}

/* ---------------------------------------------------------------- files */

// "folder-documents" and the like for the user's own folders.
static const char *folder_kind(const char *path)
{
    static const struct { const char *key, *kind; } dirs[] = {
        { "DESKTOP", "folder-desktop" }, { "DOCUMENTS", "folder-documents" }, { "DOWNLOAD", "folder-download" },
        { "PICTURES", "folder-pictures" }, { "MUSIC", "folder-music" }, { "VIDEOS", "folder-videos" },
    };
    if (!strcmp(path, home_dir())) return "home";
    for (int i = 0; i < LENGTH(dirs); i++)
        if (!strcmp(path, user_dir(dirs[i].key))) return dirs[i].kind;
    return NULL;
}

void icons_draw_file(const char *path, bool is_dir, float x, float y, float size)
{
    ensure();
    if (is_dir) {
        const char *c = folder_icon(path);
        if (c && draw_spec(c, x, y, size)) return;
        const char *kind = folder_kind(path);
        if (kind && !st.builtin && draw_kind(kind, x, y, size)) return;
        gfx_appicon("folder", x, y, size);
        return;
    }
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    const char *kind = file_icon_name(name, false);
    const char *c = kind_custom(kind);
    if (c && draw_spec(c, x, y, size)) return;
    if (!st.builtin) {
        char buf[2][128];
        const char *names[9];
        file_names(name, kind, names, buf);
        const char *found = find(names, (int)roundf(size), false);
        if (found && draw_path(found, x, y, size)) return;
    }
    gfx_art_builtin(kind, x, y, size);
}

/* ---------------------------------------------------------------- applications */

static const char *app_art(const App *a) // "files" for winlose-files, if bundled
{
    return !strncmp(a->icon, "winlose-", 8) && gfx_has_art(a->icon + 8) ? a->icon + 8 : NULL;
}

// The names to look for: Icon= without the extension some old entries give it.
static const char *app_path(const App *a, int size)
{
    if (a->icon[0] == '/') return file_exists(a->icon) ? a->icon : NULL;
    char name[256];
    str_copy(name, sizeof name, a->icon);
    char *dot = strrchr(name, '.');
    if (dot && (!strcasecmp(dot, ".png") || !strcasecmp(dot, ".svg") || !strcasecmp(dot, ".xpm"))) *dot = 0;
    const char *names[] = { name, NULL };
    return name[0] ? find(names, size, true) : NULL;
}

static bool draw_app(const App *a, float x, float y, float size) // the icon the application asks for
{
    const char *art = app_art(a);
    if (art) {
        if (!draw_kind(art, x, y, size)) gfx_art_builtin(art, x, y, size);
        return true;
    }
    const char *path = app_path(a, (int)roundf(size));
    return path && draw_path(path, x, y, size);
}

void icons_draw_app(const App *a, const char *fallback, float x, float y, float size)
{
    ensure();
    if (a) {
        char key[160];
        snprintf(key, sizeof key, "app:%s", a->id);
        const char *c = icons_custom(key);
        if (c && draw_spec(c, x, y, size)) return;
        if (draw_app(a, x, y, size)) return;
    }
    gfx_letter_icon(a ? a->name : fallback, x, y, size);
}

bool icons_app_known(const App *a)
{
    ensure();
    char key[160];
    snprintf(key, sizeof key, "app:%s", a->id);
    return icons_custom(key) || app_art(a) || app_path(a, 16);
}

/* ---------------------------------------------------------------- interface symbols */

// Theme names of the symbols the interface draws; "-symbolic" is tried first.
static const struct { const char *glyph, *names; } symbols[] = {
    { "airplane", "airplane-mode network-flightmode-on" }, { "arrow-left", "go-previous" },
    { "arrow-right", "go-next" }, { "arrow-up", "go-up" }, { "backspace", "edit-clear-rtl edit-clear" },
    { "bell", "notifications preferences-system-notifications" },
    { "bell-off", "notifications-disabled notification-disabled" }, { "bluetooth", "bluetooth-active bluetooth" },
    { "brightness", "display-brightness brightness-high" }, { "check", "object-select dialog-ok-apply dialog-ok" },
    { "chevron-down", "pan-down go-down" }, { "chevron-left", "pan-start go-previous" },
    { "chevron-right", "pan-end go-next" }, { "chevron-up", "pan-up go-up" },
    { "clock", "preferences-system-time document-open-recent" }, { "close", "window-close dialog-close" },
    { "copy", "edit-copy" }, { "cpu", "cpu utilities-system-monitor" }, { "cut", "edit-cut" },
    { "document", "text-x-generic document-new" }, { "download", "folder-download download" },
    { "drive", "drive-harddisk" }, { "ethernet", "network-wired-activated network-wired" }, { "external", "window-new document-open" },
    { "eye", "view-reveal view-visible" }, { "eye-off", "view-conceal view-hidden" },
    { "focus", "weather-clear-night" }, { "folder", "folder" },
    { "gear", "preferences-system emblem-system configure" }, { "grid", "view-app-grid view-list-icons view-grid" },
    { "home", "go-home user-home" }, { "image", "image-x-generic insert-image" },
    { "info", "help-about dialog-information" }, { "list", "view-list view-list-details" },
    { "lock", "system-lock-screen changes-prevent" }, { "logout", "system-log-out application-exit" },
    { "maximize", "window-maximize" }, { "minus", "list-remove" }, { "monitor", "video-display computer" },
    { "moon", "weather-clear-night" }, { "more", "view-more overflow-menu open-menu" },
    { "music", "folder-music audio-x-generic" }, { "night", "night-light redshift-status-on weather-clear-night" },
    { "palette", "preferences-desktop-theme preferences-desktop-color color-select applications-graphics" },
    { "paste", "edit-paste" }, { "performance", "utilities-system-monitor speedometer" }, { "pin", "view-pin pin window-pin" },
    { "plus", "list-add" }, { "power", "system-shutdown" }, { "process", "system-run application-x-executable" },
    { "refresh", "view-refresh" }, { "rename", "edit-rename document-edit" }, { "restart", "system-reboot system-restart" },
    { "search", "edit-find system-search" }, { "share", "document-share send-to emblem-shared" },
    { "sleep", "system-suspend weather-clear-night" }, { "snap", "view-split-left-right view-grid" },
    { "sort", "view-sort-ascending view-sort" }, { "taskbar", "preferences-system-windows user-desktop" },
    { "taskview", "window-duplicate focus-windows preferences-system-windows view-grid" }, { "terminal", "utilities-terminal" },
    { "trash", "user-trash edit-delete" }, { "unpin", "view-unpin window-unpin view-pin" },
    { "video", "camera-video video-x-generic" }, { "view", "view-list-icons view-list view-grid" }, { "volume", "audio-volume-high" },
    { "volume-low", "audio-volume-low" }, { "volume-mute", "audio-volume-muted" },
    { "widgets", "view-dashboard dashboard-show preferences-desktop" },
    { "wifi", "network-wireless network-wireless-signal-excellent" },
    { "wifi-off", "network-wireless-offline network-wireless-disconnected network-wireless-disabled" },
    { "phone", "smartphone phone" }, { "user", "avatar-default system-users user-identity" },
    { "globe", "globe internet-web-browser applications-internet" }, { "shield", "security-high dialog-password" },
    { "send", "document-send mail-send" }, { "message", "mail-message mail-unread dialog-messages" },
};

#define MAX_SYMBOL_NAMES 4

static int symbol_candidates(const char *glyph, char out[MAX_SYMBOL_NAMES][64])
{
    int level, n = 0;
    const char *charge = "";
    if (sscanf(glyph, "battery-%d", &level) == 1 || (sscanf(glyph, "charging-%d", &level) == 1 && (charge = "-charging"))) {
        snprintf(out[n++], 64, "battery-level-%d%s", level * 10, charge); // GNOME
        snprintf(out[n++], 64, "battery-%03d%s", level * 10, charge);     // KDE
        snprintf(out[n++], 64, "battery-%s%s", level >= 9 ? "full" : level >= 5 ? "good" : level >= 2 ? "low" : "caution",
                 charge);
        return n;
    }
    for (int i = 0; i < LENGTH(symbols); i++) {
        if (strcmp(symbols[i].glyph, glyph)) continue;
        for (const char *p = symbols[i].names; *p && n < MAX_SYMBOL_NAMES;) {
            size_t len = strcspn(p, " ");
            snprintf(out[n++], 64, "%.*s", (int)len, p);
            p += len + (p[len] == ' ');
        }
        break;
    }
    return n;
}

static Map symbol_paths; // "glyph, size, scale" -> path (owned by lookups), or NULL

static const char *symbol_path(const char *glyph, float size)
{
    int design = size < 20 ? 16 : 22; // the sizes symbols are drawn for
    char key[96];
    snprintf(key, sizeof key, "%s\n%d\n%d", glyph, design, gfx_scale());
    void *known;
    if (map_get(&symbol_paths, key, &known)) return known;
    char base[MAX_SYMBOL_NAMES][64], buf[2 * MAX_SYMBOL_NAMES][80];
    const char *names[2 * MAX_SYMBOL_NAMES + 1];
    int n = symbol_candidates(glyph, base), m = 0;
    for (int i = 0; i < n; i++) {
        snprintf(buf[m], sizeof buf[0], "%s-symbolic", base[i]);
        names[m] = buf[m];
        m++;
        snprintf(buf[m], sizeof buf[0], "%s", base[i]);
        names[m] = buf[m];
        m++;
    }
    names[m] = NULL;
    const char *path = m ? find(names, design, false) : NULL;
    map_put(&symbol_paths, key, (void *)path);
    return path;
}

void gfx_glyph(const char *name, float x, float y, float size, Color tint)
{
    // Smaller ones are arrows and ticks, which themes do not draw this small.
    if (cfg.theme_symbols && size >= 12) {
        ensure();
        const char *path = st.builtin ? NULL : symbol_path(name, size);
        if (path) {
            // Only recolour icons that are actually plain symbols; colourful icons
            // (some themes misname them *-symbolic) must not be flattened to a tint.
            const Texture2D *t = texture(path, size, SYMBOL_IF_PLAIN);
            if (t) {
                draw_texture(t, x, y, size, tint);
                return;
            }
        }
    }
    gfx_symbol_builtin(name, x, y, size, tint);
}

/* ---------------------------------------------------------------- theme list */

static IconTheme *themes;
static int nthemes, capthemes;

static IconTheme *add_theme(const char *id, const char *name, const char *comment)
{
    if (nthemes == capthemes) themes = realloc(themes, (capthemes = capthemes * 2 + 8) * sizeof *themes);
    IconTheme *t = &themes[nthemes++];
    memset(t, 0, sizeof *t);
    str_copy(t->id, sizeof t->id, id);
    str_copy(t->name, sizeof t->name, name);
    str_copy(t->comment, sizeof t->comment, comment);
    return t;
}

static int theme_cmp(const void *a, const void *b)
{
    return strcasecmp(((const IconTheme *)a)->name, ((const IconTheme *)b)->name);
}

int icons_themes(const IconTheme **out)
{
    ensure();
    if (!nthemes) {
        add_theme(ICONS_BUILTIN, "Winlose13", "Windows 11 style, built in");
        static char bases[MAX_DATA + 1][600];
        int n = icon_bases(bases);
        for (int b = 0; b < n; b++) {
            DIR *d = opendir(bases[b]);
            struct dirent *e;
            while (d && (e = readdir(d))) {
                const char *id = e->d_name;
                if (id[0] == '.' || !strcmp(id, "hicolor") || !strcmp(id, "default")) continue;
                bool seen = false;
                for (int i = 0; i < nthemes; i++) seen |= !strcmp(themes[i].id, id);
                if (seen) continue;
                char path[900];
                snprintf(path, sizeof path, "%s/%s/index.theme", bases[b], id);
                char *text = read_text(path);
                if (!text) continue;
                IndexFile x = { 0 };
                parse_ini(text, index_line, &x);
                if (x.listed) { // a cursor theme lists no icon directories
                    IconTheme *t = add_theme(id, x.name[0] ? x.name : id, x.comment);
                    t->user = user_base(bases[b]);
                }
                free(x.listed);
                free(text);
            }
            if (d) closedir(d);
        }
        qsort(themes + 1, nthemes - 1, sizeof *themes, theme_cmp);
    }
    *out = themes;
    return nthemes;
}

bool icons_remove(const char *id)
{
    ensure();
    if (!id[0] || id[0] == '.' || strchr(id, '/')) return false;
    static char bases[MAX_DATA + 1][600];
    int n = icon_bases(bases);
    bool removed = false;
    for (int b = 0; b < n; b++) {
        char folder[900], index[1000];
        snprintf(folder, sizeof folder, "%s/%s", bases[b], id);
        snprintf(index, sizeof index, "%s/index.theme", folder);
        if (!user_base(bases[b]) || !file_exists(index)) continue;
        if (!move_to_trash(folder)) return false;
        removed = true;
    }
    if (removed) icons_reload();
    return removed;
}

void icons_draw_theme_sample(const char *theme, const char *kind, float x, float y, float size)
{
    ensure();
    if (strcmp(theme, ICONS_BUILTIN)) {
        IconSet *chain[MAX_CHAIN];
        int n = make_chain(chain, theme);
        const char *const *names = kind_names(kind);
        const char *path = names ? find_in(chain, n, names, (int)roundf(size)) : NULL;
        if (path && draw_path(path, x, y, size)) return;
    }
    gfx_art_builtin(kind, x, y, size);
}

/* ---------------------------------------------------------------- names */

static struct {
    char **v;
    int n, cap;
    bool ready;
} lists[ICON_CONTEXTS];

static void list_dir(const char *path, IconContext context, Map *seen)
{
    DIR *d = opendir(path);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || dot == e->d_name || (strcmp(dot, ".svg") && strcmp(dot, ".png") && strcmp(dot, ".svgz"))) continue;
        char name[256];
        snprintf(name, sizeof name, "%.*s", (int)(dot - e->d_name), e->d_name);
        void *v;
        if (map_get(seen, name, &v)) continue;
        map_put(seen, name, NULL);
        if (lists[context].n == lists[context].cap)
            lists[context].v = realloc(lists[context].v, (lists[context].cap = lists[context].cap * 2 + 256) *
                                                             sizeof *lists[context].v);
        lists[context].v[lists[context].n++] = strdup(name);
    }
    if (d) closedir(d);
}

int icons_names(IconContext context, const char *const **out)
{
    ensure();
    if (!lists[context].ready) {
        lists[context].ready = true;
        Map seen = { 0 }, dirs = { 0 };
        IconSet *all[MAX_CHAIN + 4];
        int n = 0;
        for (int i = 0; i < st.nchain; i++) all[n++] = st.chain[i];
        for (int i = 0; i < st.nextra; i++) all[n++] = st.extra[i];
        for (int i = 0; i < n; i++)
            for (int k = 0; k < all[i]->nreal; k++) {
                const IconDir *dir = &all[i]->dirs[all[i]->real[k].dir];
                struct stat sb; // @2x folders and linked sizes hold the same names again
                if ((context != ICON_ALL && dir->context != context) || dir->scale > 1 ||
                    stat(all[i]->real[k].path, &sb))
                    continue;
                char node[48];
                void *v;
                snprintf(node, sizeof node, "%llx:%llx", (unsigned long long)sb.st_dev, (unsigned long long)sb.st_ino);
                if (map_get(&dirs, node, &v)) continue;
                map_put(&dirs, node, NULL);
                list_dir(all[i]->real[k].path, context, &seen);
            }
        for (int i = 0; i < ndata && (context == ICON_ALL || context == ICON_APPS); i++) {
            char path[700];
            snprintf(path, sizeof path, "%s/pixmaps", data[i]);
            list_dir(path, context, &seen);
        }
        map_clear(&seen, NULL);
        map_clear(&dirs, NULL);
        if (lists[context].n) qsort(lists[context].v, lists[context].n, sizeof *lists[context].v, by_string);
    }
    *out = (const char *const *)lists[context].v;
    return lists[context].n;
}

/* ---------------------------------------------------------------- the rest */

// "files" for the key of our own app, also when it is not installed.
static const char *own_app(const char *key)
{
    return !strncmp(key, "app:winlose-", 12) && kind_index(key + 12) >= 0 ? key + 12 : NULL;
}

void icons_label(const char *key, char *out, size_t n)
{
    if (!strncmp(key, "app:", 4)) {
        const App *a = apps_find(key + 4);
        str_copy(out, n, a ? a->name : own_app(key) ? kinds[kind_index(own_app(key))].label : key + 4);
    } else if (!strncmp(key, "kind:", 5)) {
        int i = kind_index(key + 5);
        str_copy(out, n, i < 0 ? key + 5 : kinds[i].label);
    } else if (!strncmp(key, "folder:", 7)) {
        const char *slash = strrchr(key + 7, '/');
        str_copy(out, n, slash && slash[1] ? slash + 1 : key + 7);
    } else
        str_copy(out, n, key);
}

void icons_draw_key(const char *key, float x, float y, float size)
{
    if (own_app(key) && !apps_find(key + 4)) {
        gfx_appicon(own_app(key), x, y, size);
        return;
    }
    if (!strncmp(key, "app:", 4)) icons_draw_app(apps_find(key + 4), key + 4, x, y, size);
    else if (!strncmp(key, "kind:", 5)) gfx_appicon(key + 5, x, y, size);
    else if (!strncmp(key, "folder:", 7)) icons_draw_file(key + 7, true, x, y, size);
}

void icons_choose(const char *key)
{
    char quoted[2000], cmd[2100];
    shell_quote(quoted, sizeof quoted, key);
    snprintf(cmd, sizeof cmd, "exec winlose-app icons %s", quoted);
    spawn(cmd);
}

bool icons_install(const char *archive, char *message, size_t n, char *first_id, size_t nid)
{
    char root[600], tmp[700], qa[1800], qt[800], cmd[2800];
    first_id[0] = 0;
    snprintf(root, sizeof root, "%s/icons", xdg_data_home());
    mkdir_p(root);
    snprintf(tmp, sizeof tmp, "%s/.install-XXXXXX", root);
    if (!file_exists(archive)) {
        snprintf(message, n, _("There is no file %s."), archive);
        return false;
    }
    if (!mkdtemp(tmp)) {
        snprintf(message, n, _("Cannot write to %s."), root);
        return false;
    }
    shell_quote(qa, sizeof qa, archive);
    shell_quote(qt, sizeof qt, tmp);
    const char *dot = strrchr(archive, '.');
    if (dot && !strcasecmp(dot, ".zip")) snprintf(cmd, sizeof cmd, "unzip -q %s -d %s >/dev/null 2>&1", qa, qt);
    else snprintf(cmd, sizeof cmd, "tar -xf %s -C %s >/dev/null 2>&1", qa, qt);

    int installed = 0, present = 0;
    bool unpacked = system(cmd) == 0;
    DIR *d = unpacked ? opendir(tmp) : NULL;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char from[1000], index[1100], to[900];
        snprintf(from, sizeof from, "%s/%s", tmp, e->d_name);
        snprintf(index, sizeof index, "%s/index.theme", from);
        if (!file_exists(index)) continue;
        snprintf(to, sizeof to, "%s/%s", root, e->d_name);
        if (dir_exists(to)) present++;
        else if (rename(from, to) == 0 && !installed++)
            str_copy(first_id, nid, e->d_name);
    }
    if (d) closedir(d);
    remove_recursive(tmp);

    if (installed)
        snprintf(message, n, installed == 1 ? _("Installed %s.")
                                            : tr_n("Installed %s and %d more.", "Installed %s and %d more.", installed - 1),
                 first_id,
                            installed - 1);
    else if (present) snprintf(message, n, "%s", _("That theme is already installed."));
    else if (!unpacked) snprintf(message, n, "%s", _("tar or unzip could not open this file."));
    else snprintf(message, n, "%s", _("There is no icon theme (a folder with index.theme) in this archive."));
    return installed > 0;
}

unsigned icons_generation(void) { return generation; }

void icons_reload(void)
{
    drop_textures();
    map_clear(&symbol_paths, NULL);
    map_clear(&lookups, free);
    map_clear(&sets, drop_set);
    map_clear(&folders, free);
    map_clear(&custom, free);
    for (int c = 0; c < ICON_CONTEXTS; c++) {
        for (int i = 0; i < lists[c].n; i++) free(lists[c].v[i]);
        free(lists[c].v);
        lists[c].v = NULL;
        lists[c].n = lists[c].cap = 0;
        lists[c].ready = false;
    }
    nthemes = 0;
    memset(&st, 0, sizeof st);
    generation++;
}
