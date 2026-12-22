// Plain-text editor with word wrap, selection, undo/redo and zoom.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"

#define MENU_H 40
#define STATUS_H 28
#define PAD 16
#define MAX_FILE (4 * 1024 * 1024)
#define UNDO_MAX 200

enum { ID_FILE = 10, ID_EDIT, ID_VIEW, ID_TEXT, ID_NEW };
enum { M_NEW = 1, M_OPEN, M_SAVE, M_SAVE_AS, M_EXIT, M_UNDO, M_REDO, M_CUT, M_COPY, M_PASTE, M_DELETE, M_ALL,
       M_WRAP, M_ZOOM_IN, M_ZOOM_OUT, M_ZOOM_RESET };

typedef struct { int start, end; } Line;
typedef struct { char *text; int len, cursor; } Snapshot;

static char *buf;
static int len, cap, cursor, anchor = -1;
static char path[1200];
static bool modified, wrap = true, follow = true, quit_after_save;
static float zoom = 1.0f, scroll, scroll_x, goal_x = -1;
static Line *lines;
static int nlines, lines_cap;
static float layout_width = -1;
static bool dirty_layout = true;
static Rectangle text_rect;
static Snapshot undo_stack[UNDO_MAX], redo_stack[UNDO_MAX];
static int nundo, nredo;
static int edit_kind;
static double edit_at;

/* ---------------------------------------------------------------- metrics */

static float font_size(void) { return roundf(14 * zoom); }
static float line_h(void) { return roundf(font_size() * 1.55f); }

static float advance(const char *s, int n)
{
    static float cache[1200], size;
    if (size != font_size()) {
        size = font_size();
        for (int i = 0; i < 1200; i++) cache[i] = -1;
    }
    int cs;
    int cp = GetCodepointNext(s, &cs);
    if (cp == '\t') return advance(" ", 1) * 4;
    if (cp < 1200 && cache[cp] >= 0) return cache[cp];
    char one[8];
    snprintf(one, sizeof one, "%.*s", n, s);
    float w = gfx_text_w(FW_REGULAR, size, one);
    if (cp < 1200) cache[cp] = w;
    return w;
}

static float span_width(int from, int to)
{
    float w = 0;
    for (int i = from; i < to;) {
        int n = utf8_next(buf, i);
        w += advance(buf + i, n - i);
        i = n;
    }
    return w;
}

static void add_line(int start, int end)
{
    if (nlines == lines_cap) {
        lines_cap = lines_cap ? lines_cap * 2 : 256;
        lines = realloc(lines, sizeof *lines * lines_cap);
    }
    lines[nlines++] = (Line){ start, end };
}

static void layout(float width)
{
    if (!dirty_layout && width == layout_width) return;
    layout_width = width;
    dirty_layout = false;
    nlines = 0;
    int start = 0;
    while (start <= len) {
        const char *nl = memchr(buf + start, '\n', len - start);
        int end = nl ? (int)(nl - buf) : len;
        if (wrap) {
            int from = start, last_space = -1;
            float w = 0;
            for (int i = start; i < end;) {
                int n = utf8_next(buf, i);
                float a = advance(buf + i, n - i);
                if (w + a > width && i > from) {
                    int brk = last_space >= from ? last_space + 1 : i;
                    add_line(from, brk);
                    from = brk;
                    w = span_width(from, i);
                    last_space = -1;
                }
                if (buf[i] == ' ' || buf[i] == '\t') last_space = i;
                w += a;
                i = n;
            }
            add_line(from, end);
        } else
            add_line(start, end);
        if (!nl) break;
        start = end + 1;
    }
    if (!nlines) add_line(0, 0);
}

