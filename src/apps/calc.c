// Standard calculator with history.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"

enum { ID_KEY = 10, ID_HIST, ID_CLEAR_HIST };
enum { K_PCT, K_CE, K_C, K_BS, K_INV, K_SQR, K_ROOT, K_DIV, K_7, K_8, K_9, K_MUL, K_4, K_5, K_6, K_SUB,
       K_1, K_2, K_3, K_ADD, K_NEG, K_0, K_DOT, K_EQ, K_COUNT };

static const char *labels[K_COUNT] = {
    "%", "CE", "C", "", "1/x", "x²", "√x", "÷", "7", "8", "9", "×", "4", "5", "6", "−", "1", "2", "3", "+",
    "±", "0", ".", "=",
};

static char entry[128] = "0", expr[160];
static double acc;
static char op;          // pending operator or 0
static bool fresh = true, error;
static struct { char expr[160], result[128]; } hist[30];
static int nhist;
static int flash = -1;
static double flash_at;

static double value(void) { return strtod(entry, NULL); }

static void show(double v)
{
    if (!isfinite(v)) {
        snprintf(entry, sizeof entry, "%s", isnan(v) ? _("Invalid input") : _("Cannot divide by zero"));
        error = true;
        return;
    }
    if (fabs(v) >= 1e16) snprintf(entry, sizeof entry, "%.10g", v);
    else {
        snprintf(entry, sizeof entry, "%.12g", v);
    }
}

static double apply(double a, char o, double b)
{
    switch (o) {
    case '+': return a + b;
    case '-': return a - b;
    case '*': return a * b;
    case '/': return b == 0 ? INFINITY : a / b;
    }
    return b;
}

static const char *sym(char o) { return o == '+' ? "+" : o == '-' ? "−" : o == '*' ? "×" : "÷"; }

static void clear_all(void)
{
    str_copy(entry, sizeof entry, "0");
    expr[0] = 0;
    op = 0;
    acc = 0;
    fresh = true;
    error = false;
}

static void push_history(const char *e, const char *r)
{
    if (nhist == 30) {
        memmove(hist, hist + 1, sizeof hist[0] * 29);
        nhist--;
    }
    str_copy(hist[nhist].expr, sizeof hist[0].expr, e);
    str_copy(hist[nhist++].result, sizeof hist[0].result, r);
}

static void digit(char d)
{
    if (error) clear_all();
    if (fresh) {
        str_copy(entry, sizeof entry, "0");
        fresh = false;
        if (!op) expr[0] = 0;
    }
    if (d == '.') {
        if (!strchr(entry, '.')) strncat(entry, ".", sizeof entry - strlen(entry) - 1);
        return;
    }
    if (!strcmp(entry, "0")) entry[0] = d;
    else if (strlen(entry) < 16) {
        size_t n = strlen(entry);
        entry[n] = d;
        entry[n + 1] = 0;
    }
}

static void operate(char o)
{
    if (error) return;
    if (op && !fresh) {
        double r = apply(acc, op, value());
        show(r);
        if (error) return;
        acc = r;
    } else
        acc = value();
    op = o;
    char num[64];
    format_number(acc, num, sizeof num);
    snprintf(expr, sizeof expr, "%s %s", num, sym(o));
    fresh = true;
}

static void equals(void)
{
    if (error) {
        clear_all();
        return;
    }
    if (!op) return;
    double b = value(), r = apply(acc, op, b);
    char bs[64], as[64];
    format_number(acc, as, sizeof as);
    format_number(b, bs, sizeof bs);
    snprintf(expr, sizeof expr, "%s %s %s =", as, sym(op), bs);
    show(r);
    if (!error) push_history(expr, entry);
    op = 0;
    fresh = true;
}

