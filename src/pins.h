// What is pinned to Start: apps, files and folders, websites, settings pages
// and folders of these. Kept in ~/.config/winlose13/start-pins, one per line.
#ifndef WINLOSE_PINS_H
#define WINLOSE_PINS_H

#include <stdbool.h>

#define MAX_PINS 128
#define MAX_KIDS 48

typedef struct {
    char kind;        // 'a' app, 'p' file or folder, 'u' website, 's' settings command, 'f' folder of pins
    char value[1024]; // desktop id, path, URL, command name or the folder's name
    char label[128];  // a website's name
} PinItem;

typedef struct {
    PinItem item;
    PinItem *kids; // a folder's pins
    int nkids;
} Pin;

extern Pin pins[MAX_PINS];
extern int npins;

void pins_load(void); // from the file, or from the older setting and the defaults
void pins_save(void);
bool pins_shown(const PinItem *it); // what it points to is still there
PinItem pins_item_for_path(const char *path); // what "Pin to Start" on a file pins
const char *pins_name(const PinItem *it);
// The index of a pin (and its place in a folder, else -1 in *kid), or -1.
int pins_find(char kind, const char *value, int *kid);
bool pins_add(char kind, const char *value, const char *label); // false if it is there already, or full
void pins_insert(const PinItem *it, int at);
void pins_remove(int at, int kid); // kid < 0: the whole pin or folder
void pins_move(int from, int to);
void pins_move_kid(int at, int from, int to);
void pins_merge(int from, int onto);              // one pin dropped on another: a folder
void pins_put_in(const PinItem *it, int onto);    // a new item dropped on a pin
void pins_take_out(int at, int kid, int to);      // from a folder back to the grid
void pins_ungroup(int at);
void pins_rename(int at, const char *name);

#endif