static int line_of(int pos)
{
    int lo = 0, hi = nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (lines[mid].start <= pos) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

static int pos_at(int line, float x)
{
    if (line < 0) return 0;
    if (line >= nlines) return len;
    float w = 0;
    for (int i = lines[line].start; i < lines[line].end;) {
        int n = utf8_next(buf, i);
        float a = advance(buf + i, n - i);
        if (x < w + a / 2) return i;
        w += a;
        i = n;
    }
    // A wrapped line's end belongs to the next visual line.
    int end = lines[line].end;
    if (line + 1 < nlines && lines[line + 1].start == end && end > lines[line].start) return utf8_prev(buf, end);
    return end;
}

/* ---------------------------------------------------------------- editing */

static void reserve(int need)
{
    if (need + 1 <= cap) return;
    while (cap < need + 1) cap = cap ? cap * 2 : 4096;
    buf = realloc(buf, cap);
}

static void update_title(void)
{
    char title[400];
    const char *base = strrchr(path, '/');
    snprintf(title, sizeof title, "%s%s — Notepad", modified ? "• " : "", path[0] ? base + 1 : "Untitled");
    app_set_title(title);
}

static void set_modified(bool m)
{
    if (modified == m) return;
    modified = m;
    update_title();
}

static void clear_stack(Snapshot *s, int *n)
{
    while (*n) free(s[--(*n)].text);
}

static void snapshot(Snapshot *stack, int *n)
{
    if (*n == UNDO_MAX) {
        free(stack[0].text);
        memmove(stack, stack + 1, sizeof *stack * (UNDO_MAX - 1));
        (*n)--;
    }
    Snapshot s = { malloc(len + 1), len, cursor };
    memcpy(s.text, buf, len);
    s.text[len] = 0;
    stack[(*n)++] = s;
}

// Group typing into one undo step; other edits each get their own.
static void before_edit(int kind)
{
    double now = now_s();
    if (kind != edit_kind || kind == 0 || now - edit_at > 1.2) snapshot(undo_stack, &nundo);
    edit_kind = kind;
    edit_at = now;
    clear_stack(redo_stack, &nredo);
}

static void changed(void)
{
    dirty_layout = true;
    follow = true;
    goal_x = -1;
    set_modified(true);
}

static void restore(Snapshot *from, int *nfrom, Snapshot *to, int *nto)
{
    if (!*nfrom) return;
    snapshot(to, nto);
    Snapshot s = from[--(*nfrom)];
    reserve(s.len);
    memcpy(buf, s.text, s.len + 1);
    len = s.len;
    cursor = s.cursor;
    anchor = -1;
    free(s.text);
    edit_kind = 0;
    changed();
}

static bool has_selection(void) { return anchor >= 0 && anchor != cursor; }
static int sel_start(void) { return anchor < cursor ? anchor : cursor; }
static int sel_end(void) { return anchor > cursor ? anchor : cursor; }

static void erase(int from, int to)
{
    memmove(buf + from, buf + to, len - to + 1);
    len -= to - from;
    cursor = from;
    anchor = -1;
}

static void insert(const char *s, int n, int kind)
{
    if (len + n > MAX_FILE) return;
    before_edit(has_selection() ? 0 : kind);
    if (has_selection()) erase(sel_start(), sel_end());
    anchor = -1;
    reserve(len + n);
    memmove(buf + cursor + n, buf + cursor, len - cursor + 1);
    memcpy(buf + cursor, s, n);
    len += n;
    cursor += n;
    changed();
}

static void delete_selection(void)
{
    if (!has_selection()) return;
    before_edit(0);
    erase(sel_start(), sel_end());
    changed();
}

static void copy_selection(void)
{
    if (!has_selection()) return;
    int a = sel_start(), b = sel_end();
    char *t = strndup(buf + a, b - a);
    wl_copy(t);
    free(t);
}

static void paste_clipboard(void)
{
    char *t = wl_paste();
    if (!t) return;
    int n = 0;
    for (char *p = t; *p; p++)
        if (*p != '\r') t[n++] = *p;
    t[n] = 0;
    insert(t, n, 0);
    free(t);
}

static bool is_word(char c)
{
    return (unsigned char)c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static int word_left(int p)
{
    while (p > 0 && !is_word(buf[p - 1])) p--;
    while (p > 0 && is_word(buf[p - 1])) p--;
    return p;
}

static int word_right(int p)
{
    while (p < len && !is_word(buf[p])) p++;
    while (p < len && is_word(buf[p])) p++;
    return p;
}

/* ---------------------------------------------------------------- files */

static void set_text(const char *data, int n)
{
    reserve(n);
    memcpy(buf, data, n);
    buf[n] = 0;
    len = n;
    cursor = 0;
    anchor = -1;
    scroll = scroll_x = 0;
    dirty_layout = true;
    clear_stack(undo_stack, &nundo);
    clear_stack(redo_stack, &nredo);
    modified = false;
}

static void load(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (!f) { // a new file that will be created on save
        str_copy(path, sizeof path, p);
        set_text("", 0);
        update_title();
        return;
    }
    char *data = malloc(MAX_FILE + 1);
    int n = (int)fread(data, 1, MAX_FILE + 1, f);
    fclose(f);
    if (n > MAX_FILE) app_alert("File too large", "Notepad opens files up to 4 MB.");
    else if (memchr(data, 0, n)) app_alert("Not a text file", "This file contains binary data.");
    else {
        int m = 0;
        for (int i = 0; i < n; i++)
            if (data[i] != '\r') data[m++] = data[i];
        str_copy(path, sizeof path, p);
        set_text(data, m);
    }
    free(data);
    update_title();
}

static bool write_to(const char *p)
{
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.winlose-tmp", p);
    struct stat st;
    bool existed = stat(p, &st) == 0;
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(buf, 1, len, f) == (size_t)len;
    ok = fclose(f) == 0 && ok;
    if (ok && existed) chmod(tmp, st.st_mode & 0777);
    if (ok) ok = rename(tmp, p) == 0;
    if (!ok) unlink(tmp);
    return ok;
}

static void save_path(const char *p)
{
    char full[1200];
    if (p[0] == '~' && p[1] == '/') snprintf(full, sizeof full, "%s%s", home_dir(), p + 1);
    else if (p[0] != '/') snprintf(full, sizeof full, "%s/%s", user_dir("DOCUMENTS"), p);
    else str_copy(full, sizeof full, p);
    if (!write_to(full)) {
        app_alert("Couldn't save", full);
        quit_after_save = false;
        return;
    }
    str_copy(path, sizeof path, full);
    modified = false;
    update_title();
    if (quit_after_save) app_quit();
}

static void save_as(void)
{
    char initial[1200];
    if (path[0]) str_copy(initial, sizeof initial, path);
    else {
        mkdir_p(user_dir("DOCUMENTS"));
        snprintf(initial, sizeof initial, "%s/Untitled.txt", user_dir("DOCUMENTS"));
    }
    app_prompt("Save as", initial, "Save", save_path);
}

static void save(void)
{
    if (!path[0]) save_as();
    else save_path(path);
}

static void open_path_prompt(const char *p)
{
    if (!file_exists(p)) app_alert("File not found", p);
    else load(p);
}

static void open_dialog(void)
{
    char initial[1200];
    snprintf(initial, sizeof initial, "%s/", user_dir("DOCUMENTS"));
    app_prompt("Open file", initial, "Open", open_path_prompt);
}

static void new_window(void) { spawn("exec winlose-app notepad"); }

/* ---------------------------------------------------------------- commands */

static void select_all(void)
{
    anchor = 0;
    cursor = len;
}

static void set_zoom(float z)
{
    zoom = z < 0.6f ? 0.6f : z > 2.5f ? 2.5f : z;
    dirty_layout = true;
    follow = true;
}

static bool close_request(void);

static void command(int id)
{
    switch (id) {
    case M_NEW: new_window(); break;
    case M_OPEN: open_dialog(); break;
    case M_SAVE: save(); break;
    case M_SAVE_AS: save_as(); break;
    case M_EXIT:
        if (close_request()) app_quit();
        break;
    case M_UNDO: restore(undo_stack, &nundo, redo_stack, &nredo); break;
    case M_REDO: restore(redo_stack, &nredo, undo_stack, &nundo); break;
    case M_CUT: copy_selection(); delete_selection(); break;
    case M_COPY: copy_selection(); break;
    case M_PASTE: paste_clipboard(); break;
    case M_DELETE: delete_selection(); break;
    case M_ALL: select_all(); break;
    case M_WRAP:
        wrap = !wrap;
        scroll_x = 0;
        dirty_layout = true;
        break;
    case M_ZOOM_IN: set_zoom(zoom + 0.1f); break;
    case M_ZOOM_OUT: set_zoom(zoom - 0.1f); break;
    case M_ZOOM_RESET: set_zoom(1); break;
    }
    app_redraw();
}

static void save_then_quit(void)
{
    quit_after_save = true;
    save();
}

static void discard_and_quit(void) { app_quit(); }

static bool close_request(void)
{
    if (!modified) return true;
    app_confirm3("Save changes?", path[0] ? path : "This document has not been saved yet.", "Save", "Don't save",
                 save_then_quit, discard_and_quit);
    return false;
}

/* ---------------------------------------------------------------- view */

// The text itself is one painted element: the editor keeps its own line layout.
static void paint_text(Rectangle area, const void *data)
{
    (void)data;
    float lh = line_h(), fs = font_size();
    int cl = line_of(cursor);
    float cx = span_width(lines[cl].start, cursor);
    gfx_push_clip((Rectangle){ area.x, area.y + 2, area.width, area.height - 2 });
    char tmp[4096];
    for (int i = (int)(scroll / lh); i < nlines; i++) {
        float y = text_rect.y + i * lh - scroll;
        if (y > area.y + area.height) break;
        Line l = lines[i];
        if (has_selection()) {
            int a = sel_start(), b = sel_end();
            if (a <= l.end && b > l.start) {
                int s = a > l.start ? a : l.start, e = b < l.end ? b : l.end;
                float x0 = span_width(l.start, s), x1 = span_width(l.start, e);
                if (b > l.end) x1 += advance(" ", 1); // show the selected newline
                gfx_fill((Rectangle){ text_rect.x + x0 - scroll_x, y, x1 - x0, lh },
                         gfx_fade(T.accent, T.dark ? 0.42f : 0.3f));
            }
        }
        int n = l.end - l.start;
        if (n > (int)sizeof tmp - 1) n = sizeof tmp - 1;
        int j = 0;
        for (int k = 0; k < n && j < (int)sizeof tmp - 5; k++) {
            if (buf[l.start + k] == '\t') {
                memcpy(tmp + j, "    ", 4);
                j += 4;
            } else
                tmp[j++] = buf[l.start + k];
        }
        tmp[j] = 0;
        gfx_text(FW_REGULAR, fs, text_rect.x - scroll_x, y + (lh - fs) / 2, T.text, tmp);
    }
    float cy = text_rect.y + cl * lh - scroll;
    gfx_fill((Rectangle){ text_rect.x + cx - scroll_x, cy + 2, 1.5f, lh - 4 }, T.accent);
    gfx_pop_clip();
}

// Keep the cursor in view after it moved, and the scroll position in range.
static void follow_cursor(void)
{
    float lh = line_h();
    if (follow) {
        follow = false;
        int cl = line_of(cursor);
        float cx = span_width(lines[cl].start, cursor), cy = cl * lh;
        if (cy < scroll) scroll = cy;
        if (cy + lh > scroll + text_rect.height) scroll = cy + lh - text_rect.height;
        if (!wrap) {
            if (cx < scroll_x) scroll_x = fmaxf(0, cx - 40);
            if (cx > scroll_x + text_rect.width - 8) scroll_x = cx - text_rect.width + 48;
        }
    }
    float max_scroll = fmaxf(0, nlines * lh - text_rect.height);
    if (scroll > max_scroll) scroll = max_scroll;
}

static void menu_bar(Ui *u)
{
    static const char *menus[] = { "File", "Edit", "View" };
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(MENU_H - 1) }, .padding = { 8, 10, 5, 0 }, .childGap = 4 } }) {
        for (int i = 0; i < 3; i++) {
            Decor item = { .radius = 7, .hit = ID_FILE + i, .fill = ui_hot(u, ID_FILE + i, 0) ? T.card_hover : BLANK };
            CLAY_AUTO_ID({ .layout.padding = { 0, 0, 1, 0 } }) {
                CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(gfx_text_w(FW_REGULAR, 13, menus[i]) + 22), FIXED(28) },
                                           .padding = { 11, 0, 7, 0 } },
                               .custom = lay_decor(item) }) {
                    lay_text(FW_REGULAR, 13, T.text, menus[i]);
                }
            }
        }
        lay_space(GROW, FIXED(0));
        lay_icon_button(30, 30, ID_NEW, 0, "plus", 16, true);
    }
}

