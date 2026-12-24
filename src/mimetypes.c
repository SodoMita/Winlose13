// Winlose13's own file type list and Open with defaults.
// Detection is purely by extension from the table below: the system's
// shared-mime-info globs2 and mimeapps.list are never read. Installed .desktop
// entries contribute the list of programs that declare a matching MimeType=.
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "mimetypes.h"
#include "recent.h"
#include "util.h"

typedef struct {
    const char *ext;  // lowercase with the leading dot, longest match wins
    const char *mime;
    const char *kind; // built-in icon kind
} MimeEntry;

#define TXT "file-text"
#define CODE "file-code"
#define IMG "file-image"
#define AUD "file-audio"
#define VID "file-video"
#define ARC "file-archive"
#define DOC "file-doc"
#define BIN "file"

static const MimeEntry mimes[] = {
    // compound archive extensions first in matching logic; order here is by ext
    { ".7z", "application/x-7z-compressed", ARC },
    { ".aac", "audio/aac", AUD },
    { ".aif", "audio/x-aiff", AUD },
    { ".aiff", "audio/x-aiff", AUD },
    { ".apk", "application/vnd.android.package-archive", ARC },
    { ".apng", "image/apng", IMG },
    { ".appimage", "application/x-appimage", BIN },
    { ".asc", "application/pgp-signature", TXT },
    { ".avif", "image/avif", IMG },
    { ".avi", "video/x-msvideo", VID },
    { ".bak", "application/octet-stream", BIN },
    { ".bash", "application/x-shellscript", CODE },
    { ".bmp", "image/bmp", IMG },
    { ".bz2", "application/x-bzip2", ARC },
    { ".c", "text/x-c", CODE },
    { ".cc", "text/x-c++", CODE },
    { ".cfg", "text/plain", TXT },
    { ".cjs", "text/javascript", CODE },
    { ".cmake", "text/x-cmake", CODE },
    { ".conf", "text/plain", TXT },
    { ".cpio", "application/x-cpio", ARC },
    { ".cpp", "text/x-c++", CODE },
    { ".cr2", "image/x-raw", IMG },
    { ".crdownload", "application/octet-stream", BIN },
    { ".crt", "application/x-x509-ca-cert", TXT },
    { ".cs", "text/x-csharp", CODE },
    { ".css", "text/css", CODE },
    { ".csv", "text/csv", TXT },
    { ".cxx", "text/x-c++", CODE },
    { ".db", "application/vnd.sqlite3", BIN },
    { ".deb", "application/vnd.debian.binary-package", ARC },
    { ".desktop", "application/x-desktop", TXT },
    { ".diff", "text/x-diff", TXT },
    { ".djvu", "image/vnd.djvu", DOC },
    { ".dmg", "application/x-apple-diskimage", ARC },
    { ".doc", "application/msword", DOC },
    { ".docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document", DOC },
    { ".eot", "application/vnd.ms-fontobject", DOC },
    { ".epub", "application/epub+zip", DOC },
    { ".exe", "application/x-msdownload", BIN },
    { ".exr", "image/x-exr", IMG },
    { ".flac", "audio/flac", AUD },
    { ".flv", "video/x-flv", VID },
    { ".gif", "image/gif", IMG },
    { ".go", "text/x-go", CODE },
    { ".gpg", "application/pgp-encrypted", BIN },
    { ".gz", "application/gzip", ARC },
    { ".h", "text/x-c", CODE },
    { ".hdr", "image/x-hdr", IMG },
    { ".heic", "image/heif", IMG },
    { ".heif", "image/heif", IMG },
    { ".htm", "text/html", CODE },
    { ".html", "text/html", CODE },
    { ".hxx", "text/x-c++", CODE },
    { ".ico", "image/x-icon", IMG },
    { ".ics", "text/calendar", TXT },
    { ".ini", "text/plain", TXT },
    { ".iso", "application/x-iso9660-image", ARC },
    { ".jar", "application/java-archive", ARC },
    { ".java", "text/x-java", CODE },
    { ".jpeg", "image/jpeg", IMG },
    { ".jpg", "image/jpeg", IMG },
    { ".jpe", "image/jpeg", IMG },
    { ".jxl", "image/jxl", IMG },
    { ".json", "application/json", CODE },
    { ".jsonc", "application/json", CODE },
    { ".key", "application/pkcs8", TXT },
    { ".log", "text/plain", TXT },
    { ".lua", "text/x-lua", CODE },
    { ".lz4", "application/x-lz4", ARC },
    { ".lzma", "application/x-lzma", ARC },
    { ".m2ts", "video/mp2t", VID },
    { ".m4a", "audio/mp4", AUD },
    { ".m4v", "video/mp4", VID },
    { ".markdown", "text/markdown", TXT },
    { ".md", "text/markdown", TXT },
    { ".mid", "audio/midi", AUD },
    { ".midi", "audio/midi", AUD },
    { ".mkv", "video/x-matroska", VID },
    { ".mjs", "text/javascript", CODE },
    { ".mobi", "application/x-mobipocket-ebook", DOC },
    { ".mov", "video/quicktime", VID },
    { ".mp3", "audio/mpeg", AUD },
    { ".mp4", "video/mp4", VID },
    { ".mpeg", "video/mpeg", VID },
    { ".mpg", "video/mpeg", VID },
    { ".msi", "application/x-msdownload", BIN },
    { ".nef", "image/x-raw", IMG },
    { ".nfo", "text/plain", TXT },
    { ".odp", "application/vnd.oasis.opendocument.presentation", DOC },
    { ".ods", "application/vnd.oasis.opendocument.spreadsheet", DOC },
    { ".odt", "application/vnd.oasis.opendocument.text", DOC },
    { ".ogg", "audio/ogg", AUD },
    { ".ogv", "video/ogg", VID },
    { ".opus", "audio/opus", AUD },
    { ".otf", "font/otf", DOC },
    { ".part", "application/octet-stream", BIN },
    { ".patch", "text/x-diff", TXT },
    { ".pem", "application/x-x509-ca-cert", TXT },
    { ".php", "application/x-php", CODE },
    { ".pl", "text/x-perl", CODE },
    { ".pm", "text/x-perl", CODE },
    { ".png", "image/png", IMG },
    { ".ppt", "application/vnd.ms-powerpoint", DOC },
    { ".pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation", DOC },
    { ".psd", "image/vnd.adobe.photoshop", IMG },
    { ".py", "text/x-python", CODE },
    { ".pyw", "text/x-python", CODE },
    { ".qoi", "image/qoi", IMG },
    { ".rar", "application/vnd.rar", ARC },
    { ".rb", "text/x-ruby", CODE },
    { ".rst", "text/plain", TXT },
    { ".rtf", "application/rtf", DOC },
    { ".rpm", "application/x-rpm", ARC },
    { ".rs", "text/x-rust", CODE },
    { ".sass", "text/x-scss", CODE },
    { ".scss", "text/x-scss", CODE },
    { ".sh", "application/x-shellscript", CODE },
    { ".sig", "application/pgp-signature", TXT },
    { ".so", "application/x-sharedlib", BIN },
    { ".sql", "application/sql", CODE },
    { ".sqlite", "application/vnd.sqlite3", BIN },
    { ".sqlite3", "application/vnd.sqlite3", BIN },
    { ".svg", "image/svg+xml", IMG },
    { ".swp", "application/octet-stream", BIN },
    { ".tar", "application/x-tar", ARC },
    { ".tar.bz2", "application/x-bzip-compressed-tar", ARC },
    { ".tar.gz", "application/x-compressed-tar", ARC },
    { ".tar.xz", "application/x-xz-compressed-tar", ARC },
    { ".tar.zst", "application/x-zstd-compressed-tar", ARC },
    { ".tbz", "application/x-bzip-compressed-tar", ARC },
    { ".tbz2", "application/x-bzip-compressed-tar", ARC },
    { ".tex", "text/x-tex", TXT },
    { ".text", "text/plain", TXT },
    { ".tgz", "application/x-compressed-tar", ARC },
    { ".tif", "image/tiff", IMG },
    { ".tiff", "image/tiff", IMG },
    { ".tmp", "application/octet-stream", BIN },
    { ".toml", "application/toml", CODE },
    { ".torrent", "application/x-bittorrent", BIN },
    { ".ts", "video/mp2t", VID }, // .ts is also TypeScript; video wins here
    { ".tsv", "text/tab-separated-values", TXT },
    { ".ttf", "font/ttf", DOC },
    { ".txz", "application/x-xz-compressed-tar", ARC },
    { ".tzst", "application/x-zstd-compressed-tar", ARC },
    { ".vcf", "text/vcard", TXT },
    { ".wav", "audio/x-wav", AUD },
    { ".weba", "audio/webm", AUD },
    { ".webm", "video/webm", VID },
    { ".webp", "image/webp", IMG },
    { ".wmv", "video/x-ms-wmv", VID },
    { ".woff", "font/woff", DOC },
    { ".woff2", "font/woff2", DOC },
    { ".wma", "audio/x-ms-wma", AUD },
    { ".xcf", "image/x-xcf", IMG },
    { ".xhtml", "text/html", CODE },
    { ".xls", "application/vnd.ms-excel", DOC },
    { ".xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", DOC },
    { ".xml", "application/xml", CODE },
    { ".xz", "application/x-xz", ARC },
    { ".yaml", "application/yaml", CODE },
    { ".yml", "application/yaml", CODE },
    { ".z", "application/x-compress", ARC },
    { ".zip", "application/zip", ARC },
    { ".zst", "application/zstd", ARC },
    { ".3gp", "video/3gpp", VID },
    { NULL, NULL, NULL },
};

