// The parts of Unicode that editing and line layout need. Positions are byte
// offsets into UTF-8 strings.
#ifndef WINLOSE_UNICODE_H
#define WINLOSE_UNICODE_H

#include <stdbool.h>

// The next codepoint, advancing *p; U+FFFD for a broken sequence.
unsigned uc_decode(const char **p);
// Combines with the character before it: accents, vowel signs, joiners.
bool uc_is_mark(unsigned cp);
// Chinese and Japanese, written without spaces between words.
bool uc_is_cjk(unsigned cp);
// May a line break between `before` and `after`, other than at a space?
bool uc_can_break(unsigned before, unsigned after);

// The character a user sees: a base letter with its marks, a Devanagari
// syllable, an emoji sequence.
int uc_next_grapheme(const char *s, int pos);
int uc_prev_grapheme(const char *s, int pos);
// Where Backspace deletes back to: one codepoint of an accented or Indic
// cluster, as other editors do, but a whole emoji.
int uc_backspace(const char *s, int pos);

#endif