static void status_bar(float W)
{
    int line = 1, col = 1;
    for (int i = 0; i < cursor; i++) {
        if (buf[i] == '\n') line++, col = 1;
        else if (((unsigned char)buf[i] & 0xC0) != 0x80) col++;
    }
    int chars = 0;
    for (int i = 0; i < len; i++)
        if (((unsigned char)buf[i] & 0xC0) != 0x80) chars++;
    char where[64], right[64], count[48];
    snprintf(where, sizeof where, "Ln %d, Col %d", line, col);
    snprintf(right, sizeof right, "%d%%   %s   UTF-8", (int)lroundf(zoom * 100), wrap ? "Wrap" : "No wrap");
    snprintf(count, sizeof count, "%d characters", chars);
    // The character count gives way when the window is too narrow for all three.
    float used = gfx_text_w(FW_REGULAR, 12, where), at = fmaxf(140, 14 + used + 24);
    bool counted = at + gfx_text_w(FW_REGULAR, 12, count) + 16 <= W - 14 - gfx_text_w(FW_REGULAR, 12, right);

    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIT }, .padding = { 14, 14, 7, 0 } } }) {
        lay_text(FW_REGULAR, 12, T.text2, where);
        if (counted) {
            lay_space(FIXED(at - 14 - used), FIXED(0));
            lay_text(FW_REGULAR, 12, T.text2, count);
        }
        lay_space(GROW, FIXED(0));
        lay_text(FW_REGULAR, 12, T.text2, right);
    }
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height;
    Rectangle area = { 0, MENU_H, W, H - MENU_H - STATUS_H };
    text_rect = (Rectangle){ area.x + PAD, area.y + 10, area.width - 2 * PAD, area.height - 14 };
    layout(wrap ? text_rect.width - 4 : 1e9f);
    follow_cursor();

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(W), FIXED(H) } } }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(MENU_H) } },
                       .custom = lay_decor((Decor){ .fill = T.sidebar }) }) {
            menu_bar(u);
            lay_line();
        }
        Decor page = { .fill = T.dark ? gfx_rgb(0x191822) : WHITE, .hit = ID_TEXT, .paint = paint_text };
        CLAY_AUTO_ID({ .layout.sizing = { GROW, FIXED(area.height) }, .custom = lay_decor(page) }) {}
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(STATUS_H) } },
                       .custom = lay_decor((Decor){ .fill = T.sidebar }) }) {
            lay_line();
            status_bar(W);
        }
    }
    lay_end();
    ui_scrollbar(area, nlines * line_h() + 14, scroll);
    wl_set_cursor(u->hover_id == ID_TEXT ? "text" : "default");
}