#define LENGTH(a) (sizeof(a) / sizeof(*(a)) - 1)

static const MimeEntry *find_ext(const char *ext)
{
    for (size_t i = 0; i < LENGTH(mimes); i++)
        if (!strcmp(mimes[i].ext, ext)) return &mimes[i];
    return NULL;
}

static const char *lookup(const char *name, const char **ext_out, const char **kind_out)
{
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    char lower[256];
    str_copy(lower, sizeof lower, base);
    for (char *c = lower; *c; c++) *c = (char)tolower((unsigned char)*c);
    for (char *dot = strchr(lower, '.'); dot; dot = strchr(dot + 1, '.')) {
        if (dot == lower || strlen(dot) > 20) continue;
        const MimeEntry *m = find_ext(dot);
        if (m) {
            static char ext[32];
            str_copy(ext, sizeof ext, dot);
            if (ext_out) *ext_out = ext;
            if (kind_out) *kind_out = m->kind;
            return m->mime;
        }
    }
    if (ext_out) *ext_out = "";
    if (kind_out) *kind_out = BIN;
    return "application/octet-stream";
}

const char *mime_of_name(const char *name) { return lookup(name, NULL, NULL); }
const char *mime_kind(const char *name) { const char *k; lookup(name, NULL, &k); return k; }
const char *mime_extension(const char *name) { const char *e; lookup(name, &e, NULL); return e; }

