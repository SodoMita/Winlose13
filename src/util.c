#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "apps.h"
#include "recent.h"
#include "util.h"

double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

long long now_ms(void) { return (long long)(now_s() * 1000.0); }

void str_copy(char *dst, size_t n, const char *src)
{
    if (!n) return;
    size_t l = src ? strlen(src) : 0;
    if (l >= n) l = n - 1;
    // Never cut a UTF-8 sequence in half.
    if (src && src[l])
        while (l > 0 && ((unsigned char)src[l] & 0xC0) == 0x80) l--;
    if (l) memcpy(dst, src, l);
    dst[l] = 0;
}

static unsigned utf8_decode(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    unsigned c = *s++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) c &= 0x3F >> extra;
    while (extra-- && (*s & 0xC0) == 0x80) c = (c << 6) | (*s++ & 0x3F);
    *p = (const char *)s;
    return c;
}

static unsigned fold(unsigned c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c == 0x401 || c == 0x451) return 0x435; // Ё/ё -> е
    return c;
}

// Returns index (in code points) of needle in hay, or -1.
static int ifind(const char *hay, const char *needle)
{
    int idx = 0;
    const char *h = hay;
    while (*h) {
        const char *a = h, *b = needle;
        bool same = true;
        while (same && *b) same = *a && fold(utf8_decode(&a)) == fold(utf8_decode(&b));
        if (same) return idx;
        utf8_decode(&h);
        idx++;
    }
    return *needle ? -1 : 0;
}

bool str_icontains(const char *hay, const char *needle) { return ifind(hay, needle) >= 0; }

int str_match_score(const char *name, const char *query)
{
    int at = ifind(name, query);
    if (at < 0) return 0;
    if (at == 0) return 1000 - (int)strlen(name);
    const char *p = name;
    for (int i = 0; i < at - 1; i++) utf8_decode(&p);
    unsigned prev = utf8_decode(&p);
    if (prev == ' ' || prev == '-' || prev == '_') return 500 - (int)strlen(name);
    return 100 - at;
}