/* ---------------------------------------------------------------- input */

static int point_to_pos(float x, float y)
{
    int line = (int)floorf((y - text_rect.y + scroll) / line_h());
    if (line < 0) return 0;
    if (line >= nlines) return len;
    return pos_at(line, x - text_rect.x + scroll_x);
}

static void press(Ui *u, const Hit *h, const Event *e)
{
    if (h->id != ID_TEXT) return;
    int p = point_to_pos(e->x, e->y);
    if (e->clicks == 2) { // word
        int a = p, b = p;
        while (a > 0 && is_word(buf[a - 1])) a--;
        while (b < len && is_word(buf[b])) b++;
        anchor = a;
        cursor = b;
    } else if (e->clicks >= 3) { // line
        int a = p, b = p;
        while (a > 0 && buf[a - 1] != '\n') a--;
        while (b < len && buf[b] != '\n') b++;
        anchor = a;
        cursor = b < len ? b + 1 : b;
    } else {
        if (e->mods & MOD_SHIFT) {
            if (anchor < 0) anchor = cursor;
        } else
            anchor = p;
        cursor = p;
    }
    edit_kind = 0;
    goal_x = -1;
    follow = true;
}

static void drag(const Hit *h, const Event *e)
{
    if (h->id != ID_TEXT || e->type != EV_MOTION) return;
    cursor = point_to_pos(e->x, e->y);
    follow = true;
}

