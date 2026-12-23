#include <string.h>

#include <hb.h>

#include "unicode.h"
#include "util.h"

unsigned uc_decode(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    unsigned c = *s++;
    int extra = c >= 0xF5 ? -1 : c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 ? 1 : c < 0x80 ? 0 : -1;
    if (extra < 0) {
        *p = (const char *)s;
        return 0xFFFD;
    }
    if (extra) c &= 0x3F >> extra;
    for (; extra; extra--) {
        if ((*s & 0xC0) != 0x80) {
            c = 0xFFFD;
            break;
        }
        c = (c << 6) | (*s++ & 0x3F);
    }
    *p = (const char *)s;
    return c;
}

static hb_unicode_funcs_t *funcs(void)
{
    static hb_unicode_funcs_t *f;
    if (!f) f = hb_unicode_funcs_get_default();
    return f;
}

bool uc_is_mark(unsigned cp)
{
    if (cp < 0x300) return false;
    if (cp == 0x200C || cp == 0x200D || (cp >= 0x1F3FB && cp <= 0x1F3FF) || (cp >= 0xE0020 && cp <= 0xE007F))
        return true;
    hb_unicode_general_category_t g = hb_unicode_general_category(funcs(), cp);
    return g == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK || g == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK ||
           g == HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK;
}

bool uc_is_cjk(unsigned c)
{
    return (c >= 0x2E80 && c <= 0x30FF) || (c >= 0x3100 && c <= 0x312F) || (c >= 0x3190 && c <= 0x9FFF) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF60) ||
           (c >= 0xFFE0 && c <= 0xFFEE) || (c >= 0x20000 && c <= 0x3FFFF);
}

static bool in(unsigned c, const unsigned *set)
{
    for (; *set; set++)
        if (*set == c) return true;
    return false;
}

bool uc_can_break(unsigned before, unsigned after)
{
    // Kinsoku: no line starts with a closing mark or ends with an opening one.
    static const unsigned closing[] = { 0x3001, 0x3002, 0xFF0C, 0xFF0E, 0xFF01, 0xFF1F, 0xFF1A, 0xFF1B, 0xFF09,
                                        0xFF3D, 0xFF5D, 0x300D, 0x300F, 0x3011, 0x300B, 0x3009, 0x201D, 0x2019,
                                        0x30FB, 0x30FC, 0x2026, 0xFF05, ')', ']', '}', '.', ',', '!', '?', ':',
                                        ';', '%', 0 };
    static const unsigned opening[] = { 0xFF08, 0xFF3B, 0xFF5B, 0x300C, 0x300E, 0x3010, 0x300A, 0x3008, 0x201C,
                                        0x2018, '(', '[', '{', 0 };
    if (!uc_is_cjk(before) && !uc_is_cjk(after)) return false;
    return !uc_is_mark(after) && !in(after, closing) && !in(before, opening);
}

// Whether `c` belongs to the same character as `prev`, the codepoint before it.
// `virama` is a pending vowel-killer: consonant, virama, consonant is one conjunct.
static bool joins(unsigned prev, unsigned virama, unsigned c, int regional)
{
    if (prev == '\r' && c == '\n') return true;
    if (uc_is_mark(c)) return true;
    if (prev == 0x200D && c >= 0x2000) return true;               // emoji joined by ZWJ
    if (regional % 2 && c >= 0x1F1E6 && c <= 0x1F1FF) return true; // flags are pairs
    return virama && hb_unicode_general_category(funcs(), c) == HB_UNICODE_GENERAL_CATEGORY_OTHER_LETTER &&
           hb_unicode_script(funcs(), c) == hb_unicode_script(funcs(), virama);
}

int uc_next_grapheme(const char *s, int pos)
{
    if (!s[pos]) return pos;
    const char *p = s + pos;
    unsigned prev = uc_decode(&p), virama = 0;
    int regional = prev >= 0x1F1E6 && prev <= 0x1F1FF;
    while (*p) {
        const char *q = p;
        unsigned c = uc_decode(&q);
        if (!joins(prev, virama, c, regional)) break;
        if (c >= 0x1F1E6 && c <= 0x1F1FF) regional++;
        if (hb_unicode_combining_class(funcs(), c) == HB_UNICODE_COMBINING_CLASS_VIRAMA) virama = c;
        else if (c != 0x200D && c != 0x200C) virama = 0;
        prev = c;
        p = q;
    }
    return (int)(p - s);
}

int uc_prev_grapheme(const char *s, int pos)
{
    if (pos <= 0) return 0;
    // Back to a place where a character surely starts, then walk forward.
    int from = utf8_prev(s, pos);
    for (int i = 0; i < 32 && from > 0; i++) {
        const char *p = s + from, *q = s + utf8_prev(s, from);
        unsigned c = uc_decode(&p), before = uc_decode(&q);
        if (c == ' ' || (c == '\n' && before != '\r')) break;
        if (c < 0x900 && before < 0x900 && !uc_is_mark(c) && !uc_is_mark(before) && c != '\n') break;
        from = utf8_prev(s, from);
    }
    for (int next; (next = uc_next_grapheme(s, from)) < pos;) from = next;
    return from;
}

int uc_backspace(const char *s, int pos)
{
    if (pos <= 0) return 0;
    int g = uc_prev_grapheme(s, pos);
    for (const char *p = s + g; p < s + pos;) {
        unsigned c = uc_decode(&p);
        // Emoji, flags and variation selectors go as one; so does CR LF.
        if (c >= 0x1F000 || c == 0x200D || (c >= 0xFE00 && c <= 0xFE0F) || c == '\r') return g;
    }
    return utf8_prev(s, pos);
}