int utf8_prev(const char *s, int pos)
{
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

int utf8_next(const char *s, int pos)
{
    if (!s[pos]) return pos;
    pos++;
    while (((unsigned char)s[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

const char *home_dir(void)
{
    const char *h = getenv("HOME");
    if (h && *h) return h;
    struct passwd *pw = getpwuid(getuid());
    return pw ? pw->pw_dir : "/tmp";
}

const char *user_name(void)
{
    static char name[64];
    if (!name[0]) {
        struct passwd *pw = getpwuid(getuid());
        if (pw && pw->pw_gecos && pw->pw_gecos[0] && pw->pw_gecos[0] != ',') {
            str_copy(name, sizeof name, pw->pw_gecos);
            char *c = strchr(name, ',');
            if (c) *c = 0;
        } else {
            str_copy(name, sizeof name, pw ? pw->pw_name : "user");
            if (name[0] >= 'a' && name[0] <= 'z') name[0] -= 32;
        }
    }
    return name;
}

static const char *xdg_dir(char *cache, size_t n, const char *env, const char *fallback)
{
    if (!cache[0]) {
        const char *v = getenv(env);
        if (v && v[0] == '/') str_copy(cache, n, v);
        else snprintf(cache, n, "%s/%s", home_dir(), fallback);
    }
    return cache;
}

const char *xdg_data_home(void)
{
    static char d[512];
    return xdg_dir(d, sizeof d, "XDG_DATA_HOME", ".local/share");
}
const char *xdg_config_home(void)
{
    static char d[512];
    return xdg_dir(d, sizeof d, "XDG_CONFIG_HOME", ".config");
}
const char *xdg_cache_home(void)
{
    static char d[512];
    return xdg_dir(d, sizeof d, "XDG_CACHE_HOME", ".cache");
}

const char *xdg_state_home(void)
{
    static char d[512];
    return xdg_dir(d, sizeof d, "XDG_STATE_HOME", ".local/state");
}

const char *user_dir(const char *key)
{
    static struct { const char *key, *fallback; char path[512]; } dirs[] = {
        { "DESKTOP", "Desktop", "" }, { "DOCUMENTS", "Documents", "" }, { "DOWNLOAD", "Downloads", "" },
        { "PICTURES", "Pictures", "" }, { "MUSIC", "Music", "" }, { "VIDEOS", "Videos", "" },
    };
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        if (strcmp(dirs[i].key, key)) continue;
        if (dirs[i].path[0]) return dirs[i].path;
        // Honour localised folder names from ~/.config/user-dirs.dirs
        char file[600], line[700], want[64];
        snprintf(file, sizeof file, "%s/user-dirs.dirs", xdg_config_home());
        snprintf(want, sizeof want, "XDG_%s_DIR=\"", key);
        FILE *f = fopen(file, "r");
        while (f && fgets(line, sizeof line, f)) {
            if (strncmp(line, want, strlen(want))) continue;
            char *v = line + strlen(want), *q = strchr(v, '"');
            if (q) *q = 0;
            if (!strncmp(v, "$HOME", 5)) snprintf(dirs[i].path, sizeof dirs[i].path, "%s%s", home_dir(), v + 5);
            else str_copy(dirs[i].path, sizeof dirs[i].path, v);
        }
        if (f) fclose(f);
        if (!dirs[i].path[0]) snprintf(dirs[i].path, sizeof dirs[i].path, "%s/%s", home_dir(), dirs[i].fallback);
        return dirs[i].path;
    }
    return home_dir();
}

const char *exe_dir(void)
{
    static char dir[512];
    if (!dir[0]) {
        ssize_t n = readlink("/proc/self/exe", dir, sizeof dir - 1);
        if (n <= 0) return ".";
        dir[n] = 0;
        char *slash = strrchr(dir, '/');
        if (slash) *slash = 0;
    }
    return dir;
}

const char *asset_dir(void)
{
    static char path[700];
    if (path[0]) return path;
    const char *env = getenv("WINLOSE_ASSETS");
    if (env && dir_exists(env)) {
        str_copy(path, sizeof path, env);
        return path;
    }
    const char *tries[] = { "%s/../assets", "%s/../share/winlose13/assets", "%s/../../assets" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, tries[i], exe_dir());
        if (dir_exists(path)) return path;
    }
    str_copy(path, sizeof path, "assets");
    return path;
}

static bool in_dir_list(const char *list, const char *dir)
{
    size_t l = strlen(dir);
    while (*list) {
        const char *e = strchrnul(list, ':');
        size_t n = (size_t)(e - list);
        while (n > 1 && list[n - 1] == '/') n--;
        if (n == l && !strncmp(list, dir, l)) return true;
        list = *e ? e + 1 : e;
    }
    return false;
}

// Puts `dir`, if it exists, in front of the list in `name`, unless it is there.
static void env_prepend(const char *name, const char *fallback, const char *dir)
{
    char real[PATH_MAX];
    if (!dir_exists(dir) || !realpath(dir, real)) return;
    const char *list = getenv(name);
    if (!list || !*list) list = fallback;
    if (in_dir_list(list, real)) return;
    char *v = NULL;
    if (asprintf(&v, "%s%s%s", real, *list ? ":" : "", list) < 0) return;
    setenv(name, v, 1);
    free(v);
}

// Lets apps launch without a system-wide install, however this program was
// started: our own programs, scripts and .desktop entries are found next to it
// (in the source tree or under an install prefix), and so are apps installed
// for this user only.
void env_setup(void)
{
    const char *bin = exe_dir(), *data = "/usr/local/share:/usr/share", *paths = "/usr/local/bin:/usr/bin:/bin";
    char p[1200], session[700], share[700];
    snprintf(p, sizeof p, "%s/.local/bin", home_dir());
    env_prepend("PATH", paths, p);
    env_prepend("XDG_DATA_DIRS", data, "/var/lib/flatpak/exports/share");
    snprintf(p, sizeof p, "%s/flatpak/exports/share", xdg_data_home());
    env_prepend("XDG_DATA_DIRS", data, p);

    snprintf(session, sizeof session, "%s/../../session", bin);
    snprintf(p, sizeof p, "%s/applications/winlose-files.desktop", session);
    if (file_exists(p)) { // the source tree: build/bin
        snprintf(p, sizeof p, "%s/bin", session);
        env_prepend("PATH", paths, p);
        env_prepend("PATH", paths, session);
        env_prepend("XDG_DATA_DIRS", data, session);
    } else { // an install prefix, which may be somewhere like ~/.local
        snprintf(share, sizeof share, "%s/../share", bin);
        snprintf(p, sizeof p, "%s/applications/winlose-files.desktop", share);
        if (file_exists(p)) env_prepend("XDG_DATA_DIRS", data, share);
    }
    env_prepend("PATH", paths, bin);
}

void mkdir_p(const char *path)
{
    char tmp[1024];
    str_copy(tmp, sizeof tmp, path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    mkdir(tmp, 0755);
}

FILE *file_replace_begin(const char *path, char *target, size_t n)
{
    // Write through a symlink, such as one into a dotfiles repository.
    char *real = realpath(path, NULL);
    str_copy(target, n, real ? real : path);
    free(real);
    char tmp[2100];
    snprintf(tmp, sizeof tmp, "%s.%ld.tmp", target, (long)getpid());
    return fopen(tmp, "w");
}

bool file_replace_end(FILE *f, const char *target)
{
    char tmp[2100];
    snprintf(tmp, sizeof tmp, "%s.%ld.tmp", target, (long)getpid());
    bool ok = !ferror(f) && !fflush(f) && !fsync(fileno(f));
    ok = !fclose(f) && ok;
    if (ok && !rename(tmp, target)) return true;
    unlink(tmp);
    return false;
}

bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool dir_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

void spawn(const char *cmd)
{
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (fork() == 0) {
            if (chdir(home_dir()) != 0) { /* keep cwd */ }
            signal(SIGPIPE, SIG_DFL); // we may ignore it; programs expect the default
            int null = open("/dev/null", O_RDONLY);
            if (null >= 0) dup2(null, 0);
            for (int fd = 3; fd < 256; fd++) close(fd);
            execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

bool have_cmd(const char *name)
{
    if (strchr(name, '/')) return access(name, X_OK) == 0;
    const char *path = getenv("PATH");
    while (path && *path) {
        const char *colon = strchrnul(path, ':');
        char full[1024];
        snprintf(full, sizeof full, "%.*s/%s", (int)(colon - path), path, name);
        if (access(full, X_OK) == 0) return true;
        path = *colon ? colon + 1 : colon;
    }
    return false;
}

bool run_capture(const char *cmd, char *out, size_t n)
{
    if (n) out[0] = 0;
    FILE *f = popen(cmd, "r");
    if (!f) return false;
    size_t len = fread(out, 1, n - 1, f);
    out[len] = 0;
    while (len && (out[len - 1] == '\n' || out[len - 1] == ' ')) out[--len] = 0;
    int st = pclose(f);
    return st == 0 && len > 0;
}

void shell_quote(char *dst, size_t n, const char *s)
{
    size_t j = 0;
    if (j + 1 < n) dst[j++] = '\'';
    for (; *s && j + 6 < n; s++) {
        if (*s == '\'') {
            memcpy(dst + j, "'\\''", 4);
            j += 4;
        } else
            dst[j++] = *s;
    }
    if (j + 1 < n) dst[j++] = '\'';
    dst[j] = 0;
}

int remove_recursive(const char *path)
{
    struct stat st;
    if (lstat(path, &st)) return -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) return -1;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char child[2048];
            snprintf(child, sizeof child, "%s/%s", path, e->d_name);
            remove_recursive(child);
        }
        closedir(d);
        return rmdir(path);
    }
    return unlink(path);
}

bool move_to_trash(const char *path)
{
    char files[600], info[600];
    snprintf(files, sizeof files, "%s/Trash/files", xdg_data_home());
    snprintf(info, sizeof info, "%s/Trash/info", xdg_data_home());
    mkdir_p(files);
    mkdir_p(info);
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    char dest[1400], meta[1400], name[300];
    str_copy(name, sizeof name, base);
    for (int i = 2;; i++) {
        snprintf(dest, sizeof dest, "%s/%s", files, name);
        snprintf(meta, sizeof meta, "%s/%s.trashinfo", info, name);
        if (access(dest, F_OK) && access(meta, F_OK)) break;
        snprintf(name, sizeof name, "%.200s.%d", base, i);
    }
    FILE *f = fopen(meta, "wx");
    if (!f) return false;
    fprintf(f, "[Trash Info]\nPath=");
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || strchr("/-_.~", *p))
            fputc(*p, f);
        else
            fprintf(f, "%%%02X", *p);
    }
    time_t t = time(NULL);
    char date[32];
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", localtime(&t));
    fprintf(f, "\nDeletionDate=%s\n", date);
    fclose(f);
    if (rename(path, dest) == 0) return true;
    unlink(meta);
    if (errno == EXDEV && have_cmd("gio")) {
        char q[1400], cmd[1500];
        shell_quote(q, sizeof q, path);
        snprintf(cmd, sizeof cmd, "gio trash -- %s", q);
        return system(cmd) == 0;
    }
    return false;
}

void format_size(long long bytes, char *out, size_t n)
{
    const char *u[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024 && i < 4) {
        v /= 1024;
        i++;
    }
    if (i == 0) snprintf(out, n, "%lld B", bytes);
    else snprintf(out, n, v < 10 ? "%.1f %s" : "%.0f %s", v, u[i]);
}

void format_ago(long long t, char *out, size_t n)
{
    long long d = (long long)time(NULL) - t;
    if (d < 60) snprintf(out, n, "Just now");
    else if (d < 3600) snprintf(out, n, "%lld min ago", d / 60);
    else if (d < 86400) snprintf(out, n, "%lld h ago", d / 3600);
    else if (d < 86400 * 2) snprintf(out, n, "Yesterday");
    else {
        time_t tt = (time_t)t;
        strftime(out, n, "%d %b", localtime(&tt));
    }
}

bool shell_socket_path(char *out, size_t n)
{
    const char *env = getenv("WINLOSE_SOCKET");
    if (env && *env) {
        str_copy(out, n, env);
        return true;
    }
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) return false;
    const char *wd = getenv("WAYLAND_DISPLAY");
    const char *dp = getenv("DISPLAY");
    const char *key = (wd && *wd) ? wd : (dp && *dp ? dp : "default");
    snprintf(out, n, "%s/winlose13-%s.sock", rt, key);
    return true;
}