// The generic icon a theme uses for a MIME type, derived from our own list.
const char *mime_generic_icon(const char *mime)
{
    if (!strcmp(mime, "application/pdf")) return "application-pdf";
    if (!strncmp(mime, "image/", 6)) return "image-x-generic";
    if (!strncmp(mime, "audio/", 6)) return "audio-x-generic";
    if (!strncmp(mime, "video/", 6)) return "video-x-generic";
    if (!strncmp(mime, "text/", 5)) return "text-x-generic";
    if (!strncmp(mime, "font/", 5) || !strncmp(mime, "application/x-font", 18)) return "font-x-generic";
    if (strstr(mime, "spreadsheet") || strstr(mime, "ms-excel")) return "x-office-spreadsheet";
    if (strstr(mime, "presentation") || strstr(mime, "ms-powerpoint")) return "x-office-presentation";
    if (strstr(mime, "wordprocessing") || !strcmp(mime, "application/msword") || !strcmp(mime, "application/rtf"))
        return "x-office-document";
    if (strstr(mime, "zip") || strstr(mime, "tar") || strstr(mime, "compress") || strstr(mime, "bzip") ||
        strstr(mime, "archive") || strstr(mime, "rar") || strstr(mime, "-7z-") || strstr(mime, "zstd") ||
        strstr(mime, "cpio") || strstr(mime, "iso9660") || strstr(mime, "debian.binary") || strstr(mime, "x-rpm"))
        return "package-x-generic";
    if (strstr(mime, "executable") || strstr(mime, "x-appimage") || strstr(mime, "msdownload"))
        return "application-x-executable";
    static char buf[96];
    snprintf(buf, sizeof buf, "%.*s-x-generic", (int)strcspn(mime, "/"), mime);
    return buf;
}

