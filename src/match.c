#include "match.h"

#include <string.h>

#define MAX_TEXT 160
#define MAX_WORDS 24

static unsigned decode(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    unsigned c = *s++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) c &= 0x3F >> extra;
    while (extra-- && (*s & 0xC0) == 0x80) c = (c << 6) | (*s++ & 0x3F);
    *p = (const char *)s;
    return c;
}

static size_t encode(unsigned c, char *out, size_t n)
{
    char b[4];
    size_t l;
    if (c < 0x80) {
        b[0] = (char)c;
        l = 1;
    } else if (c < 0x800) {
        b[0] = (char)(0xC0 | c >> 6);
        b[1] = (char)(0x80 | (c & 0x3F));
        l = 2;
    } else if (c < 0x10000) {
        b[0] = (char)(0xE0 | c >> 12);
        b[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        b[2] = (char)(0x80 | (c & 0x3F));
        l = 3;
    } else {
        b[0] = (char)(0xF0 | c >> 18);
        b[1] = (char)(0x80 | ((c >> 12) & 0x3F));
        b[2] = (char)(0x80 | ((c >> 6) & 0x3F));
        b[3] = (char)(0x80 | (c & 0x3F));
        l = 4;
    }
    if (l >= n) return 0;
    memcpy(out, b, l);
    return l;
}

static bool is_upper(unsigned c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x400 && c <= 0x42F);
}

static bool is_lower(unsigned c)
{
    return (c >= 'a' && c <= 'z') || (c >= 0xDF && c <= 0xFF && c != 0xF7) || (c >= 0x430 && c <= 0x45F);
}

static unsigned fold(unsigned c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c < 0x80) return c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) c += 32;
    if (c >= 0xE0 && c <= 0xFF) {
        static const unsigned char plain[32] = { 'a', 'a', 'a', 'a', 'a', 'a', 0, 'c', 'e', 'e', 'e', 'e',
                                                 'i', 'i', 'i', 'i', 0, 'n', 'o', 'o', 'o', 'o', 'o', 0,
                                                 'o', 'u', 'u', 'u', 'u', 'y', 0, 'y' };
        return plain[c - 0xE0] ? plain[c - 0xE0] : c;
    }
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) c += 0x50;
    if (c == 0x451) return 0x435; // ё -> е
    if (c >= 0x490 && c <= 0x4FF && !(c & 1)) return c + 1;
    return c;
}

static bool is_space(unsigned c) { return c == ' ' || c == '\t' || c == 0xA0; }

static bool is_separator(unsigned c)
{
    return is_space(c) || (c < 0x80 && c && strchr("-_.()[]/\\:,;+&'\"|", (int)c)) || c == 0x2013 || c == 0x2014;
}

// A name or a query, folded, with where its words begin.
typedef struct {
    unsigned c[MAX_TEXT];
    bool start[MAX_TEXT];
    int n;
} Text;

static void load(Text *t, const char *s)
{
    t->n = 0;
    unsigned before = ' ';
    while (*s && t->n < MAX_TEXT) {
        unsigned raw = decode(&s);
        // A word begins after a separator, at a capital after a small letter
        // ("LibreOffice") and at a number after a letter.
        t->start[t->n] = !is_separator(raw) &&
                         (is_separator(before) || (is_upper(raw) && is_lower(before)) ||
                          (raw >= '0' && raw <= '9' && (is_upper(before) || is_lower(before))));
        t->c[t->n++] = fold(raw);
        before = raw;
    }
}

static void load_query(Text *q, const char *s)
{
    while (*s == ' ') s++;
    load(q, s);
    while (q->n && is_space(q->c[q->n - 1])) q->n--;
}

static bool at(const Text *t, int i, const Text *q)
{
    if (i + q->n > t->n) return false;
    return !memcmp(t->c + i, q->c, q->n * sizeof *q->c);
}

// Whether q[qi..] is made of the beginnings of words w.. onwards, in order,
// using two or more words.
static bool initials_from(const Text *t, const int *words, int nwords, int w, const Text *q, int qi, int used)
{
    if (qi == q->n) return used >= 2;
    for (int k = w; k < nwords; k++) {
        int i = words[k], end = k + 1 < nwords ? words[k + 1] : t->n;
        for (int l = 1; qi + l <= q->n && i + l <= end && t->c[i + l - 1] == q->c[qi + l - 1]; l++)
            if (initials_from(t, words, nwords, k + 1, q, qi + l, used + 1)) return true;
    }
    return false;
}

static int score(const Text *t, const Text *q)
{
    if (!q->n) return 0;
    if (at(t, 0, q)) return q->n == t->n ? M_EXACT : M_PREFIX;
    for (int i = 1; i + q->n <= t->n; i++)
        if (t->start[i] && at(t, i, q)) return M_WORD;
    if (q->n >= 2) {
        Text packed = { .n = 0 };
        for (int i = 0; i < q->n; i++)
            if (!is_space(q->c[i])) packed.c[packed.n++] = q->c[i];
        int words[MAX_WORDS], nwords = 0;
        for (int i = 0; i < t->n && nwords < MAX_WORDS; i++)
            if (t->start[i]) words[nwords++] = i;
        if (nwords >= 2 && initials_from(t, words, nwords, 0, &packed, 0, 0)) return M_INITIALS;
    }
    for (int i = 1; i + q->n <= t->n; i++)
        if (at(t, i, q)) return M_INSIDE;
    return 0;
}

