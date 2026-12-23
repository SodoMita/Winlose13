// Translations. Strings are written in English in the source and looked up in
// assets/i18n/<language>.po, a gettext catalog read at run time: no msgfmt and
// no system locale are needed. scripts/i18n.py keeps the catalogs up to date.
#ifndef WINLOSE_I18N_H
#define WINLOSE_I18N_H

// Loads the language chosen in Settings ("auto" follows LANGUAGE, LC_ALL,
// LC_MESSAGES and LANG). Safe to call again when the settings change; strings
// returned earlier stay valid.
void i18n_init(void);
const char *i18n_language(void); // "en", "ru", "zh_CN", ...
const char *i18n_system_language(void); // what "auto" picks

const char *tr(const char *s);                        // the translation of s, else s
const char *tr_c(const char *context, const char *s); // where one English word has two meanings
const char *tr_n(const char *one, const char *other, long long n); // plural: "%lld items"

#define _(s) tr(s)
#define N_(s) s // marks a string for scripts/i18n.py, translated where it is shown

typedef struct {
    char code[16], name[64]; // "ru", "Русский"
} Language;

// English and the catalogs found; returns how many.
int i18n_languages(Language *out, int max);

#endif
