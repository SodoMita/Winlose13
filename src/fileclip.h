// Files cut or copied in a Files window or on the desktop. They go on the
// system clipboard in the formats other file managers use, and into a small
// file in XDG_RUNTIME_DIR: that one fades cut icons and lasts after the window
// that copied them is closed.
#ifndef WINLOSE_FILECLIP_H
#define WINLOSE_FILECLIP_H

#include <stdbool.h>
#include <stddef.h>

void fileclip_set(char *const *paths, int n, bool cut);
// The paths held, or 0. They stay valid until the next call here.
int fileclip_get(char *const **paths, bool *cut);
bool fileclip_is_cut(const char *path); // shown faded, as on Windows
long long fileclip_stamp(void);         // changes when the contents do
int fileclip_fd(void);
void fileclip_pump(void);
void fileclip_clear(void);

#define OUR_FILES_MIME "application/x-winlose-files" // marks our own on the clipboard
// What a paste would transfer: files copied in any app, or with the clipboard
// empty the ones held here. They stay valid until the next call here.
int fileclip_paste(char *const **paths, bool *cut);
bool fileclip_ready(void); // there may be files to paste

// "dir/name", else "dir/name - tag" or "dir/name (2)", keeping the extension.
void unique_name(char *out, size_t n, const char *dir, const char *name, const char *tag);
// Moves or copies src into the folder dir. Returns 0 if there was nothing to
// do, 1 when done, 2 when it continues in the background and -1 if refused
// (a folder into itself). Unless NULL, `to` gets the path it has there.
int file_transfer(const char *src, const char *dir, bool move, char *to, size_t n);

#endif
