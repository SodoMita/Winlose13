#include <ctype.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "font.h"
#include "i18n.h"
#include "util.h"

#define MAX_FORMS 6

typedef struct {
    char *key; // "context\004msgid" or "msgid"
    char *forms[MAX_FORMS];
} Entry;

// Loaded catalogs are kept, so translations handed out stay valid.
typedef struct Catalog {
    char code[16];
    Entry *table; // open addressing
    size_t size, used;
    int nforms;
    char plural[200];
    struct Catalog *next;
} Catalog;

static Catalog *loaded, *current; // current is NULL for English
static char code[16] = "en";

/* --------------------------------------------------------------- formats */

// The arguments a printf format takes, one string per position: "d", "s", "lld".
// False if it is not a format printf accepts.
static bool arguments(const char *f, char type[9][4], int *count)
{
    int next = 0, max = 0;
    bool numbered = false, plain = false;
    memset(type, 0, 9 * 4);
    while ((f = strchr(f, '%'))) {
        f++;
        if (*f == '%') {
            f++;
            continue;
        }
        int at = -1;
        if (isdigit((unsigned char)*f) && f[1] == '$') at = *f - '1', f += 2, numbered = true;
        while (*f && strchr("-+#0'", *f)) f++; // no space flag: "100% sure" is text
        while (isdigit((unsigned char)*f)) f++;
        if (*f == '*') return false; // no translation needs a width argument
        if (*f == '.') {
            f++;
            if (*f == '*') { // "%.*s" takes the length, then the string
                if (at >= 0 || next >= 8) return false;
                strcpy(type[next++], "*");
                f++;
            } else
                while (isdigit((unsigned char)*f)) f++;
        }
        char conv[4] = "";
        int n = 0;
        while (*f && strchr("hlzjtL", *f) && n < 2) conv[n++] = *f++;
        if (!*f || !strchr("diouxXeEfFgGaAcspn", *f)) return false;
        conv[n] = *f == 'i' ? 'd' : *f;
        f++;
        if (at < 0) at = next++, plain = true;
        if (at < 0 || at >= 9 || (type[at][0] && strcmp(type[at], conv))) return false;
        strcpy(type[at], conv);
        if (at + 1 > max) max = at + 1;
    }
    if (next > max) max = next;
    if (numbered && plain) return false;
    for (int i = 0; i < max; i++)
        if (!type[i][0]) return false;
    *count = max;
    return true;
}

// Whether `text` can stand in for the format `original` without printf reading
// arguments it was not given, or as the wrong type.
static bool fits(const char *original, const char *text)
{
    if (!strchr(original, '%')) return true;
    char a[9][4], b[9][4];
    int na, nb;
    if (!arguments(original, a, &na)) return true; // not a format: "100% sure"
    if (!arguments(text, b, &nb) || nb > na) return false;
    for (int i = 0; i < nb; i++)
        if (strcmp(a[i], b[i])) return false;
    return true;
}

/* ---------------------------------------------------------------- tables */

static uint64_t hash(const char *s)
{
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ull;
    return h;
}

static Entry *slot(const Catalog *c, const char *key)
{
    for (size_t i = hash(key) & (c->size - 1);; i = (i + 1) & (c->size - 1))
        if (!c->table[i].key || !strcmp(c->table[i].key, key)) return &c->table[i];
}

static bool grow(Catalog *c)
{
    Entry *old = c->table;
    size_t n = c->size;
    c->size = n ? n * 2 : 1024;
    c->table = calloc(c->size, sizeof *c->table);
    if (!c->table) {
        c->table = old;
        c->size = n;
        return false;
    }
    for (size_t i = 0; i < n; i++)
        if (old[i].key) *slot(c, old[i].key) = old[i];
    free(old);
    return true;
}

/* ------------------------------------------------------------------- PO */

typedef struct {
    char *s;
    size_t n, cap;
    bool set;
} Text;

static void append(Text *t, const char *s, size_t n)
{
    if (t->n + n + 1 > t->cap) {
        size_t cap = (t->n + n + 1) * 2;
        char *p = realloc(t->s, cap);
        if (!p) return;
        t->s = p;
        t->cap = cap;
    }
    memcpy(t->s + t->n, s, n);
    t->n += n;
    t->s[t->n] = 0;
    t->set = true;
}

// The quoted string at p, with C escapes, added to t.
static void quoted(Text *t, const char *p)
{
    while (*p == ' ' || *p == '\t') p++;
    if (*p++ != '"') return;
    append(t, "", 0);
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            c = *p++;
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
        }
        append(t, &c, 1);
    }
}

