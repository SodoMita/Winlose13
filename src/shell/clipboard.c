// Clipboard history (Win+V): text and pictures copied anywhere, followed
// through wlr-data-control. Kept in memory only and gone when the shell exits.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "shell.h"
#include "../fileclip.h"
#include "wlr-data-control-unstable-v1-client-protocol.h"

#define MAX_CLIPS 25
#define MAX_TEXT (256u * 1024)
#define MAX_IMAGE (12u * 1024 * 1024)
#define OWN_MIME "application/x-winlose-history" // marks what we offer ourselves

typedef struct {
    char *data; // text (NUL terminated) or PNG bytes
    size_t len;
    bool image, pinned;
    long long time;
    Texture2D thumb; // pictures: made when first drawn
} Clip;

static Clip clips[MAX_CLIPS];
static int nclips;
static Texture2D unused[MAX_CLIPS * 2]; // unloaded while drawing
static int nunused;

static struct zwlr_data_control_manager_v1 *manager;
static struct zwlr_data_control_device_v1 *device;

typedef struct {
    bool utf8, utf8_string, plain, png, secret, ours, our_files;
} Offer;

// The selection being read, if any.
static struct {
    int fd;
    char *buf;
    size_t len, cap;
    bool image;
    double deadline;
} reading = { .fd = -1 };

// The picked entry, while it is what Ctrl+V pastes.
static struct zwlr_data_control_source_v1 *source;
static char *offered;
static size_t offered_len;
static bool offered_image;

static double paste_at; // when to type Ctrl+V into the window underneath
static bool paste_terminal;

void clipboard_bind(struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    if (!strcmp(iface, zwlr_data_control_manager_v1_interface.name) && !manager)
        manager = wl_registry_bind(reg, name, &zwlr_data_control_manager_v1_interface, ver < 2 ? ver : 2);
}

/* ---------------------------------------------------------------- history */

static void forget(int i)
{
    free(clips[i].data);
    if (clips[i].thumb.id && nunused < (int)(sizeof unused / sizeof *unused)) unused[nunused++] = clips[i].thumb;
    memmove(&clips[i], &clips[i + 1], sizeof *clips * (nclips - i - 1));
    nclips--;
}

// Takes ownership of data.
static void remember(char *data, size_t len, bool image)
{
    bool pinned = false;
    for (int i = 0; i < nclips; i++) // copying it again only moves it up
        if (clips[i].image == image && clips[i].len == len && !memcmp(clips[i].data, data, len)) {
            pinned = clips[i].pinned;
            forget(i);
            break;
        }
    if (nclips == MAX_CLIPS) {
        int drop = nclips - 1;
        while (drop > 0 && clips[drop].pinned) drop--;
        forget(drop);
    }
    memmove(&clips[1], &clips[0], sizeof *clips * nclips);
    clips[0] = (Clip){ .data = data, .len = len, .image = image, .pinned = pinned, .time = (long long)time(NULL) };
    nclips++;
    if (popup_kind() == POP_CLIPBOARD) popup_redraw();
}

/* ---------------------------------------------------------------- reading */

static void stop_reading(void)
{
    if (reading.fd >= 0) close(reading.fd);
    reading.fd = -1;
    free(reading.buf);
    reading.buf = NULL;
}

static void offer_mime(void *d, struct zwlr_data_control_offer_v1 *o, const char *mime)
{
    Offer *f = d;
    if (!strcmp(mime, "text/plain;charset=utf-8")) f->utf8 = true;
    else if (!strcmp(mime, "UTF8_STRING")) f->utf8_string = true;
    else if (!strcmp(mime, "text/plain")) f->plain = true;
    else if (!strcmp(mime, "image/png")) f->png = true;
    else if (!strcmp(mime, "x-kde-passwordManagerHint")) f->secret = true; // password managers
    else if (!strcmp(mime, OWN_MIME)) f->ours = true;
    else if (!strcmp(mime, OUR_FILES_MIME)) f->our_files = true;
}
static const struct zwlr_data_control_offer_v1_listener offer_listener = { .offer = offer_mime };

