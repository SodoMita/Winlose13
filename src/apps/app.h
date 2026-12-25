// Shared scaffolding for the bundled apps (one `winlose-app` binary).
#ifndef WINLOSE_APP_H
#define WINLOSE_APP_H

#include <xkbcommon/xkbcommon-keysyms.h>

#include "../format.h"
#include "../i18n.h"
#include "../apps.h"
#include "../config.h"
#include "../gfx.h"
#include "../icons.h"
#include "../layout.h"
#include "../sys.h"
#include "../ui.h"
#include "../util.h"
#include "../wl.h"

typedef struct {
    const char *name;       // "files" -> app_id "winlose-files"
    const char *title;
    void (*retitle)(void); // after a language change, if the title says more
    const char *shares; // a dialog: the app whose taskbar button it belongs to
    int width, height;
    void (*init)(int argc, char **argv);    // arguments after the app name
    void (*draw)(Win *w, Ui *u);
    void (*click)(Ui *u, const Hit *h, const Event *e);
    void (*press)(Ui *u, const Hit *h, const Event *e);
    void (*drag)(const Hit *h, const Event *e);
    bool (*release)(Ui *u, const Event *e); // the left button came up; true: not a click
    void (*context)(Ui *u, const Hit *h, const Event *e);
    bool (*key)(const Event *e);
    void (*scroll)(const Event *e);
    void (*tick)(void);
    double (*tick_deadline)(void);          // next monotonic tick deadline, or 0 when idle
    int (*watch_fd)(void);                  // optional filesystem/event descriptor
    void (*watch_pump)(void);               // consume its readable events
    bool (*close)(void);                    // return false to stay open
    bool (*keyboard_menu)(Ui *u);           // Menu or Shift+F10: the context menu of the selection
    bool (*menu_nav)(const Event *e);       // keys while a menu is open, such as Left/Right between menus
} AppDef;

extern const AppDef files_app, settings_app, notepad_app, calc_app, monitor_app, photos_app, icons_app, fontpicker_app;
extern Win *app_win;

void app_redraw(void);
void app_set_title(const char *title);
void app_quit(void);
void app_menu(float x, float y, const MenuItem *items, int n, void (*action)(int id));
void app_prompt(const char *title, const char *initial, const char *ok, void (*done)(const char *text));
void app_prompt_select(int bytes); // select only that much of the prompt's text
void app_confirm(const char *title, const char *message, const char *ok, bool danger, void (*done)(void));
void app_confirm3(const char *title, const char *message, const char *ok, const char *alt, void (*done)(void),
                  void (*other)(void));
void app_alert(const char *title, const char *message);
void app_notice(const char *title, const char *message, const char *ok, void (*done)(void)); // one button, then done

// A flat toolbar button: glyph, optional label, and a chevron if it opens a menu.
float app_command_width(const char *label, bool menu);
void app_command(Ui *u, int id, const char *glyph, const char *label, bool menu, bool enabled);

// A glyph, or for "@<kind>" or "@/<folder>" that icon, as a layout element.
void app_symbol(const char *glyph, float size, Color tint);

// A navigation row with glyph, label and the accent selection marker, as a
// layout element. label NULL: icon only, for narrow sidebars. rgb 0 draws the
// glyph in the text color.
void app_nav_item(Ui *u, float width, float height, int id, int arg, const char *glyph, const char *label,
                  bool selected, unsigned rgb);

#endif