typedef struct {
    Text ctx, id, plural, str[MAX_FORMS];
    bool fuzzy;
} Pending;

static const char *header_field(const char *header, const char *name, char *out, size_t n)
{
    out[0] = 0;
    for (const char *line = header; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL)
        if (!strncmp(line, name, strlen(name))) {
            const char *v = line + strlen(name);
            while (*v == ' ') v++;
            snprintf(out, n, "%.*s", (int)strcspn(v, "\n"), v);
            return out;
        }
    return NULL;
}

static void add(Catalog *c, Pending *e)
{
    if (!e->id.set || !e->str[0].set) return;
    if (!e->id.n && !e->ctx.set) { // the header
        char forms[220];
        if (header_field(e->str[0].s, "Plural-Forms:", forms, sizeof forms)) {
            const char *n = strstr(forms, "nplurals="), *p = strstr(forms, "plural=");
            if (n) c->nforms = atoi(n + 9);
            if (p) snprintf(c->plural, sizeof c->plural, "%.*s", (int)strcspn(p + 7, ";"), p + 7);
        }
        return;
    }
    if (e->fuzzy) return; // unreviewed, as gettext skips them
    int nforms = e->plural.set ? c->nforms : 1;
    if (nforms < 1 || nforms > MAX_FORMS) return;
    for (int i = 0; i < nforms; i++) {
        const char *original = e->plural.set ? e->plural.s : e->id.s;
        if (!e->str[i].set || !e->str[i].n) return; // untranslated
        if (!fits(original, e->str[i].s)) {
            fprintf(stderr, "winlose13: %s.po: the format of \"%s\" does not match, so it is ignored\n", c->code,
                    e->id.s);
            return;
        }
    }
    if (c->used * 2 >= c->size && !grow(c)) return;
    Text key = { 0 };
    if (e->ctx.set) append(&key, e->ctx.s, e->ctx.n), append(&key, "\004", 1);
    append(&key, e->id.s, e->id.n);
    if (!key.s) return;
    Entry *x = slot(c, key.s);
    if (x->key) {
        free(key.s);
        return;
    }
    x->key = key.s;
    for (int i = 0; i < nforms; i++) x->forms[i] = strdup(e->str[i].s);
    c->used++;
}

static void clear(Pending *e)
{
    e->ctx.n = e->id.n = e->plural.n = 0;
    e->ctx.set = e->id.set = e->plural.set = false;
    for (int i = 0; i < MAX_FORMS; i++) e->str[i].n = 0, e->str[i].set = false;
    e->fuzzy = false;
}

static char *read_all(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *data = n >= 0 && n < 8 * 1024 * 1024 ? malloc(n + 1) : NULL;
    if (data) data[fread(data, 1, n, f)] = 0;
    fclose(f);
    return data;
}

static void parse(Catalog *c, char *data)
{
    Pending e = { 0 };
    Text *last = NULL;
    bool have_str = false;
    for (char *line = data, *end; line && *line; line = end) {
        end = strchr(line, '\n');
        if (end) *end++ = 0;
        size_t n = strlen(line);
        if (n && line[n - 1] == '\r') line[n - 1] = 0;
        while (*line == ' ') line++;
        // A new entry starts at its comments, msgctxt or msgid after a msgstr.
        if (have_str && (!*line || *line == '#' || !strncmp(line, "msgctxt", 7) || !strncmp(line, "msgid ", 6))) {
            add(c, &e);
            clear(&e);
            have_str = false;
            last = NULL;
        }
        if (line[0] == '#') {
            if (line[1] == ',' && strstr(line, "fuzzy")) e.fuzzy = true;
        } else if (!strncmp(line, "msgctxt ", 8))
            quoted(last = &e.ctx, line + 8);
        else if (!strncmp(line, "msgid_plural ", 13))
            quoted(last = &e.plural, line + 13);
        else if (!strncmp(line, "msgid ", 6))
            quoted(last = &e.id, line + 6);
        else if (!strncmp(line, "msgstr ", 7))
            quoted(last = &e.str[0], line + 7), have_str = true;
        else if (!strncmp(line, "msgstr[", 7)) {
            int i = atoi(line + 7);
            const char *v = strchr(line, ']');
            if (v && i >= 0 && i < MAX_FORMS) quoted(last = &e.str[i], v + 1), have_str = true;
        } else if (line[0] == '"' && last)
            quoted(last, line);
    }
    if (have_str) add(c, &e);
    free(e.ctx.s);
    free(e.id.s);
    free(e.plural.s);
    for (int i = 0; i < MAX_FORMS; i++) free(e.str[i].s);
}