static void drop_offer(struct zwlr_data_control_offer_v1 *o)
{
    free(zwlr_data_control_offer_v1_get_user_data(o));
    zwlr_data_control_offer_v1_destroy(o);
}

static void on_offer(void *d, struct zwlr_data_control_device_v1 *dev, struct zwlr_data_control_offer_v1 *o)
{
    zwlr_data_control_offer_v1_add_listener(o, &offer_listener, calloc(1, sizeof(Offer)));
}

static void on_selection(void *d, struct zwlr_data_control_device_v1 *dev, struct zwlr_data_control_offer_v1 *o)
{
    if (!o) return;
    Offer *f = zwlr_data_control_offer_v1_get_user_data(o);
    if (f && !f->our_files) fileclip_clear(); // copying anything else cancels a cut
    const char *mime = !f          ? NULL
                       : f->utf8   ? "text/plain;charset=utf-8"
                       : f->utf8_string ? "UTF8_STRING"
                       : f->plain  ? "text/plain"
                       : f->png    ? "image/png"
                                   : NULL;
    int fd[2];
    if (mime && !f->secret && !f->ours && !pipe2(fd, O_CLOEXEC)) {
        stop_reading();
        zwlr_data_control_offer_v1_receive(o, mime, fd[1]);
        close(fd[1]);
        fcntl(fd[0], F_SETFL, O_NONBLOCK);
        reading.fd = fd[0];
        reading.len = 0;
        reading.cap = 8192;
        reading.buf = malloc(reading.cap);
        reading.image = !strcmp(mime, "image/png");
        reading.deadline = now_s() + 3;
    }
    drop_offer(o);
}

static void on_primary(void *d, struct zwlr_data_control_device_v1 *dev, struct zwlr_data_control_offer_v1 *o)
{
    if (o) drop_offer(o);
}

static void on_finished(void *d, struct zwlr_data_control_device_v1 *dev)
{
    zwlr_data_control_device_v1_destroy(dev);
    device = NULL;
}

static const struct zwlr_data_control_device_v1_listener device_listener = {
    .data_offer = on_offer, .selection = on_selection, .finished = on_finished, .primary_selection = on_primary,
};

int clipboard_fd(void) {
    if (wl_is_x11()) { return x11_clipboard_fd();  } return reading.fd; }