bool shell_send(const char *line)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    char path[512];
    if (!shell_socket_path(path, sizeof path) || strlen(path) >= sizeof a.sun_path) return false;
    strcpy(a.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    bool ok = connect(fd, (struct sockaddr *)&a, sizeof a) == 0 &&
              write(fd, line, strlen(line)) == (ssize_t)strlen(line);
    close(fd);
    return ok;
}

static bool ext_in(const char *ext, const char *list)
{
    char pat[32];
    snprintf(pat, sizeof pat, " %s ", ext);
    for (char *c = pat; *c; c++)
        if (*c >= 'A' && *c <= 'Z') *c += 32;
    return strstr(list, pat) != NULL;
}

const char *file_icon_name(const char *name, bool is_dir)
{
    if (is_dir) return "folder";
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1] || strlen(dot) > 20) return "file";
    const char *e = dot + 1;
    if (ext_in(e, " txt md log ini conf cfg csv ")) return "file-text";
    if (ext_in(e, " c h cpp hpp py js ts json rs go sh toml yaml yml xml html css lua java "))
        return "file-code";
    if (ext_in(e, " png jpg jpeg gif webp bmp svg qoi ")) return "file-image";
    if (ext_in(e, " mp3 wav ogg flac m4a opus aac ")) return "file-audio";
    if (ext_in(e, " mp4 mkv webm avi mov ")) return "file-video";
    if (ext_in(e, " zip tar gz xz bz2 7z rar zst deb rpm ")) return "file-archive";
    if (ext_in(e, " pdf doc docx odt rtf xls xlsx ods ppt pptx odp ")) return "file-doc";
    return "file";
}