/* --------------------------------------------------------------- plurals */

// The C expression of a Plural-Forms header, such as "n%10==1 && n%100!=11 ? 0 : 1".
typedef struct {
    const char *p;
    long long n;
} Expr;

static long long ternary(Expr *x);

static bool eat(Expr *x, const char *op)
{
    while (*x->p == ' ') x->p++;
    size_t l = strlen(op);
    if (strncmp(x->p, op, l)) return false;
    x->p += l;
    return true;
}

static long long primary(Expr *x)
{
    if (eat(x, "!")) return !primary(x);
    if (eat(x, "(")) {
        long long v = ternary(x);
        eat(x, ")");
        return v;
    }
    if (eat(x, "n")) return x->n;
    while (*x->p == ' ') x->p++;
    char *end;
    long long v = strtoll(x->p, &end, 10);
    x->p = end;
    return v;
}

// Binary operators by precedence, loosest first.
static long long binary(Expr *x, int level)
{
    static const char *const ops[][5] = { { "||" }, { "&&" }, { "==", "!=" }, { "<=", ">=", "<", ">" }, { "+", "-" },
                                          { "*", "/", "%" } };
    if (level == 6) return primary(x);
    long long v = binary(x, level + 1);
    for (;;) {
        const char *op = NULL;
        for (int i = 0; i < 5 && ops[level][i] && !op; i++)
            if (eat(x, ops[level][i])) op = ops[level][i];
        if (!op) return v;
        long long w = binary(x, level + 1);
        if (!strcmp(op, "||")) v = v || w;
        else if (!strcmp(op, "&&")) v = v && w;
        else if (!strcmp(op, "==")) v = v == w;
        else if (!strcmp(op, "!=")) v = v != w;
        else if (!strcmp(op, "<=")) v = v <= w;
        else if (!strcmp(op, ">=")) v = v >= w;
        else if (!strcmp(op, "<")) v = v < w;
        else if (!strcmp(op, ">")) v = v > w;
        else if (!strcmp(op, "+")) v += w;
        else if (!strcmp(op, "-")) v -= w;
        else if (!strcmp(op, "*")) v *= w;
        else v = !w ? 0 : *op == '/' ? v / w : v % w;
    }
}

static long long ternary(Expr *x)
{
    long long v = binary(x, 0);
    if (!eat(x, "?")) return v;
    long long a = ternary(x);
    eat(x, ":");
    long long b = ternary(x);
    return v ? a : b;
}

static int plural_form(const Catalog *c, long long n)
{
    Expr x = { c->plural, n < 0 ? -n : n };
    long long i = ternary(&x);
    return i >= 0 && i < c->nforms ? (int)i : 0;
}

/* -------------------------------------------------------------- loading */

static void catalog_path(const char *lang, char *out, size_t n)
{
    snprintf(out, n, "%s/i18n/%s.po", asset_dir(), lang);
}

static Catalog *load(const char *lang)
{
    for (Catalog *c = loaded; c; c = c->next)
        if (!strcmp(c->code, lang)) return c;
    char path[1200];
    catalog_path(lang, path, sizeof path);
    char *data = read_all(path);
    Catalog *c = data ? calloc(1, sizeof *c) : NULL;
    if (c && grow(c)) {
        str_copy(c->code, sizeof c->code, lang);
        c->nforms = 2;
        str_copy(c->plural, sizeof c->plural, "n != 1");
        parse(c, data);
        c->next = loaded;
        loaded = c;
    } else {
        free(c);
        c = NULL;
    }
    free(data);
    return c;
}

// The catalog for a locale name such as "ru_RU.UTF-8" or "sw": "ru_RU" or
// "ru". Chinese in the simplified script only for China and Singapore.
static bool match(const char *locale, char *out, size_t n)
{
    char name[32];
    snprintf(name, sizeof name, "%.*s", (int)strcspn(locale, ".@"), locale);
    char *under = strchr(name, '_'), *dash = strchr(name, '-');
    if (!under && dash) *dash = '_', under = dash; // "zh-CN"
    if (!name[0]) return false;
    if (!strncmp(name, "en", 2) && (!name[2] || name[2] == '_')) {
        str_copy(out, n, "en");
        return true;
    }
    char path[1200];
    catalog_path(name, path, sizeof path);
    if (file_exists(path)) {
        str_copy(out, n, name);
        return true;
    }
    if (under) *under = 0;
    if (!strcmp(name, "zh")) {
        if (under && strcmp(under + 1, "CN") && strcmp(under + 1, "SG")) return false;
        str_copy(name, sizeof name, "zh_CN");
    }
    catalog_path(name, path, sizeof path);
    if (!file_exists(path)) return false;
    str_copy(out, n, name);
    return true;
}