/* ---------------------------------------------------------------- saved defaults */

typedef struct {
    char key[64], id[512];
} Assoc;

static Assoc *assocs;
static int nassocs, assoc_cap;

static void assoc_path(char *out, size_t n)
{
    snprintf(out, n, "%s/winlose13/open-with.conf", xdg_config_home());
}

void mime_reload(void)
{
    nassocs = 0;
    char path[700], line[700];
    assoc_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '#' || line[0] == ';') continue;
        char *eq = strchr(line, '=');
        if (!eq || eq == line) continue;
        *eq = 0;
        size_t kl = strlen(line);
        while (kl && (line[kl - 1] == ' ' || line[kl - 1] == '\t')) line[--kl] = 0;
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t') v++;
        if (!kl || !*v) continue;
        if (nassocs == assoc_cap) {
            assoc_cap = assoc_cap ? assoc_cap * 2 : 32;
            assocs = realloc(assocs, sizeof *assocs * assoc_cap);
        }
        str_copy(assocs[nassocs].key, sizeof assocs[0].key, line);
        str_copy(assocs[nassocs].id, sizeof assocs[0].id, v);
        nassocs++;
    }
    fclose(f);
}

static const char *assoc_get(const char *key)
{
    for (int i = 0; i < nassocs; i++)
        if (!strcmp(assocs[i].key, key)) return assocs[i].id;
    return NULL;
}

static const char *saved_default(const char *name)
{
    if (!nassocs) mime_reload();
    const char *ext = mime_extension(name), *mime = mime_of_name(name);
    const char *id = *ext ? assoc_get(ext) : NULL;
    return id ? id : assoc_get(mime);
}

const char *mime_default_id(const char *name)
{
    const char *saved = saved_default(name);
    if (saved) return saved;
    static char id[600];
    App a;
    if (mime_apps_for(name, &a, 1) == 1) {
        str_copy(id, sizeof id, a.id);
        return id;
    }
    return NULL;
}

void mime_set_default(const char *name, const char *id)
{
    mime_reload();
    const char *ext = mime_extension(name), *mime = mime_of_name(name);
    const char *key = *ext ? ext : mime; // extensionless files are keyed by MIME type
    // Keep any association for other extensions and MIME types.
    for (int i = nassocs - 1; i >= 0; i--)
        if (!strcmp(assocs[i].key, ext) || !strcmp(assocs[i].key, mime)) {
            memmove(assocs + i, assocs + i + 1, sizeof *assocs * (nassocs - i - 1));
            nassocs--;
        }
    if (id && *id) {
        if (nassocs == assoc_cap) {
            assoc_cap = assoc_cap ? assoc_cap * 2 : 32;
            assocs = realloc(assocs, sizeof *assocs * assoc_cap);
        }
        str_copy(assocs[nassocs].key, sizeof assocs[0].key, key);
        str_copy(assocs[nassocs].id, sizeof assocs[0].id, id);
        nassocs++;
    }
    char dir[600], path[700], target[2048];
    snprintf(dir, sizeof dir, "%s/winlose13", xdg_config_home());
    mkdir_p(dir);
    assoc_path(path, sizeof path);
    FILE *f = file_replace_begin(path, target, sizeof target);
    if (f) {
        fprintf(f, "# Winlose13 file associations: <extension>=<desktop id or cmd:command>\n");
        for (int i = 0; i < nassocs; i++) fprintf(f, "%s=%s\n", assocs[i].key, assocs[i].id);
        file_replace_end(f, target);
    }
    mime_reload();
}