static void unary(int k)
{
    if (error) return;
    double v = value();
    switch (k) {
    case K_INV: v = v == 0 ? INFINITY : 1 / v; break;
    case K_SQR: v = v * v; break;
    case K_ROOT: v = v < 0 ? NAN : sqrt(v); break;
    case K_PCT: v = op == '+' || op == '-' ? acc * v / 100 : v / 100; break;
    case K_NEG: v = -v; break;
    }
    bool typing = !fresh;
    show(v);
    if (k != K_NEG) fresh = true;
    else fresh = !typing;
    if (k == K_PCT && op) fresh = false;
}

static void press_key(int k)
{
    flash = k;
    flash_at = now_s();
    if (k >= K_7 && k <= K_9) digit('7' + (k - K_7));
    else if (k >= K_4 && k <= K_6) digit('4' + (k - K_4));
    else if (k >= K_1 && k <= K_3) digit('1' + (k - K_1));
    else
        switch (k) {
        case K_0: digit('0'); break;
        case K_DOT: digit('.'); break;
        case K_ADD: operate('+'); break;
        case K_SUB: operate('-'); break;
        case K_MUL: operate('*'); break;
        case K_DIV: operate('/'); break;
        case K_EQ: equals(); break;
        case K_C: clear_all(); break;
        case K_CE:
            if (error) clear_all();
            str_copy(entry, sizeof entry, "0");
            fresh = true;
            break;
        case K_BS:
            if (error) clear_all();
            else if (!fresh) {
                size_t n = strlen(entry);
                if (n > 1) entry[n - 1] = 0;
                else str_copy(entry, sizeof entry, "0");
                if (!strcmp(entry, "-")) str_copy(entry, sizeof entry, "0");
            }
            break;
        default: unary(k); break;
        }
}

// Thousands separators for display.
static void pretty(const char *in, char *out, size_t n)
{
    if (error || strchr(in, 'e')) {
        str_copy(out, n, in);
        return;
    }
    // i18n: between groups of digits, such as "," or a non-breaking space
    const char *group = tr_c("digit group separator", ",");
    // i18n: the size of the last group of digits and of the others, "3;2" in India
    int last = 3, rest = 3;
    sscanf(tr_c("digit grouping", "3;3"), "%d;%d", &last, &rest);
    if (last < 1 || rest < 1) last = rest = 3;
    const char *p = in;
    size_t j = 0;
    if (*p == '-') out[j++] = '-', p++;
    size_t digits = strcspn(p, ".");
    for (size_t i = 0; i < digits && j + strlen(group) + 2 < n; i++) {
        size_t left = digits - i;
        if (i && left >= (size_t)last && (left - last) % rest == 0) j += snprintf(out + j, n - j, "%s", group);
        out[j++] = p[i];
    }
    for (const char *q = p + digits; *q && j + 5 < n; q++) {
        if (*q == '.') j += snprintf(out + j, n - j, "%s", tr_c("decimal separator", "."));
        else out[j++] = *q;
    }
    out[j] = 0;
}

// Font sizes come from fixed steps, since each new size costs a glyph atlas.
static float font_step(float want, float least)
{
    static const float steps[] = { 36, 30, 26, 22, 18, 15, 13 };
    for (size_t i = 0; i < sizeof steps / sizeof *steps; i++)
        if (steps[i] <= want) return fmaxf(least, steps[i]);
    return least;
}