void clipboard_pump(void) {
    if (wl_is_x11()) { x11_clipboard_pump(); return; }
    if (reading.fd < 0) return;
    size_t max = reading.image ? MAX_IMAGE : MAX_TEXT;
    for (;;) {
        if (reading.len + 4096 >= reading.cap) {
            char *bigger = reading.cap > max ? NULL : realloc(reading.buf, reading.cap * 2);
            if (!bigger) {
                stop_reading();
                return;
            }
            reading.buf = bigger;
            reading.cap *= 2;
        }
        ssize_t n = read(reading.fd, reading.buf + reading.len, reading.cap - reading.len - 1);
        if (n > 0) {
            reading.len += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return; // more to come
        if (n == 0 && reading.len && reading.len <= max) {
            reading.buf[reading.len] = 0;
            remember(reading.buf, reading.len, reading.image);
            reading.buf = NULL;
        }
        stop_reading();
        return;
    }
}

/* ---------------------------------------------------------------- pasting */

static void src_send(void *d, struct zwlr_data_control_source_v1 *s, const char *mime, int32_t fd)
{
    const char *p = offered;
    size_t left = offered ? offered_len : 0;
    fcntl(fd, F_SETFL, O_NONBLOCK);
    while (left) {
        ssize_t n = write(fd, p, left);
        if (n > 0) {
            p += n;
            left -= (size_t)n;
            continue;
        }
        // Wait for the reader, but never let a stuck one freeze the shell.
        struct pollfd w = { .fd = fd, .events = POLLOUT };
        if ((errno != EAGAIN && errno != EINTR) || poll(&w, 1, 500) <= 0) break;
    }
    close(fd);
}

static void src_cancelled(void *d, struct zwlr_data_control_source_v1 *s)
{
    zwlr_data_control_source_v1_destroy(s);
    if (s == source) source = NULL;
}

static const struct zwlr_data_control_source_v1_listener source_listener = {
    .send = src_send, .cancelled = src_cancelled,
};

// The shell pastes its history entry from here (it cannot wait for src_send).
static int own_clip(const char *mime, const char **data, size_t *len)
{
    if (!source || !offered) return -1;
    if (offered_image ? strcmp(mime, "image/png") : strcmp(mime, "text/plain;charset=utf-8")) return 0;
    *data = offered;
    *len = offered_len;
    return 1;
}

static void offer_clip(const Clip *c)
{
    if (!device) return;
    char *copy = malloc(c->len + 1);
    if (!copy) return;
    memcpy(copy, c->data, c->len);
    copy[c->len] = 0;
    free(offered);
    offered = copy;
    offered_len = c->len;
    offered_image = c->image;
    if (source) zwlr_data_control_source_v1_destroy(source);
    source = zwlr_data_control_manager_v1_create_data_source(manager);
    zwlr_data_control_source_v1_add_listener(source, &source_listener, NULL);
    if (c->image)
        zwlr_data_control_source_v1_offer(source, "image/png");
    else {
        static const char *types[] = { "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT" };
        for (int i = 0; i < 5; i++) zwlr_data_control_source_v1_offer(source, types[i]);
    }
    zwlr_data_control_source_v1_offer(source, OWN_MIME);
    zwlr_data_control_device_v1_set_selection(device, source);
}

double clipboard_deadline(void)
{
    if (wl_is_x11()) return x11_clipboard_deadline();
    if (paste_at && reading.fd >= 0) return paste_at < reading.deadline ? paste_at : reading.deadline;
    if (paste_at) return paste_at;
    return reading.fd >= 0 ? reading.deadline : 0;
}

void clipboard_tick(void) {
    if (wl_is_x11()) { x11_clipboard_tick(); return; }
    if (reading.fd >= 0 && now_s() > reading.deadline) stop_reading();
    if (paste_at > 0 && now_s() >= paste_at) {
        paste_at = 0;
        keys_type('v', true, paste_terminal, false, false);
    }
}

// Copies the entry and pastes it into the window that had focus.
static void use_clip(int i)
{
    if (i < 0 || i >= nclips) return;
    offer_clip(&clips[i]);
    Toplevel *t = toplevel_last_focused();
    popup_close();
    if (!t) return;
    const char *id = t->app_id;
    paste_terminal = strcasestr(id, "term") || strcasestr(id, "foot") || strcasestr(id, "kitty") ||
                     strcasestr(id, "alacritty") || strcasestr(id, "konsole");
    paste_at = now_s() + 0.15; // let the window take the keyboard back
}

void clipboard_init(void) {
    if (wl_is_x11()) { x11_clipboard_init(); return; }
    if (!manager || !g_seat) return;
    device = zwlr_data_control_manager_v1_get_data_device(manager, g_seat);
    zwlr_data_control_device_v1_add_listener(device, &device_listener, NULL);
    wl_paste_hook = own_clip;
}

/* ---------------------------------------------------------------- flyout */

enum { ID_CLIP = 800, ID_CLIP_PIN, ID_CLIP_DEL, ID_CLIP_CLEAR };

#define CARD_TEXT_LINES 3
#define THUMB_H 96

static float scroll, scroll_max;
static Smooth smooth;
static Rectangle list_view;

static void open_clipboard(void) {
    if (wl_is_x11()) { x11_open_clipboard(); return; }
    scroll = 0;
}

// The preview text without carriage returns and tabs.
static void preview(const Clip *c, char *out, size_t n)
{
    size_t j = 0;
    for (size_t i = 0; i < c->len && j + 5 < n; i++) {
        char ch = c->data[i];
        if (ch == '\r') continue;
        if (ch == '\t') {
            memcpy(out + j, "    ", 4);
            j += 4;
        } else
            out[j++] = ch;
    }
    out[j] = 0;
    while (j && ((unsigned char)out[j - 1] & 0xC0) == 0x80) j--; // not half a character
    if (j && (unsigned char)out[j - 1] >= 0xC0) out[j - 1] = 0;
}

typedef struct {
    int i;
} Body;

static void paint_text_body(Rectangle r, const void *data)
{
    const Body *b = data;
    char text[512];
    preview(&clips[b->i], text, sizeof text);
    gfx_text_wrap(FW_REGULAR, 13, r.x, r.y, r.width, CARD_TEXT_LINES, T.text, text);
}

static void paint_image_body(Rectangle r, const void *data)
{
    const Body *b = data;
    Clip *c = &clips[b->i];
    if (!c->thumb.id) {
        Image img = LoadImageFromMemory(".png", (const unsigned char *)c->data, (int)c->len);
        if (img.data) {
            float k = fminf(560.0f / img.width, (float)(THUMB_H * 2) / img.height);
            if (k < 1) ImageResize(&img, (int)fmaxf(1, img.width * k), (int)fmaxf(1, img.height * k));
            c->thumb = LoadTextureFromImage(img);
            SetTextureFilter(c->thumb, TEXTURE_FILTER_BILINEAR);
            UnloadImage(img);
        }
    }
    if (!c->thumb.id) {
        gfx_text(FW_REGULAR, 13, r.x, r.y, T.text2, _("Picture"));
        return;
    }
    float k = fminf(r.width / c->thumb.width, r.height / c->thumb.height);
    float w = c->thumb.width * k, h = c->thumb.height * k;
    gfx_image(c->thumb, (Rectangle){ 0, 0, (float)c->thumb.width, (float)c->thumb.height },
              (Rectangle){ r.x, r.y + (r.height - h) / 2, w, h }, 4, gfx_fade(WHITE, gfx_alpha));
}

static void clip_card(Ui *u, int i, float width)
{
    const Clip *c = &clips[i];
    float text_w = width - 12 - 32 - 8;
    float body_h = THUMB_H;
    if (!c->image) {
        char text[512];
        preview(c, text, sizeof text);
        int lines = gfx_text_wrap(FW_REGULAR, 13, 0, 0, text_w, CARD_TEXT_LINES, BLANK, text);
        body_h = (lines < 1 ? 1 : lines) * 18.2f - 4;
    }
    bool hot = ui_hot(u, ID_CLIP, i) || ui_hot(u, ID_CLIP_PIN, i) || ui_hot(u, ID_CLIP_DEL, i);
    CLAY_AUTO_ID({ .layout = { .sizing = { FIXED(width), FIT }, .padding = { 12, 0, 12, 12 }, .childGap = 8 },
                   .custom = lay_decor((Decor){ .radius = 7, .hit = ID_CLIP, .arg = i, .border = 1, .line = T.stroke,
                                                .fill = hot ? T.card_hover : T.card }) }) {
        CLAY_AUTO_ID({ .layout.sizing = { FIXED(text_w), FIT } }) {
            Body b = { i };
            lay_paint(FIXED(text_w), FIXED(body_h), c->image ? paint_image_body : paint_text_body, &b, sizeof b);
        }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(32), FIT } } }) {
            lay_icon_button(28, 24, ID_CLIP_PIN, i, c->pinned ? "unpin" : "pin", 13, true);
            lay_icon_button(28, 24, ID_CLIP_DEL, i, "close", 11, true);
        }
    }
}