/* ---------------------------------------------------------------- applications */

static void ensure_apps(void)
{
    if (!apps_count()) apps_scan();
}

static App make_builtin(const char *id)
{
    ensure_apps();
    const App *real = apps_find(id);
    if (real) return *real;
    App a = { 0 };
    str_copy(a.id, sizeof a.id, id);
    if (!strcmp(id, "winlose-notepad")) {
        str_copy(a.name, sizeof a.name, "Notepad");
        str_copy(a.exec, sizeof a.exec, "winlose-app notepad %f");
        str_copy(a.icon, sizeof a.icon, "winlose-notepad");
    } else if (!strcmp(id, "winlose-photos")) {
        str_copy(a.name, sizeof a.name, "Photos");
        str_copy(a.exec, sizeof a.exec, "winlose-app photos %f");
        str_copy(a.icon, sizeof a.icon, "winlose-photos");
    } else if (!strcmp(id, "winlose-files")) {
        str_copy(a.name, sizeof a.name, "Files");
        str_copy(a.exec, sizeof a.exec, "winlose-app files %f");
        str_copy(a.icon, sizeof a.icon, "winlose-files");
    }
    return a;
}

bool mime_app_by_id(const char *id, App *out)
{
    if (!id || !*id) return false;
    ensure_apps();
    if (!strncmp(id, "cmd:", 4)) {
        const char *p = id + 4;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) return false;
        App a = { 0 };
        str_copy(a.id, sizeof a.id, id);
        str_copy(a.exec, sizeof a.exec, id + 4);
        const char *end = p + strcspn(p, " \t%");
        snprintf(a.name, sizeof a.name, "%.*s", (int)(end - p), p);
        str_copy(a.icon, sizeof a.icon, a.name);
        *out = a;
        return true;
    }
    const App *found = apps_find(id);
    if (!found && strchr(id, '.')) found = apps_match(id);
    if (found) {
        *out = *found;
        return true;
    }
    if (!strcmp(id, "winlose-notepad") || !strcmp(id, "winlose-photos") || !strcmp(id, "winlose-files")) {
        *out = make_builtin(id);
        return true;
    }
    return false;
}

const char *mime_default_name(const char *name)
{
    static char buf[128];
    const char *id = mime_default_id(name);
    App a;
    if (id && mime_app_by_id(id, &a)) {
        str_copy(buf, sizeof buf, a.name);
        return buf;
    }
    return "";
}

// Semicolon-separated MimeType= list from a .desktop file, including type/*.
static bool mime_declared(const char *list, const char *mime)
{
    if (!list || !*list || !mime) return false;
    const char *slash = strchr(mime, '/');
    size_t ml = strlen(mime), pl = slash ? (size_t)(slash - mime) : 0;
    while (*list) {
        const char *e = strchrnul(list, ';');
        size_t l = (size_t)(e - list);
        if (l == ml && !strncasecmp(list, mime, l)) return true;
        if (slash && l == pl + 2 && !strncasecmp(list, mime, pl) && list[pl] == '/' && list[pl + 1] == '*')
            return true;
        list = *e ? e + 1 : e;
    }
    return false;
}

static bool photos_format(const char *ext)
{
    return !strcmp(ext, ".png") || !strcmp(ext, ".jpg") || !strcmp(ext, ".jpeg") || !strcmp(ext, ".gif") ||
           !strcmp(ext, ".webp") || !strcmp(ext, ".qoi");
}