static void key_cell(Ui *u, int k, float fs_digit, float fs_word, float fs_sign)
{
    bool num = k == K_0 || k == K_DOT || k == K_NEG || (k >= K_7 && k <= K_9) || (k >= K_4 && k <= K_6) ||
               (k >= K_1 && k <= K_3);
    bool sign = k == K_DIV || k == K_MUL || k == K_SUB || k == K_ADD || k == K_EQ;
    bool hot = ui_hot(u, ID_KEY, k), held = ui_held(u, ID_KEY, k) || (flash == k && now_s() - flash_at < 0.12);
    Color bg = T.dark ? gfx_rgba(0xffffff, num ? 28 : 15) : gfx_rgba(0xffffff, num ? 255 : 170);
    if (k == K_EQ) bg = held ? gfx_fade(T.accent, 0.8f) : hot ? gfx_mix(T.accent, WHITE, 0.1f) : T.accent;
    else if (held) bg = gfx_fade(bg, 0.5f);
    else if (hot) bg = T.dark ? gfx_rgba(0xffffff, 40) : gfx_rgb(0xf0eef8);
    Color fg = k == K_EQ ? T.on_accent : T.text;
    Decor key = { .radius = 7, .fill = bg, .border = T.dark ? 0 : 1, .line = T.stroke, .hit = ID_KEY, .arg = k };
    CLAY_AUTO_ID({ .layout = { .sizing = { GROW, GROW }, .childAlignment = { CENTER_X, CENTER_Y } },
                   .custom = lay_decor(key) }) {
        if (k == K_BS) lay_glyph("backspace", fs_digit + 2, fg);
        else
            lay_label_center(num ? FW_SEMIBOLD : FW_REGULAR, sign ? fs_sign : num ? fs_digit : fs_word, fg,
                             k == K_DOT ? tr_c("decimal separator", ".") : labels[k]);
    }
}

static void keypad(Ui *u, float bh, float gap)
{
    // Labels grow with the buttons.
    float fs_digit = font_step(bh * 0.3f, 13), fs_word = font_step(bh * 0.25f, 12), fs_sign = font_step(bh * 0.37f, 15);
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW }, .padding = { 5, 5, 0, 6 },
                               .childGap = (uint16_t)gap } }) {
        for (int row = 0; row < K_COUNT / 4; row++)
            CLAY_AUTO_ID({ .layout = { .sizing = { GROW, GROW }, .childGap = (uint16_t)gap } }) {
                for (int k = row * 4; k < row * 4 + 4; k++) key_cell(u, k, fs_digit, fs_word, fs_sign);
            }
    }
}

static void history(Ui *u, float H)
{
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(1), GROW }, .custom = lay_decor((Decor){ .fill = T.stroke }) }) {}
    CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, GROW } } }) {
        CLAY_AUTO_ID({ .layout = { .sizing = { GROW, FIXED(44) }, .padding = { 15, 0, 14, 0 } } }) {
            lay_text(FW_SEMIBOLD, 14, T.text, _("History"));
        }
        if (!nhist) CLAY_AUTO_ID({ .layout.padding = { 15, 0, 4, 0 } }) {
                lay_text(FW_REGULAR, 12.5f, T.text3, _("Nothing yet"));
            }
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .padding = { 7, 0, 0, 0 }, .childGap = 4 } }) {
            float y = 44;
            for (int i = nhist - 1; i >= 0 && y < H - 100; i--, y += 56) {
                Decor item = { .radius = 7, .fill = ui_hot(u, ID_HIST, i) ? T.card_hover : BLANK,
                               .hit = ID_HIST, .arg = i };
                CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(204), FIXED(52) },
                                           .padding = { 8, 8, 8, 0 } },
                               .custom = lay_decor(item) }) {
                    lay_label_right(FW_REGULAR, 11.5f, T.text3, hist[i].expr);
                    lay_space(FIXED(0), FIXED(6.5f));
                    char result[128];
                    pretty(hist[i].result, result, sizeof result);
                    lay_label_right(FW_SEMIBOLD, 17, T.text, result);
                }
            }
        }
    }
}

