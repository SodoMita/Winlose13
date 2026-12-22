// Recently opened files: those Winlose13's apps opened, and those other apps
// noted in recently-used.xbel (GTK and Qt apps write it).
#ifndef WINLOSE_RECENT_H
#define WINLOSE_RECENT_H

typedef struct {
    char path[1024];
    char app[128]; // a desktop id, or the app's own name
    long long time;
} Recent;

int recent_files(Recent *out, int max); // newest first, only files that exist
void recent_opened(const char *app, const char *path);

#endif