int match_name(const char *name, const char *query)
{
    Text t, q;
    load(&t, name);
    load_query(&q, query);
    return score(&t, &q);
}

// The best score over the ";" separated parts.
static int over_list(const char *list, const char *query, int at_least)
{
    Text q;
    load_query(&q, query);
    int best = 0;
    for (const char *p = list; *p;) {
        size_t n = strcspn(p, ";");
        char part[MAX_TEXT * 2];
        if (n && n < sizeof part) {
            memcpy(part, p, n);
            part[n] = 0;
            Text t;
            load(&t, part);
            int s = score(&t, &q);
            if (s >= at_least && s > best) best = s;
        }
        p += n + (p[n] != 0);
    }
    return best;
}

int match_names(const char *list, const char *query) { return over_list(list, query, 1); }

int match_keywords(const char *list, const char *query)
{
    if (!query[0] || !query[((unsigned char)query[0] & 0xC0) == 0xC0 ? 2 : 1]) return 0; // one letter is noise
    return over_list(list, query, M_WORD) ? M_KEYWORD : 0;
}

uint64_t match_mask(const char *s)
{
    uint64_t m = 0;
    while (*s) {
        unsigned c = fold(decode(&s));
        if (!is_space(c)) m |= 1ull << (c % 64);
    }
    return m;
}

bool match_typo(const char *name, const char *query)
{
    Text t, q;
    load(&t, name);
    load_query(&q, query);
    if (q.n < 4 || q.n > 40) return false;
    int allow = q.n >= 8 ? 2 : 1;
    // The fewest edits (a letter added, dropped, changed or swapped) between
    // the query and the beginning of the name from any of its words.
    for (int s = 0; s < t.n; s++) {
        if (s && !t.start[s]) continue;
        int rows[3][41], *two = rows[0], *one = rows[1], *cur = rows[2];
        for (int i = 0; i <= q.n; i++) one[i] = i;
        for (int j = 1; j <= q.n + allow && s + j <= t.n; j++) {
            unsigned c = t.c[s + j - 1];
            cur[0] = j;
            for (int i = 1; i <= q.n; i++) {
                int d = one[i] + 1;
                if (cur[i - 1] + 1 < d) d = cur[i - 1] + 1;
                if (one[i - 1] + (q.c[i - 1] != c) < d) d = one[i - 1] + (q.c[i - 1] != c);
                if (i > 1 && j > 1 && q.c[i - 1] == t.c[s + j - 2] && q.c[i - 2] == c && two[i - 2] + 1 < d)
                    d = two[i - 2] + 1;
                cur[i] = d;
            }
            if (j >= q.n - allow && cur[q.n] <= allow) return true;
            int *spare = two;
            two = one, one = cur, cur = spare;
        }
    }
    return false;
}

void match_fold(const char *in, char *out, size_t n)
{
    size_t j = 0;
    while (*in == ' ') in++;
    while (*in) {
        size_t l = encode(fold(decode(&in)), out + j, n - j);
        if (!l) break;
        j += l;
    }
    while (j && out[j - 1] == ' ') j--;
    out[j] = 0;
}

int match_letter(const char *name)
{
    char f[8]; // folded: without case and accents, and Ё goes with Е
    match_fold(name, f, sizeof f);
    const char *p = f;
    unsigned c = f[0] ? decode(&p) : '#';
    if (c >= 'a' && c <= 'z') return (int)c - 32;
    if (c >= 0x430 && c <= 0x44F) return (int)c - 32;
    return '#';
}

bool match_ru_us(const char *in, bool to_ru, char *out, size_t n)
{
    static const char *const us = "`qwertyuiop[]asdfghjkl;'zxcvbnm,./~QWERTYUIOP{}ASDFGHJKL:\"ZXCVBNM<>?";
    static const char *const ru = "ёйцукенгшщзхъфывапролджэячсмитьбю.ЁЙЦУКЕНГШЩЗХЪФЫВАПРОЛДЖЭЯЧСМИТЬБЮ,";
    size_t j = 0;
    bool changed = false;
    while (*in) {
        unsigned c = decode(&in), r = 0;
        if (c == ' ' || (c >= '0' && c <= '9')) r = c;
        else
            for (const char *a = to_ru ? us : ru, *b = to_ru ? ru : us; *a && *b;) {
                unsigned from = decode(&a), to = decode(&b);
                if (from == c) {
                    r = to;
                    break;
                }
            }
        if (!r) return false;
        changed |= r != c;
        size_t l = encode(r, out + j, n - j);
        if (!l) return false;
        j += l;
    }
    out[j] = 0;
    return changed;
}