static void draw_clipboard(Win *w, Ui *u, float t) {
    if (wl_is_x11()) { x11_draw_clipboard(w, u, t); return; }
    if (smooth_step(&smooth, &scroll, scroll_max)) win_redraw(w);
    while (nunused) UnloadTexture(unused[--nunused]);
    float W = (float)win_view_w(w), H = (float)win_view_h(w);
    float pw = fminf(360, W - 16), ph = fminf(480, H - 16);
    float x = W - pw - 8, y = H - TASKBAR_ZONE - ph - 8 + (1 - t) * 30;
    float cards = pw - 32;

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(pw), FIXED(ph) }, .padding = { 16, 16, 14, 8 } },
                   .floating = AT(x, y), .custom = lay_decor(panel_decor(8)) }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(32) }, .childAlignment.y = CENTER_Y } }) {
            lay_label(FW_SEMIBOLD, 14, T.text, _("Clipboard"));
            if (nclips) {
                Decor d = { .radius = 4, .hit = ID_CLIP_CLEAR, .border = 1, .line = T.stroke,
                            .fill = ui_hot(u, ID_CLIP_CLEAR, 0) ? T.card_hover : T.card };
                CLAY_AUTO_ID({ .layout = { .sizing = { FIT, FIXED(28) }, .padding = { 10, 10, 8, 0 } },
                               .custom = lay_decor(d) }) {
                    lay_text(FW_REGULAR, 12, T.text, _("Clear all"));
                }
            }
        }
        lay_space(FIXED(0), FIXED(8));
        CLAY(CLAY_ID("clips"), { .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .childGap = 6 },
                                 .clip = { .vertical = true, .childOffset = { 0, -scroll } } }) {
            if (!nclips) {
                CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .childGap = 10,
                                           .childAlignment = { CENTER_X, CENTER_Y } } }) {
                    lay_glyph("paste", 32, T.text3);
                    lay_text(FW_SEMIBOLD, 13, T.text, _("Nothing here yet"));
                    lay_text(FW_REGULAR, 12, T.text2, _("What you copy appears here to paste again."));
                }
            }
            for (int i = 0; i < nclips; i++) clip_card(u, i, cards);
        }
    }
    lay_end();

    Clay_ScrollContainerData list = Clay_GetScrollContainerData(CLAY_ID("clips"));
    if (list.found) {
        list_view = lay_rect(CLAY_ID("clips"));
        scroll_max = fmaxf(0, list.contentDimensions.height - list.scrollContainerDimensions.height);
        if (scroll > scroll_max) scroll = scroll_max;
        ui_scrollbar((Rectangle){ list_view.x + 9, list_view.y, list_view.width, list_view.height },
                     list.contentDimensions.height, scroll);
    }
    popup_fit_rect((Rectangle){ W - pw - 8, H - TASKBAR_ZONE - ph - 8 - 30, pw, ph + 50 });
}

