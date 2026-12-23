// Text and icon glyphs, rasterised by FreeType into one texture atlas.
//
// Segoe UI Variable and Segoe Fluent Icons are used when they are installed
// (session/bin/winlose-fonts downloads them from Microsoft); they are not part
// of Winlose13. Without them, text uses the bundled Inter and icons come from
// the bundled SVGs.
#ifndef WINLOSE_FONT_H
#define WINLOSE_FONT_H

#include <stdbool.h>
#include "gfx.h"

// Draws (when draw) or measures s; returns its advance in logical pixels.
// (x, y) is the top left of a line box `size` high, as in gfx_text().
float font_run(FontWeight w, float size, float x, float y, Color c, const char *s, bool draw, int scale);

// The language of the text, such as "zh_CN", for Chinese or Japanese glyph forms.
void font_set_language(const char *tag);

// Segoe Fluent Icons glyph `cp` in a size x size box. False without the font.
bool font_icon(unsigned cp, float x, float y, float size, Color c, int scale);

// Drop cached glyphs and re-read font rendering settings.
void font_reload(void);

#endif