// An executable .desktop file, as made by dragging a pin onto the desktop.
bool is_shortcut(const char *path)
{
    size_t l = strlen(path);
    return l > 8 && !strcmp(path + l - 8, ".desktop") && !access(path, X_OK) && !dir_exists(path);
}

// A program that is run by opening it, such as an AppImage or a portable app.
static bool is_binary(const char *path)
{
    if (!file_exists(path) || access(path, X_OK)) return false;
    char magic[4];
    FILE *f = fopen(path, "rb");
    bool elf = f && fread(magic, 1, 4, f) == 4 && !memcmp(magic, "\177ELF", 4);
    if (f) fclose(f);
    return elf;
}

// From its own folder, which portable apps tend to expect.
static void run_binary(const char *path)
{
    char dir[2100] = ".", qdir[2200], qname[2200], cmd[4500];
    const char *slash = strrchr(path, '/');
    if (slash) snprintf(dir, sizeof dir, "%.*s", slash == path ? 1 : (int)(slash - path), path);
    shell_quote(qdir, sizeof qdir, dir);
    shell_quote(qname, sizeof qname, slash ? slash + 1 : path);
    snprintf(cmd, sizeof cmd, "cd %s && exec ./%s", qdir, qname);
    spawn(cmd);
}

void open_path(const char *path)
{
    App app;
    if (is_shortcut(path) && apps_read(path, &app)) {
        apps_launch(&app);
        return;
    }
    char q[2100], cmd[2200];
    shell_quote(q, sizeof q, path);
    const char *kind = file_icon_name(path, dir_exists(path));
    // Only files of no known type: "photo.jpg" stays a picture whatever it holds.
    if (!strcmp(kind, "file") && is_binary(path)) {
        run_binary(path);
        return;
    }
    if (!strcmp(kind, "folder")) snprintf(cmd, sizeof cmd, "exec winlose-app files %s", q);
    else if (!strcmp(kind, "file-image") && !strstr(path, ".svg")) snprintf(cmd, sizeof cmd, "exec winlose-app photos %s", q);
    else if (!strcmp(kind, "file-text") || !strcmp(kind, "file-code") || !have_cmd("xdg-open"))
        snprintf(cmd, sizeof cmd, "exec winlose-app notepad %s", q);
    else {
        recent_opened("", path); // the other app does not tell us
        snprintf(cmd, sizeof cmd, "exec xdg-open %s", q);
    }
    spawn(cmd);
}

