// Window frames our apps draw themselves, as on Windows 11: a 32 px title bar
// with the caption buttons, rounded corners, a shadow, resizing from every edge
// and the snap layouts flyout on the maximize button. labwc's own title bars
// can do neither the flyout nor rounded lower corners.
#ifndef WINLOSE_CSD_H
#define WINLOSE_CSD_H

#include <stdbool.h>
#include "wl.h"

#define CSD_TITLE_H 32

typedef struct Csd Csd;

// Gives a new toplevel its frame (before the first commit).
void csd_attach(Win *w, const char *app_id, const char *title, const char *icon);
void csd_set_title(Win *w, const char *title);
void csd_configure(Win *w, int width, int height, bool tiled); // window geometry, 0 = our choice
void csd_surface_size(const Win *w, int *width, int *height);
void csd_begin(Win *w); // before the app draws
void csd_end(Win *w);   // after it: title bar, frame, shadow
// Translates a pointer event into the content; false when the frame used it.
bool csd_pointer(Win *w, Event *e);
int csd_timeout(Win *w); // ms until csd_tick has work, or -1
void csd_tick(Win *w);
void csd_free(Win *w);

#endif
