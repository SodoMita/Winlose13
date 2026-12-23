// The Windows 11 snap layouts. Zones are fractions of the usable area; each
// has its own labwc region and Win+Ctrl+Alt+letter key in rc.xml.
#ifndef WINLOSE_SNAPLAYOUTS_H
#define WINLOSE_SNAPLAYOUTS_H

typedef struct {
    float x, y, w, h;
    char key; // 'a'..'v'
} Zone;

static const Zone zones[] = {
    { 0, 0, .5f, 1, 'a' },          { .5f, 0, .5f, 1, 'b' },
    { 0, 0, .6667f, 1, 'c' },       { .6667f, 0, .3333f, 1, 'd' },
    { 0, 0, .3333f, 1, 'e' },       { .3333f, 0, .3334f, 1, 'f' },
    { .5f, 0, .5f, .5f, 'g' },      { .5f, .5f, .5f, .5f, 'h' },
    { 0, 0, .5f, .5f, 'i' },        { 0, .5f, .5f, .5f, 'j' },
    { 0, 0, .25f, 1, 'k' },         { .25f, 0, .5f, 1, 'l' },
    { .75f, 0, .25f, 1, 'm' },
    // Stacked zones, for portrait screens.
    { 0, 0, 1, .5f, 'n' },          { 0, .5f, 1, .5f, 'o' },
    { 0, 0, 1, .6667f, 'p' },       { 0, .6667f, 1, .3333f, 'q' },
    { 0, 0, 1, .3333f, 'r' },       { 0, .3333f, 1, .3334f, 's' },
    { 0, 0, 1, .25f, 't' },         { 0, .25f, 1, .5f, 'u' },
    { 0, .75f, 1, .25f, 'v' },
};
#define NZONE ((int)(sizeof zones / sizeof *zones))

#define NLAYOUT 6
#define LAYOUT_MAX 5 // zones in one layout, plus the -1 terminator
static const int layouts[2][NLAYOUT][LAYOUT_MAX] = { // landscape, portrait
    { { 0, 1, -1 }, { 2, 3, -1 }, { 4, 5, 3, -1 }, { 0, 6, 7, -1 }, { 8, 6, 9, 7, -1 }, { 10, 11, 12, -1 } },
    { { 13, 14, -1 }, { 15, 16, -1 }, { 17, 18, 16, -1 }, { 13, 9, 7, -1 }, { 8, 6, 9, 7, -1 }, { 19, 20, 21, -1 } },
};

#endif