static char (*custom_apps)[512];
static int ncustom_apps;

void mime_add_custom_app(const char *cmd)
{
    if (!cmd || !*cmd || strlen(cmd) >= 120) return; // App.id holds 127 bytes
    for (int i = 0; i < ncustom_apps; i++)
        if (!strcmp(custom_apps[i], cmd)) return;
    if (ncustom_apps == 16) return;
    if (!custom_apps) custom_apps = calloc(16, sizeof *custom_apps);
    str_copy(custom_apps[ncustom_apps++], sizeof custom_apps[0], cmd);
}

static void add_app(App *list, int *n, int max, App a)
{
    if (!a.exec[0] || a.nodisplay) return;
    for (int i = 0; i < *n; i++) {
        if (!strcasecmp(list[i].id, a.id)) {
            // A real .desktop entry beats a synthesized built-in one.
            if (!list[i].path[0] && a.path[0]) list[i] = a;
            return;
        }
    }
    if (*n < max) list[(*n)++] = a;
}

static int by_weight(const void *x, const void *y)
{
    const App *a = x, *b = y;
    double wa = apps_weight(a->id), wb = apps_weight(b->id);
    if (wa != wb) return wa > wb ? -1 : 1;
    return strcasecmp(a->name, b->name);
}

int mime_apps_for(const char *name, App *out, int max)
{
    if (max <= 0) return 0;
    ensure_apps();
    if (!nassocs) mime_reload();
    const char *mime = mime_of_name(name), *ext = mime_extension(name), *kind = mime_kind(name);
    App list[80];
    int n = 0;

    const char *def = saved_default(name);
    if (def) {
        App a;
        if (mime_app_by_id(def, &a)) add_app(list, &n, 80, a);
    }
    if (photos_format(ext)) add_app(list, &n, 80, make_builtin("winlose-photos"));
    if (!strcmp(kind, TXT) || !strcmp(kind, CODE) || !strcmp(mime, "application/octet-stream"))
        add_app(list, &n, 80, make_builtin("winlose-notepad"));
    for (int i = 0; i < ncustom_apps; i++) {
        char id[600];
        snprintf(id, sizeof id, "cmd:%s", custom_apps[i]);
        App a;
        if (mime_app_by_id(id, &a)) add_app(list, &n, 80, a);
    }
    int from = n; // built-ins keep their order; installed apps follow by usage
    for (int i = 0; i < apps_count() && n < 80; i++) {
        const App *a = apps_get(i);
        if (mime_declared(a->mimetypes, mime)) add_app(list, &n, 80, *a);
    }
    if (n - from > 1) qsort(list + from, n - from, sizeof *list, by_weight);
    int copy = n < max ? n : max;
    memcpy(out, list, sizeof *list * copy);
    return copy;
}

void mime_open(const char *path, const char *id)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *mime = mime_of_name(base);
    // Unknown type with no user choice: xdg-open is a last resort, not the
    // source of the type or of known associations.
    if (!id && !strcmp(mime, "application/octet-stream") && !saved_default(base) && have_cmd("xdg-open")) {
        char q[2100], cmd[2200];
        shell_quote(q, sizeof q, path);
        recent_opened("", path);
        snprintf(cmd, sizeof cmd, "exec xdg-open %s", q);
        spawn(cmd);
        return;
    }
    App a;
    if ((id && mime_app_by_id(id, &a)) || (!id && mime_apps_for(base, &a, 1) == 1)) {
        apps_open(&a, path);
        return;
    }
    char q[2100], cmd[2200];
    shell_quote(q, sizeof q, path);
    if (have_cmd("xdg-open")) {
        recent_opened("", path); // the other app does not tell us
        snprintf(cmd, sizeof cmd, "exec xdg-open %s", q);
    } else
        snprintf(cmd, sizeof cmd, "exec winlose-app notepad %s", q);
    spawn(cmd);
}
