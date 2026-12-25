// Input methods (fcitx, ibus) for typing languages such as Chinese: text-input
// on Wayland, XIM on X11. A focused text field reports its caret while it
// draws, so an input method is only on where text is typed.
#ifndef WINLOSE_IME_H
#define WINLOSE_IME_H

#include <stdbool.h>
#include <stddef.h>

#include "wl.h"

// The focused field's caret, in drawing coordinates. Call while drawing it.
void ime_field(float x, float y, float height);
// What the input method is composing, "" if nothing.
const char *ime_preedit(void);
// `text` with the composition inserted at byte `at`: the composed part is
// [at, *end) of `out`, and the caret goes at the returned offset.
int ime_compose(const char *text, int at, char *out, size_t n, int *end);

// For the backends, around each window's drawing:
void ime_frame_begin(void);
bool ime_frame_field(float *x, float *y, float *height); // in surface coordinates
void ime_set_preedit(const char *s, int caret);          // -1: at its end
void ime_commit(Win *w, const char *s);                  // typed into w as key events

#endif