/* ---------------------------------------------------------------- math */

typedef struct {
    const char *p;
    bool ok;
} Parser;

static double p_expr(Parser *s);

static void p_space(Parser *s)
{
    while (*s->p == ' ') s->p++;
}

static bool p_eat(Parser *s, const char *tok)
{
    p_space(s);
    size_t n = strlen(tok);
    if (strncmp(s->p, tok, n)) return false;
    s->p += n;
    return true;
}

static double p_primary(Parser *s)
{
    p_space(s);
    if (p_eat(s, "-")) return -p_primary(s);
    if (p_eat(s, "+")) return p_primary(s);
    if (p_eat(s, "(")) {
        double v = p_expr(s);
        if (!p_eat(s, ")")) s->ok = false;
        return v;
    }
    char num[64];
    int n = 0;
    while (n < 62 && ((*s->p >= '0' && *s->p <= '9') || *s->p == '.' || *s->p == ',')) {
        num[n++] = *s->p == ',' ? '.' : *s->p;
        s->p++;
    }
    num[n] = 0;
    if (!n) {
        s->ok = false;
        return 0;
    }
    double v = atof(num);
    if (p_eat(s, "%")) v /= 100.0;
    return v;
}

static double p_power(Parser *s)
{
    double v = p_primary(s);
    if (p_eat(s, "^")) v = pow(v, p_power(s));
    return v;
}

static double p_term(Parser *s)
{
    double v = p_power(s);
    for (;;) {
        if (p_eat(s, "*") || p_eat(s, "×")) v *= p_power(s);
        else if (p_eat(s, "/") || p_eat(s, "÷")) v /= p_power(s);
        else return v;
    }
}

static double p_expr(Parser *s)
{
    double v = p_term(s);
    for (;;) {
        if (p_eat(s, "+")) v += p_term(s);
        else if (p_eat(s, "-") || p_eat(s, "−")) v -= p_term(s);
        else return v;
    }
}

bool eval_expr(const char *str, double *out)
{
    Parser s = { str, true };
    double v = p_expr(&s);
    p_space(&s);
    if (!s.ok || *s.p || !isfinite(v)) return false;
    *out = v;
    return true;
}

void format_number(double v, char *out, size_t n)
{
    if (fabs(v) >= 1e15 || (v != 0 && fabs(v) < 1e-9)) snprintf(out, n, "%.8g", v);
    else {
        snprintf(out, n, "%.10f", v);
        char *dot = strchr(out, '.');
        if (dot) {
            char *end = out + strlen(out) - 1;
            while (end > dot && *end == '0') *end-- = 0;
            if (end == dot) *end = 0;
        }
        if (!strcmp(out, "-0")) snprintf(out, n, "0");
    }
}

void read_key(const char *file, const char *key, char *out, size_t n)
{
    char line[512];
    FILE *fp = fopen(file, "r");
    if (!fp) return;
    size_t kl = strlen(key);
    while (fgets(line, sizeof line, fp))
        if (!strncmp(line, key, kl)) {
            char *v = line + kl;
            while (*v == ' ' || *v == '\t' || *v == ':' || *v == '=') v++;
            v[strcspn(v, "\r\n")] = 0;
            if (*v == '"') {
                v++;
                v[strcspn(v, "\"")] = 0;
            }
            str_copy(out, n, v);
            break;
        }
    fclose(fp);
}