static void click(Ui *u, const Hit *h, const Event *e)
{
    float x = h->r.x, y = h->r.y + h->r.height + 2;
    if (h->id == ID_FILE) {
        MenuItem m[] = {
            { "New window", "plus", "Ctrl+N", M_NEW },   { "Open…", "folder", "Ctrl+O", M_OPEN },
            { "Save", "check", "Ctrl+S", M_SAVE },       { "Save as…", "document", NULL, M_SAVE_AS },
            { .separator = true },                       { "Close", "close", "Ctrl+W", M_EXIT },
        };
        app_menu(x, y, m, 6, command);
    } else if (h->id == ID_EDIT) {
        MenuItem m[] = {
            { "Undo", "chevron-left", "Ctrl+Z", M_UNDO, .disabled = !nundo },
            { "Redo", "chevron-right", "Ctrl+Y", M_REDO, .disabled = !nredo },
            { .separator = true },
            { "Cut", "cut", "Ctrl+X", M_CUT, .disabled = !has_selection() },
            { "Copy", "copy", "Ctrl+C", M_COPY, .disabled = !has_selection() },
            { "Paste", "paste", "Ctrl+V", M_PASTE },
            { "Delete", "trash", "Del", M_DELETE, .disabled = !has_selection() },
            { .separator = true },
            { "Select all", "check", "Ctrl+A", M_ALL },
        };
        app_menu(x, y, m, 9, command);
    } else if (h->id == ID_VIEW) {
        MenuItem m[] = {
            { "Word wrap", wrap ? "check" : NULL, NULL, M_WRAP },
            { .separator = true },
            { "Zoom in", "plus", "Ctrl+=", M_ZOOM_IN },
            { "Zoom out", "minus", "Ctrl+-", M_ZOOM_OUT },
            { "Reset zoom", "refresh", "Ctrl+0", M_ZOOM_RESET },
        };
        app_menu(x, y, m, 5, command);
    } else if (h->id == ID_NEW)
        new_window();
}