static void draw(Win *w, Ui *u)
{
    float W = (float)w->width, H = (float)w->height;
    bool side = W >= 520;
    float cw = side ? W - 220 : W;

    // The display takes about a quarter of the height; short windows drop the mode title.
    float top = fminf(180, fmaxf(56, H * 0.23f));
    bool roomy = top >= 100;
    char shown[96];
    pretty(entry, shown, sizeof shown);
    static const float big[] = { 16, 20, 26, 34, 44, 56 };
    int n = error ? 2 : 5;
    while (n > 0 && (big[n] > top * 0.36f || gfx_text_w(FW_DISPLAY, big[n], shown) > cw - 32)) n--;
    float size = big[n];
    float gap = H < 360 ? 2 : 3;

    lay_begin(u, W, H);
    CLAY_AUTO_ID({ .layout.sizing = { FIXED(W), FIXED(H) } }) {
        CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { FIXED(cw), GROW } } }) {
            CLAY_AUTO_ID({ .layout = { .layoutDirection = TTB, .sizing = { GROW, FIXED(top) },
                                       .padding = { 16, 16, 0, roomy ? 16 : 8 } } }) {
                if (roomy) CLAY_AUTO_ID({ .layout.padding = { 0, 0, 14, 0 } }) {
                        lay_text(FW_SEMIBOLD, 14, T.text, _("Standard"));
                    }
                lay_space(FIXED(0), GROW);
                if (expr[0]) {
                    lay_text_right(GROW, FW_REGULAR, 13, T.text2, expr);
                    lay_space(FIXED(0), FIXED(9));
                }
                lay_text_right(GROW, FW_DISPLAY, size, T.text, shown);
            }
            keypad(u, (H - top - 6 - gap * 5) / 6, gap);
        }
        if (side)
            CLAY_AUTO_ID({ .layout.sizing = { FIXED(220), GROW } }) { history(u, H); }
        if (side && nhist)
            CLAY_AUTO_ID({ .floating = AT(W - 40, H - 40) }) {
                lay_icon_button(32, 32, ID_CLEAR_HIST, 0, "trash", 16, true);
            }
    }
    lay_end();
}

static void click(Ui *u, const Hit *h, const Event *e)
{
    if (h->id == ID_KEY) press_key(h->arg);
    else if (h->id == ID_HIST) {
        // With an operation pending the value is its second operand; otherwise show where it came from.
        if (!op) str_copy(expr, sizeof expr, hist[h->arg].expr);
        str_copy(entry, sizeof entry, hist[h->arg].result);
        fresh = true;
        error = false;
    } else if (h->id == ID_CLEAR_HIST)
        nhist = 0;
}

static bool key(const Event *e)
{
    if (e->mods & MOD_CTRL) {
        if (e->sym == XKB_KEY_c) {
            char number[128]; // with the language's decimal separator
            str_copy(number, sizeof number, entry);
            char *dot = error ? NULL : strchr(number, '.');
            const char *sep = tr_c("decimal separator", ".");
            if (dot && sep[0] && !sep[1]) *dot = sep[0];
            wl_copy(number);
            return true;
        }
        if (e->sym == XKB_KEY_v) {
            char *t = wl_paste();
            if (t) {
                double v;
                if (eval_expr(t, &v)) {
                    show(v);
                    fresh = true;
                }
                free(t);
            }
            return true;
        }
        return false;
    }
    switch (e->sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: press_key(K_EQ); return true;
    case XKB_KEY_Escape: press_key(K_C); return true;
    case XKB_KEY_Delete: press_key(K_CE); return true;
    case XKB_KEY_BackSpace: press_key(K_BS); return true;
    case XKB_KEY_F9: press_key(K_NEG); return true;
    }
    const char *t = e->text;
    if (t[0] >= '0' && t[0] <= '9') {
        static const int map[] = { K_0, K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9 };
        press_key(map[t[0] - '0']);
    } else if (t[0] == '.' || t[0] == ',') press_key(K_DOT);
    else if (t[0] == '+') press_key(K_ADD);
    else if (t[0] == '-') press_key(K_SUB);
    else if (t[0] == '*') press_key(K_MUL);
    else if (t[0] == '/') press_key(K_DIV);
    else if (t[0] == '=') press_key(K_EQ);
    else if (t[0] == '%') press_key(K_PCT);
    else return false;
    return true;
}

static void tick(void)
{
    if (flash >= 0) {
        flash = -1;
        app_redraw();
    }
}

static double tick_deadline(void) { return flash >= 0 ? flash_at + 0.12 : 0; }

const AppDef calc_app = {
    .name = "calc", .title = N_("Calculator"), .width = 560, .height = 500, .draw = draw, .click = click, .key = key,
    .tick = tick, .tick_deadline = tick_deadline,
};