// The LANGUAGE the session started with: the desktop sets it for other apps to
// follow the language chosen in Settings.
static const char *session_language(void)
{
    const char *s = getenv("WINLOSE_SYSTEM_LANGUAGE");
    if (!s) {
        const char *l = getenv("LANGUAGE");
        setenv("WINLOSE_SYSTEM_LANGUAGE", l ? l : "", 1);
        s = getenv("WINLOSE_SYSTEM_LANGUAGE");
    }
    return s ? s : "";
}

static void system_choice(char *out, size_t n)
{
    str_copy(out, n, "en");
    const char *locale = getenv("LC_ALL");
    if (!locale || !*locale) locale = getenv("LC_MESSAGES");
    if (!locale || !*locale) locale = getenv("LANG");
    if (!locale || !*locale || !strcmp(locale, "C") || !strcmp(locale, "POSIX")) return;
    // LANGUAGE lists preferences, "ru:uk:en".
    for (const char *p = session_language(); *p;) {
        char one[32];
        size_t l = strcspn(p, ":");
        snprintf(one, sizeof one, "%.*s", (int)l, p);
        if (match(one, out, n)) return;
        p += l + (p[l] == ':');
    }
    match(locale, out, n);
}

void i18n_init(void)
{
    const char *system = session_language();
    char choice[16] = "en";
    bool chosen = cfg.language[0] && strcmp(cfg.language, "auto");
    if (!chosen) system_choice(choice, sizeof choice);
    else if (!match(cfg.language, choice, sizeof choice)) str_copy(choice, sizeof choice, "en");
    if (chosen) setenv("LANGUAGE", choice, 1);
    else if (*system) setenv("LANGUAGE", system, 1);
    else unsetenv("LANGUAGE");

    current = strcmp(choice, "en") ? load(choice) : NULL;
    str_copy(code, sizeof code, current ? choice : "en");
    font_set_language(code);
}

const char *i18n_language(void) { return code; }

const char *i18n_system_language(void)
{
    static char out[16];
    system_choice(out, sizeof out);
    return out;
}

/* --------------------------------------------------------------- lookup */

static const Entry *find(const char *key)
{
    if (!current) return NULL;
    const Entry *e = slot(current, key);
    return e->key ? e : NULL;
}

const char *tr(const char *s)
{
    const Entry *e = s && *s ? find(s) : NULL;
    return e && e->forms[0] ? e->forms[0] : s;
}

const char *tr_c(const char *context, const char *s)
{
    char key[512];
    snprintf(key, sizeof key, "%s\004%s", context, s);
    const Entry *e = find(key);
    return e && e->forms[0] ? e->forms[0] : s;
}

const char *tr_n(const char *one, const char *other, long long n)
{
    const Entry *e = find(one);
    if (e) {
        int f = plural_form(current, n);
        if (e->forms[f]) return e->forms[f];
    }
    return n == 1 ? one : other;
}

static int by_code(const void *a, const void *b)
{
    return strcmp(((const Language *)a)->code, ((const Language *)b)->code);
}

int i18n_languages(Language *out, int max)
{
    if (max < 1) return 0;
    str_copy(out[0].code, sizeof out[0].code, "en");
    str_copy(out[0].name, sizeof out[0].name, "English");
    int n = 1;
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/i18n", asset_dir());
    DIR *d = opendir(dir);
    if (!d) return n;
    struct dirent *e;
    while (n < max && (e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 4 || l - 3 >= sizeof out->code || strcmp(e->d_name + l - 3, ".po")) continue;
        Language *g = &out[n];
        snprintf(g->code, sizeof g->code, "%.*s", (int)(l - 3), e->d_name);
        str_copy(g->name, sizeof g->name, g->code);
        char path[1400], head[2048];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        FILE *f = fopen(path, "r");
        if (f) { // "X-Language-Name: Русский\n" in the header
            head[fread(head, 1, sizeof head - 1, f)] = 0;
            fclose(f);
            const char *at = strstr(head, "X-Language-Name: ");
            if (at) {
                at += 17;
                snprintf(g->name, sizeof g->name, "%.*s", (int)strcspn(at, "\\\"\n"), at);
            }
        }
        n++;
    }
    closedir(d);
    qsort(out + 1, n - 1, sizeof *out, by_code);
    return n;
}