static void context(Ui *u, const Hit *h, const Event *e)
{
    if (h->id != ID_TEXT) return;
    MenuItem m[] = {
        { "Cut", "cut", "Ctrl+X", M_CUT, .disabled = !has_selection() },
        { "Copy", "copy", "Ctrl+C", M_COPY, .disabled = !has_selection() },
        { "Paste", "paste", "Ctrl+V", M_PASTE },
        { .separator = true },
        { "Select all", "check", "Ctrl+A", M_ALL },
    };
    app_menu(e->x, e->y, m, 5, command);
}

static void move_to(int p, bool extend, bool keep_goal)
{
    if (extend) {
        if (anchor < 0) anchor = cursor;
    } else
        anchor = -1;
    cursor = p;
    follow = true;
    edit_kind = 0;
    if (!keep_goal) goal_x = -1;
}

static void move_lines(int by, bool extend)
{
    int l = line_of(cursor);
    if (goal_x < 0) goal_x = span_width(lines[l].start, cursor);
    int to = l + by;
    if (to < 0) move_to(0, extend, true);
    else if (to >= nlines) move_to(len, extend, true);
    else move_to(pos_at(to, goal_x), extend, true);
}

static bool key(const Event *e)
{
    bool ctrl = e->mods & MOD_CTRL, shift = e->mods & MOD_SHIFT;
    layout(layout_width);
    if (ctrl) {
        switch (e->sym) {
        case XKB_KEY_s: command(shift ? M_SAVE_AS : M_SAVE); return true;
        case XKB_KEY_S: command(M_SAVE_AS); return true;
        case XKB_KEY_o: command(M_OPEN); return true;
        case XKB_KEY_n: command(M_NEW); return true;
        case XKB_KEY_z: command(shift ? M_REDO : M_UNDO); return true;
        case XKB_KEY_y: command(M_REDO); return true;
        case XKB_KEY_x: command(M_CUT); return true;
        case XKB_KEY_c: command(M_COPY); return true;
        case XKB_KEY_v: command(M_PASTE); return true;
        case XKB_KEY_a: command(M_ALL); return true;
        case XKB_KEY_equal:
        case XKB_KEY_plus: command(M_ZOOM_IN); return true;
        case XKB_KEY_minus: command(M_ZOOM_OUT); return true;
        case XKB_KEY_0: command(M_ZOOM_RESET); return true;
        case XKB_KEY_Left: move_to(word_left(cursor), shift, false); return true;
        case XKB_KEY_Right: move_to(word_right(cursor), shift, false); return true;
        case XKB_KEY_Home: move_to(0, shift, false); return true;
        case XKB_KEY_End: move_to(len, shift, false); return true;
        case XKB_KEY_BackSpace:
            if (!has_selection()) anchor = word_left(cursor);
            delete_selection();
            return true;
        case XKB_KEY_Delete:
            if (!has_selection()) anchor = word_right(cursor);
            delete_selection();
            return true;
        default: return false;
        }
    }
    int l = line_of(cursor);
    int page = (int)(text_rect.height / line_h()) - 1;
    switch (e->sym) {
    case XKB_KEY_Left:
        if (has_selection() && !shift) move_to(sel_start(), false, false);
        else move_to(utf8_prev(buf, cursor), shift, false);
        return true;
    case XKB_KEY_Right:
        if (has_selection() && !shift) move_to(sel_end(), false, false);
        else move_to(cursor < len ? utf8_next(buf, cursor) : len, shift, false);
        return true;
    case XKB_KEY_Up: move_lines(-1, shift); return true;
    case XKB_KEY_Down: move_lines(1, shift); return true;
    case XKB_KEY_Page_Up: move_lines(-page, shift); return true;
    case XKB_KEY_Page_Down: move_lines(page, shift); return true;
    case XKB_KEY_Home: move_to(lines[l].start, shift, false); return true;
    case XKB_KEY_End: move_to(pos_at(l, 1e9f), shift, false); return true;
    case XKB_KEY_BackSpace:
        if (has_selection()) delete_selection();
        else if (cursor > 0) {
            before_edit(2);
            erase(utf8_prev(buf, cursor), cursor);
            changed();
        }
        return true;
    case XKB_KEY_Delete:
        if (has_selection()) delete_selection();
        else if (cursor < len) {
            before_edit(3);
            erase(cursor, utf8_next(buf, cursor));
            changed();
        }
        return true;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: insert("\n", 1, 0); return true;
    case XKB_KEY_Tab: insert("\t", 1, 1); return true;
    case XKB_KEY_Escape: anchor = -1; return true;
    default:
        if (e->text[0]) {
            insert(e->text, (int)strlen(e->text), e->text[0] == ' ' ? 4 : 1);
            return true;
        }
        return false;
    }
}

static void scroll_text(const Event *e)
{
    float max_scroll = fmaxf(0, nlines * line_h() - text_rect.height);
    if (e->mods & MOD_CTRL) set_zoom(zoom + (e->scroll < 0 ? 0.1f : -0.1f));
    else scroll = fmaxf(0, fminf(scroll + e->scroll * 3, max_scroll));
}

static void init(int argc, char **argv)
{
    set_text("", 0);
    if (argc > 0) {
        char full[1200];
        char *real = realpath(argv[0], NULL);
        str_copy(full, sizeof full, real ? real : argv[0]);
        free(real);
        if (full[0] != '/') {
            char cwd[900];
            if (getcwd(cwd, sizeof cwd)) snprintf(full, sizeof full, "%s/%s", cwd, argv[0]);
        }
        load(full);
    } else
        update_title();
}

const AppDef notepad_app = {
    .name = "notepad", .title = "Notepad", .width = 760, .height = 520, .init = init, .draw = draw, .click = click,
    .press = press, .drag = drag, .context = context, .key = key, .scroll = scroll_text, .close = close_request,
};
