// How well a name answers what was typed, for search.
#ifndef WINLOSE_MATCH_H
#define WINLOSE_MATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Tiers, best first. Case, Latin accents and Ё/Е do not matter.
enum {
    M_EXACT = 1000,
    M_PREFIX = 900,   // the name begins with the query
    M_WORD = 800,     // a word in it does ("office" in "LibreOffice")
    M_INITIALS = 750, // the beginnings of its words, in order ("tm", "vsc", "taskman")
    M_INSIDE = 600,   // anywhere else
    M_KEYWORD = 300,  // only a keyword, or another of its names, matches
    M_TYPO = 200,     // the name, with one or two mistakes in the query
};

int match_name(const char *name, const char *query);      // M_EXACT .. M_INSIDE, or 0
int match_names(const char *list, const char *query);     // the best over a ";" separated list
int match_keywords(const char *list, const char *query);  // M_KEYWORD if a word in one begins so, or 0
bool match_typo(const char *name, const char *query);     // one mistake from 4 letters, two from 8

// Which characters a text has, to pass over long lists cheaply: match_name()
// can only succeed if every bit of the query's mask is in the name's.
uint64_t match_mask(const char *s);

// Lower case, without accents: what queries are remembered and compared by.
void match_fold(const char *in, char *out, size_t n);
// The heading a name is listed under: 'A'-'Z', a capital Cyrillic letter
// (U+0410-U+042F), or '#' for everything else.
int match_letter(const char *name);

// The text as typed on the other of the US and Russian layouts: "ыеуфь" for
// "steam". False if it could not have been.
bool match_ru_us(const char *in, bool to_ru, char *out, size_t n);

#endif