static void click_clipboard(Ui *u, const Hit *h, const Event *e) {
    if (wl_is_x11()) { x11_click_clipboard(u, h, e); return; }
    switch (h->id) {
    case ID_CLIP: use_clip(h->arg); break;
    case ID_CLIP_PIN:
        if (h->arg < nclips) clips[h->arg].pinned = !clips[h->arg].pinned;
        break;
    case ID_CLIP_DEL:
        if (h->arg < nclips) forget(h->arg);
        break;
    case ID_CLIP_CLEAR: // pinned entries stay, as on Windows
        for (int i = nclips - 1; i >= 0; i--)
            if (!clips[i].pinned) forget(i);
        break;
    }
}

static bool key_clipboard(const Event *e) {
    if (wl_is_x11()) { return x11_key_clipboard(e); }
    int id, arg;
    bool on = popup_focus(&id, &arg) && id == ID_CLIP;
    if (e->sym == XKB_KEY_Delete && on && arg < nclips) {
        forget(arg);
        return true;
    }
    if ((e->sym == XKB_KEY_Return || e->sym == XKB_KEY_KP_Enter) && !popup_focus(NULL, NULL) && nclips) {
        use_clip(0);
        return true;
    }
    return false;
}

static void scroll_clipboard(const Event *e)
{
    smooth_event(&smooth, &scroll, e, scroll_max);
}

static void reveal_clipboard(const Hit *h)
{
    if (h->id != ID_CLIP && h->id != ID_CLIP_PIN && h->id != ID_CLIP_DEL) return;
    if (h->full.y < list_view.y) scroll -= list_view.y - h->full.y;
    else if (h->full.y + h->full.height > list_view.y + list_view.height)
        scroll += h->full.y + h->full.height - list_view.y - list_view.height;
    scroll = fmaxf(0, fminf(scroll, scroll_max));
}

const PopupClass clipboard_popup = {
    .open = open_clipboard, .draw = draw_clipboard, .click = click_clipboard, .key = key_clipboard,
    .scroll = scroll_clipboard, .reveal = reveal_clipboard, .first_focus = ID_CLIP,
};

