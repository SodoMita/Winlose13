#ifndef WINLOSE_UTIL_H
#define WINLOSE_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>

double now_s(void);
long long now_ms(void);
void str_copy(char *dst, size_t n, const char *src);
bool str_icontains(const char *hay, const char *needle);   // UTF-8, Latin + Cyrillic
int str_match_score(const char *name, const char *query);  // higher is better, 0 = none
int utf8_prev(const char *s, int pos);
int utf8_next(const char *s, int pos);

const char *home_dir(void);
const char *user_name(void);
const char *xdg_data_home(void);
const char *xdg_config_home(void);
const char *xdg_cache_home(void);
const char *xdg_state_home(void);
const char *user_dir(const char *key);   // "DESKTOP", "DOCUMENTS", "DOWNLOAD", "PICTURES", "MUSIC", "VIDEOS"
const char *asset_dir(void);
const char *exe_dir(void);
// Finds our own and the user's apps without a system-wide install. Call first.
void env_setup(void);
void mkdir_p(const char *path);
// Replacing a file so that a crash never leaves half of it: write to what
// begin returns, then end it. `target` holds the path to replace.
FILE *file_replace_begin(const char *path, char *target, size_t n);
bool file_replace_end(FILE *f, const char *target);
bool file_exists(const char *path);
bool dir_exists(const char *path);

// In nanoseconds, so a change in the same second as the last look is noticed.
static inline long long mtime_ns(const struct stat *st)
{
    return st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec;
}

void spawn(const char *cmd);             // detached, via /bin/sh -c
const char *file_icon_name(const char *name, bool is_dir);
bool is_shortcut(const char *path);      // an executable .desktop file
void open_path(const char *path);        // shortcuts, folders, images, text, or xdg-open
bool have_cmd(const char *name);
// The value after key on the first line of file that starts with it, unquoted.
void read_key(const char *file, const char *key, char *out, size_t n);
bool run_capture(const char *cmd, char *out, size_t n);

void shell_quote(char *dst, size_t n, const char *s);
bool move_to_trash(const char *path);
int remove_recursive(const char *path);
bool eval_expr(const char *s, double *out);   // + - * / ^ % ( ), × ÷
void format_number(double v, char *out, size_t n);
void format_size(long long bytes, char *out, size_t n);
void format_ago(long long t, char *out, size_t n);

// Send one command line to the running shell. Returns false if it isn't running.
bool shell_socket_path(char *out, size_t n);
bool shell_send(const char *line);

#endif
