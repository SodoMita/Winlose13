// The output volume of whichever sound system is in use: PulseAudio (or
// PipeWire through it), PipeWire on its own, the ALSA mixer of the card JACK2
// plays on (JACK has no volume control), else plain ALSA. Servers are found by
// their sockets, so asking never starts one.
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "audio.h"
#include "sys.h"
#include "util.h"
#include "config.h"
#include "i18n.h"

// C locale: translated words and decimal commas would not parse.
#define PACTL "LC_ALL=C pactl "
#define WPCTL "LC_ALL=C wpctl "
#define AMIXER "LC_ALL=C amixer "

static enum { A_NONE, A_PULSE, A_PIPEWIRE, A_ALSA } api;
static char mixer[96];   // ALSA: the mixer device, shell-quoted
static char control[96]; // ALSA: the playback control, "Master,0", shell-quoted
static bool has_switch;  // ALSA: the control can mute
static float unmuted;    // ALSA without a mute switch (muted is 0%): what to return to

AudioState audio_state;

/* ------------------------------------------------------------ which server */

static bool socket_in(const char *dir, const char *name)
{
    char path[PATH_MAX];
    if (!dir || !*dir) return false;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return access(path, F_OK) == 0;
}

static bool pulse_running(void)
{
    if (getenv("PULSE_SERVER")) return true;
    const char *dir = getenv("PULSE_RUNTIME_PATH");
    if (dir) return socket_in(dir, "native");
    return socket_in(getenv("XDG_RUNTIME_DIR"), "pulse/native") || socket_in("/var/run/pulse", "native");
}

static bool pipewire_running(void)
{
    const char *remote = getenv("PIPEWIRE_REMOTE"), *dir = getenv("PIPEWIRE_RUNTIME_DIR");
    if (!remote || !*remote) remote = "pipewire-0";
    if (remote[0] == '/') return access(remote, F_OK) == 0;
    return socket_in(dir && *dir ? dir : getenv("XDG_RUNTIME_DIR"), remote);
}

/* -------------------------------------------------------------------- JACK */

// "hw:PCH", "hw:1,0" or "plughw:CARD=PCH,DEV=0" as the card's mixer, "hw:PCH".
static void card_mixer(const char *device, char *out, size_t n)
{
    const char *c = strchr(device, ':');
    if (!c) {
        str_copy(out, n, "sysdefault");
        return;
    }
    c++;
    if (!strncmp(c, "CARD=", 5)) c += 5;
    snprintf(out, n, "hw:%.*s", (int)strcspn(c, ","), c);
}

// A driver option as "-d hw:0", "-dhw:0", "--device hw:0" or "--device=hw:0".
static const char *option(char **argv, int argc, int *i, char letter, const char *name)
{
    const char *a = argv[*i];
    size_t l = strlen(name);
    if (a[0] == '-' && a[1] == letter) return a[2] ? a + 2 : *i + 1 < argc ? argv[++*i] : NULL;
    if (!strncmp(a, "--", 2) && !strncmp(a + 2, name, l)) {
        if (a[2 + l] == '=') return a + 3 + l;
        if (!a[2 + l] && *i + 1 < argc) return argv[++*i];
    }
    return NULL;
}

// The mixer of the card in jackd's arguments ("" if it uses no ALSA card).
static void jackd_mixer(char **argv, int argc, char *out, size_t n)
{
    const char *driver = NULL, *device = "hw:0", *playback = NULL, *v;
    int i = 1;
    for (; i < argc && !driver; i++) driver = option(argv, argc, &i, 'd', "driver");
    out[0] = 0;
    if (!driver || strcmp(driver, "alsa")) return;
    for (; i < argc; i++) {
        if ((v = option(argv, argc, &i, 'd', "device"))) device = v;
        else if (argv[i][0] == '-' && argv[i][1] == 'P' && argv[i][2]) playback = argv[i] + 2;
        else if ((!strcmp(argv[i], "-P") || !strcmp(argv[i], "--playback")) && i + 1 < argc && argv[i + 1][0] != '-')
            playback = argv[++i]; // alone, -P means playback only
        else if (!strncmp(argv[i], "--playback=", 11)) playback = argv[i] + 11;
    }
    card_mixer(playback ? playback : device, out, n);
}

// <option name="key">value</option> between `from` and `end`.
static bool xml_option(const char *from, const char *end, const char *key, char *out, size_t n)
{
    char tag[64];
    snprintf(tag, sizeof tag, "<option name=\"%s\">", key);
    const char *p = from ? strstr(from, tag) : NULL;
    if (!p || (end && p > end)) return false;
    p += strlen(tag);
    snprintf(out, n, "%.*s", (int)strcspn(p, "<"), p);
    return true;
}

// jackdbus (as QjackCtl and Cadence use it) keeps its settings in conf.xml.
static void jackdbus_mixer(char *out, size_t n)
{
    static char xml[32768];
    char path[PATH_MAX], value[64] = "alsa";
    snprintf(path, sizeof path, "%s/jack/conf.xml", xdg_config_home());
    FILE *f = fopen(path, "r");
    size_t len = f ? fread(xml, 1, sizeof xml - 1, f) : 0;
    if (f) fclose(f);
    xml[len] = 0;
    const char *engine = strstr(xml, "<engine>");
    xml_option(engine, engine ? strstr(engine, "</engine>") : NULL, "driver", value, sizeof value);
    out[0] = 0;
    if (strcmp(value, "alsa")) return;
    const char *alsa = strstr(xml, "<driver name=\"alsa\">"), *end = alsa ? strstr(alsa, "</driver>") : NULL;
    if (!xml_option(alsa, end, "playback", value, sizeof value) || !strcmp(value, "none")) {
        if (!xml_option(alsa, end, "device", value, sizeof value)) str_copy(value, sizeof value, "hw:0");
    }
    card_mixer(value, out, n);
}

// A running server leaves a semaphore for its "system" client in /dev/shm.
static bool jack_server(void)
{
    DIR *d = opendir("/dev/shm");
    if (!d) return false;
    struct dirent *e;
    bool found = false;
    while (!found && (e = readdir(d))) {
        size_t l = strlen(e->d_name);
        struct stat st;
        char path[PATH_MAX];
        if (strncmp(e->d_name, "jack_sem.", 9) || l < 16 || strcmp(e->d_name + l - 7, "_system")) continue;
        snprintf(path, sizeof path, "/dev/shm/%s", e->d_name);
        found = !stat(path, &st) && st.st_uid == getuid();
    }
    closedir(d);
    return found;
}

// Whether JACK2 runs, and the mixer of its card ("" if it has none).
static bool jack_running(char *out, size_t n)
{
    out[0] = 0;
    if (!jack_server()) return false;
    DIR *d = opendir("/proc");
    if (!d) return false;
    struct dirent *e;
    bool found = false;
    while (!found && (e = readdir(d))) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char path[300], buf[4096];
        struct stat st;
        snprintf(path, sizeof path, "/proc/%s", e->d_name);
        if (stat(path, &st) || st.st_uid != getuid()) continue;
        snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
        FILE *f = fopen(path, "r");
        bool dbus = false, jackd = false;
        if (f && fgets(buf, sizeof buf, f)) jackd = !strcmp(buf, "jackd\n") || !strcmp(buf, "jackdmp\n"), dbus = !strcmp(buf, "jackdbus\n");
        if (f) fclose(f);
        if (!jackd && !dbus) continue;
        found = true;
        if (dbus) {
            jackdbus_mixer(out, n);
            continue;
        }
        snprintf(path, sizeof path, "/proc/%s/cmdline", e->d_name);
        f = fopen(path, "r");
        size_t len = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
        if (f) fclose(f);
        buf[len] = 0;
        char *argv[128];
        int argc = 0;
        for (size_t at = 0; at < len && argc < 128; at += strlen(buf + at) + 1) argv[argc++] = buf + at;
        jackd_mixer(argv, argc, out, n);
    }
    closedir(d);
    return found;
}

/* ----------------------------------------------------------------- reading */

static void found(float volume, bool muted, const char *name)
{
    sys.has_volume = true;
    sys.volume = volume < 0 ? 0 : volume > 1 ? 1 : volume;
    sys.muted = muted;
    str_copy(sys.audio, sizeof sys.audio, name);
}

static bool read_pulse(bool jack)
{
    static char out[4096];
    if (!have_cmd("pactl") || !run_capture(PACTL "get-sink-volume @DEFAULT_SINK@ 2>/dev/null", out, sizeof out))
        return false;
    char *s = strchr(out, '%');
    if (!s) return false;
    while (s > out && isdigit((unsigned char)s[-1])) s--;
    float v = atoi(s) / 100.0f;
    // With JACK holding the card, Pulse can be left with only a dummy output.
    if (jack && run_capture(PACTL "get-default-sink 2>/dev/null", out, sizeof out) && !strcmp(out, "auto_null"))
        return false;
    bool muted = run_capture(PACTL "get-sink-mute @DEFAULT_SINK@ 2>/dev/null", out, sizeof out) && strstr(out, "yes");
    bool pipewire = run_capture(PACTL "info 2>/dev/null", out, sizeof out) && strstr(out, "on PipeWire");
    found(v, muted, pipewire ? "PipeWire" : "PulseAudio");
    return true;
}

static bool read_pipewire(bool jack)
{
    static char out[4096];
    float v;
    if (!have_cmd("wpctl") || !run_capture(WPCTL "get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", out, sizeof out) ||
        sscanf(out, "Volume: %f", &v) != 1)
        return false;
    bool muted = strstr(out, "MUTED") != NULL;
    if (jack && run_capture(WPCTL "inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null", out, sizeof out) &&
        strstr(out, "\"auto_null\""))
        return false;
    found(v, muted, "PipeWire");
    return true;
}

// Reads the main playback control of the mixer `dev`: Master if there is one.
static bool read_alsa(const char *dev, const char *label)
{
    static const char *const best[] = { "Master", "PCM", "Speaker", "Headphone", "Headset", "Digital", "DAC", "Front", "Line Out" };
    static const int nbest = sizeof best / sizeof *best;
    static char out[65536];
    char q[96], cmd[200], name[64] = "", pick[80] = "";
    int index = 0, rank = INT_MAX;
    bool volume = false, mute = false;
    shell_quote(q, sizeof q, dev);
    snprintf(cmd, sizeof cmd, AMIXER "-M -D %s scontents 2>/dev/null", q);
    if (!run_capture(cmd, out, sizeof out)) return false;
    float level = 0, pick_level = 0;
    bool off = false, pick_off = false, pick_switch = false;
    char *save = NULL;
    for (char *line = strtok_r(out, "\n", &save);; line = strtok_r(NULL, "\n", &save)) {
        if (!line || !strncmp(line, "Simple mixer control '", 22)) {
            // The control that ends here.
            int r = 0;
            while (r < nbest && strcmp(name, best[r])) r++;
            if (volume && r < rank) {
                rank = r;
                pick_level = level;
                pick_off = off;
                pick_switch = mute;
                snprintf(pick, sizeof pick, "%s,%d", name, index);
            }
            if (!line) break;
            char *end = strrchr(line, '\'');
            snprintf(name, sizeof name, "%.*s", (int)(end - line - 22), line + 22);
            index = end[1] == ',' ? atoi(end + 2) : 0;
            volume = mute = off = false;
            level = -1;
        } else if (!strncmp(line, "  Capabilities:", 15)) {
            char *s2 = NULL;
            for (char *c = strtok_r(line + 15, " ", &s2); c; c = strtok_r(NULL, " ", &s2)) {
                volume |= !strcmp(c, "pvolume") || !strcmp(c, "volume");
                mute |= !strcmp(c, "pswitch") || !strcmp(c, "switch");
            }
        } else if (level < 0 && !strstr(line, "Capture")) { // the first channel's "[40%] [on]"
            char *pct = strstr(line, "%]"), *at = pct;
            if (!pct) continue;
            while (at > line && at[-1] != '[') at--;
            level = atoi(at) / 100.0f;
            off = strstr(line, "[off]") != NULL;
        }
    }
    if (!pick[0] || pick_level < 0) return false;
    str_copy(mixer, sizeof mixer, q);
    shell_quote(control, sizeof control, pick);
    has_switch = pick_switch;
    found(pick_level, has_switch ? pick_off : pick_level <= 0, label);
    return true;
}

static bool read_any_alsa(void)
{
    if (!have_cmd("amixer")) return false;
    // "default" follows the user's ALSA settings, but with a sound server
    // installed it can lead to the server and start it.
    if (!have_cmd("pulseaudio") && !have_cmd("pipewire") && read_alsa("default", "ALSA")) return true;
    if (read_alsa("sysdefault", "ALSA")) return true;
    for (int i = 0; i < 8; i++) { // say card 0 is HDMI, without a volume
        char path[64], dev[16];
        snprintf(path, sizeof path, "/dev/snd/controlC%d", i);
        snprintf(dev, sizeof dev, "hw:%d", i);
        if (!access(path, F_OK) && read_alsa(dev, "ALSA")) return true;
    }
    return false;
}

/* ------------------------------------------------------------- JSON/pactl */

static const char *js_skip(const char *p)
{
    while (p && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == ',')) p++;
    return p;
}

static const char *js_string(const char *p, char *out, size_t n)
{
    out[0] = 0;
    p = js_skip(p);
    if (!p || *p != '"') return p;
    p++;
    size_t i = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            char c = *p++;
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
            else if (c == 'r') c = '\r';
            if (i + 1 < n) out[i++] = c;
        } else {
            if (i + 1 < n) out[i++] = *p;
            p++;
        }
    }
    out[i] = 0;
    if (*p == '"') p++;
    return p;
}

static const char *js_value_end(const char *p)
{
    p = js_skip(p);
    if (!p || !*p) return p;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
        return *p == '"' ? p + 1 : p;
    }
    if (*p == '{' || *p == '[') {
        char open = *p, close = open == '{' ? '}' : ']';
        int depth = 0;
        while (*p) {
            if (*p == '"') { p = js_value_end(p); continue; }
            if (*p == open) depth++;
            else if (*p == close && --depth == 0) return p + 1;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) p++;
    return p;
}

// Find "key": in [obj, end) (object bounds). Returns pointer to value.
static const char *js_find(const char *obj, const char *end, const char *key)
{
    char needle[160];
    snprintf(needle, sizeof needle, "\"%s\"", key);
    size_t klen = strlen(needle);
    int depth = 0;
    for (const char *p = obj; p && p < end; p++) {
        if (*p == '"') {
            if (depth == 1 && !strncmp(p, needle, klen)) {
                const char *v = js_skip(p + klen);
                if (*v == ':') return js_skip(v + 1);
            }
            p = js_value_end(p) - 1;
            continue;
        }
        if (*p == '{' || *p == '[') depth++;
        else if (*p == '}' || *p == ']') depth--;
    }
    return NULL;
}

static bool js_get_string(const char *obj, const char *end, const char *key, char *out, size_t n)
{
    const char *v = js_find(obj, end, key);
    if (!v || *v != '"') { if (n) out[0] = 0; return false; }
    js_string(v, out, n);
    return true;
}

static bool js_get_bool(const char *obj, const char *end, const char *key, bool *out)
{
    const char *v = js_find(obj, end, key);
    if (!v) return false;
    if (!strncmp(v, "true", 4)) { *out = true; return true; }
    if (!strncmp(v, "false", 5)) { *out = false; return true; }
    return false;
}

static bool js_get_uint(const char *obj, const char *end, const char *key, uint32_t *out)
{
    const char *v = js_find(obj, end, key);
    if (!v || (!isdigit((unsigned char)*v) && *v != '-')) return false;
    *out = (uint32_t)strtoul(v, NULL, 10);
    return true;
}

static float js_get_volume(const char *obj, const char *end)
{
    // volume is an object: {"front-left":{"value_percent":"40%" , ...}, ...}
    const char *vol = js_find(obj, end, "volume");
    if (!vol || *vol != '{') return -1;
    const char *vend = js_value_end(vol);
    // find first value_percent
    const char *p = vol;
    while (p < vend) {
        const char *vp = strstr(p, "\"value_percent\"");
        if (!vp || vp >= vend) break;
        const char *colon = strchr(vp, ':');
        if (!colon || colon >= vend) break;
        char pct[32] = "";
        js_string(js_skip(colon + 1), pct, sizeof pct);
        if (pct[0]) {
            float v = (float)strtod(pct, NULL) / 100.0f;
            if (v < 0) v = 0;
            return v;
        }
        p = colon + 1;
    }
    // fallback: value / base or value / 65536
    uint32_t value = 0, base = 65536;
    const char *v = js_find(vol, vend, "value");
    if (v && isdigit((unsigned char)*v)) value = (uint32_t)strtoul(v, NULL, 10);
    const char *b = js_find(vol, vend, "base");
    if (b && isdigit((unsigned char)*b) && strtoul(b, NULL, 10) > 0) base = (uint32_t)strtoul(b, NULL, 10);
    if (value > 0) return (float)value / (float)base;
    return -1;
}

// iterate top-level array objects
static const char *js_next_object(const char *p, const char **end)
{
    p = js_skip(p);
    while (p && *p && *p != '{') {
        if (*p == '[' || *p == ',') { p++; p = js_skip(p); continue; }
        p++;
    }
    if (!p || *p != '{') { *end = p; return NULL; }
    *end = js_value_end(p);
    return p;
}

static void pactl_default(const char *cmd, char *out, size_t n)
{
    out[0] = 0;
    run_capture(cmd, out, n);
    // trim
    size_t l = strlen(out);
    while (l > 0 && (out[l-1] == '\n' || out[l-1] == '\r' || out[l-1] == ' ')) out[--l] = 0;
}

static void read_pulse_devices(void)
{
    static char buf[256 * 1024];
    char def_sink[AUDIO_ID] = "", def_source[AUDIO_ID] = "";
    pactl_default(PACTL "get-default-sink 2>/dev/null", def_sink, sizeof def_sink);
    pactl_default(PACTL "get-default-source 2>/dev/null", def_source, sizeof def_source);

    // outputs
    buf[0] = 0;
    if (run_capture(PACTL "-f json list sinks 2>/dev/null", buf, sizeof buf) && buf[0] == '[') {
        const char *end = NULL;
        for (const char *obj = js_next_object(buf, &end); obj; obj = js_next_object(end, &end)) {
            if (audio_state.noutputs >= AUDIO_MAX_DEVICES) break;
            AudioDevice *d = &audio_state.outputs[audio_state.noutputs];
            memset(d, 0, sizeof *d);
            js_get_string(obj, end, "name", d->id, sizeof d->id);
            if (!js_get_string(obj, end, "description", d->name, sizeof d->name))
                str_copy(d->name, sizeof d->name, d->id);
            js_get_bool(obj, end, "mute", &d->muted);
            d->volume = js_get_volume(obj, end);
            if (d->volume < 0) d->volume = 0;
            d->def = (def_sink[0] && !strcmp(d->id, def_sink));
            if (d->id[0]) audio_state.noutputs++;
        }
    }

    // inputs
    buf[0] = 0;
    if (run_capture(PACTL "-f json list sources 2>/dev/null", buf, sizeof buf) && buf[0] == '[') {
        const char *end = NULL;
        for (const char *obj = js_next_object(buf, &end); obj; obj = js_next_object(end, &end)) {
            if (audio_state.ninputs >= AUDIO_MAX_DEVICES) break;
            AudioDevice *d = &audio_state.inputs[audio_state.ninputs];
            memset(d, 0, sizeof *d);
            js_get_string(obj, end, "name", d->id, sizeof d->id);
            if (!js_get_string(obj, end, "description", d->name, sizeof d->name))
                str_copy(d->name, sizeof d->name, d->id);
            js_get_bool(obj, end, "mute", &d->muted);
            d->volume = js_get_volume(obj, end);
            if (d->volume < 0) d->volume = 0;
            d->def = (def_source[0] && !strcmp(d->id, def_source));
            // skip monitor sources? They are useful sometimes, but clutter. Keep them but mark in name? 
            // Actually keep them; users may want them. But skip if name ends with .monitor? No, better keep.
            if (d->id[0]) audio_state.ninputs++;
        }
    }

    // sink inputs (playback clients)
    buf[0] = 0;
    if (run_capture(PACTL "-f json list sink-inputs 2>/dev/null", buf, sizeof buf) && buf[0] == '[') {
        const char *end = NULL;
        for (const char *obj = js_next_object(buf, &end); obj; obj = js_next_object(end, &end)) {
            if (audio_state.nplayback >= AUDIO_MAX_STREAMS) break;
            WlAudioStream *s = &audio_state.playback[audio_state.nplayback];
            memset(s, 0, sizeof *s);
            js_get_uint(obj, end, "index", &s->id);
            js_get_bool(obj, end, "mute", &s->muted);
            s->volume = js_get_volume(obj, end);
            if (s->volume < 0) s->volume = 0;
            // properties
            const char *props = js_find(obj, end, "properties");
            if (props && *props == '{') {
                const char *pend = js_value_end(props);
                if (!js_get_string(props, pend, "application.name", s->name, sizeof s->name))
                    js_get_string(props, pend, "node.name", s->name, sizeof s->name);
                js_get_string(props, pend, "media.name", s->title, sizeof s->title);
            }
            if (!s->name[0]) snprintf(s->name, sizeof s->name, _("Stream %u"), s->id);
            // sink index -> name best effort
            uint32_t sink_idx = 0;
            if (js_get_uint(obj, end, "sink", &sink_idx)) {
                // find sink by index? pactl json gives sink as number; we don't store index. leave empty.
                (void)sink_idx;
            }
            audio_state.nplayback++;
        }
    }

    // source outputs (recording clients)
    buf[0] = 0;
    if (run_capture(PACTL "-f json list source-outputs 2>/dev/null", buf, sizeof buf) && buf[0] == '[') {
        const char *end = NULL;
        for (const char *obj = js_next_object(buf, &end); obj; obj = js_next_object(end, &end)) {
            if (audio_state.nrecording >= AUDIO_MAX_STREAMS) break;
            WlAudioStream *s = &audio_state.recording[audio_state.nrecording];
            memset(s, 0, sizeof *s);
            js_get_uint(obj, end, "index", &s->id);
            js_get_bool(obj, end, "mute", &s->muted);
            s->volume = js_get_volume(obj, end);
            if (s->volume < 0) s->volume = 0;
            const char *props = js_find(obj, end, "properties");
            if (props && *props == '{') {
                const char *pend = js_value_end(props);
                if (!js_get_string(props, pend, "application.name", s->name, sizeof s->name))
                    js_get_string(props, pend, "node.name", s->name, sizeof s->name);
                js_get_string(props, pend, "media.name", s->title, sizeof s->title);
            }
            if (!s->name[0]) snprintf(s->name, sizeof s->name, _("Recording %u"), s->id);
            audio_state.nrecording++;
        }
    }
}

/* --------------------------------------------------------------- wpctl */

static void wpctl_set_default_name(char *out, size_t n, bool is_input)
{
    // wpctl inspect @DEFAULT_AUDIO_SINK@ gives node.name / node.description
    static char buf[16384];
    char cmd[128];
    snprintf(cmd, sizeof cmd, WPCTL "inspect %s 2>/dev/null", is_input ? "@DEFAULT_AUDIO_SOURCE@" : "@DEFAULT_AUDIO_SINK@");
    out[0] = 0;
    if (!run_capture(cmd, buf, sizeof buf)) return;
    // look for node.name = "..." or node.description
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line; while (*k == ' ' || *k == '\t') k++;
        char *v = eq + 1; while (*v == ' ' || *v == '\t') v++;
        // trim quotes
        if (*v == '"') { v++; char *q = strrchr(v, '"'); if (q) *q = 0; }
        if (!strcmp(k, "node.name")) { str_copy(out, n, v); return; }
    }
}

static void read_wpctl_devices(void)
{
    // Use pw-dump JSON if available for rich info; fallback to wpctl status parsing.
    static char buf[512 * 1024];
    char def_sink[AUDIO_ID] = "", def_source[AUDIO_ID] = "";
    wpctl_set_default_name(def_sink, sizeof def_sink, false);
    wpctl_set_default_name(def_source, sizeof def_source, true);

    if (have_cmd("pw-dump") && run_capture("pw-dump 2>/dev/null", buf, sizeof buf) && buf[0] == '[') {
        const char *end = NULL;
        for (const char *obj = js_next_object(buf, &end); obj; obj = js_next_object(end, &end)) {
            char type[64] = "", media_class[64] = "";
            js_get_string(obj, end, "type", type, sizeof type);
            if (strcmp(type, "PipeWire:Interface:Node")) continue;
            const char *info = js_find(obj, end, "info");
            if (!info || *info != '{') continue;
            const char *iend = js_value_end(info);
            const char *props = js_find(info, iend, "props");
            if (!props || *props != '{') continue;
            const char *pend = js_value_end(props);
            js_get_string(props, pend, "media.class", media_class, sizeof media_class);
            bool is_sink = !strcmp(media_class, "Audio/Sink");
            bool is_source = !strcmp(media_class, "Audio/Source");
            bool is_playback = !strcmp(media_class, "Stream/Output/Audio");
            bool is_recording = !strcmp(media_class, "Stream/Input/Audio");
            if (!is_sink && !is_source && !is_playback && !is_recording) continue;

            uint32_t id = 0;
            js_get_uint(obj, end, "id", &id);
            char node_name[AUDIO_ID] = "", desc[AUDIO_NAME] = "", app[AUDIO_NAME] = "", media[AUDIO_NAME] = "";
            js_get_string(props, pend, "node.name", node_name, sizeof node_name);
            if (!js_get_string(props, pend, "node.description", desc, sizeof desc))
                js_get_string(props, pend, "node.nick", desc, sizeof desc);
            js_get_string(props, pend, "application.name", app, sizeof app);
            if (!js_get_string(props, pend, "media.name", media, sizeof media))
                js_get_string(props, pend, "node.description", media, sizeof media);

            float vol = 1.0f; bool muted = false;
            const char *params = js_find(info, iend, "params");
            if (params && *params == '{') {
                const char *paend = js_value_end(params);
                const char *props_arr = js_find(params, paend, "Props");
                // Props is an array of objects; find one with volume
                if (props_arr && *props_arr == '[') {
                    const char *arrend = js_value_end(props_arr);
                    const char *oend = NULL;
                    for (const char *o = js_next_object(props_arr, &oend); o && o < arrend; o = js_next_object(oend, &oend)) {
                        // volume may be number (linear) or object? in pw-dump it's usually a float like 1.0
                        const char *v = js_find(o, oend, "volume");
                        if (v && (isdigit((unsigned char)*v) || *v == '.' || *v == '-')) {
                            vol = (float)strtod(v, NULL);
                        }
                        // channels volumes sometimes present as "channelVolumes" array; ignore, use scalar
                        js_get_bool(o, oend, "mute", &muted);
                        if (v) break;
                    }
                }
            }
            // sometimes volume is in "volume" at top-level of props param differently; keep best effort

            if (is_sink || is_source) {
                AudioDevice *d = is_sink ? (audio_state.noutputs < AUDIO_MAX_DEVICES ? &audio_state.outputs[audio_state.noutputs] : NULL)
                                         : (audio_state.ninputs < AUDIO_MAX_DEVICES ? &audio_state.inputs[audio_state.ninputs] : NULL);
                if (!d) continue;
                memset(d, 0, sizeof *d);
                snprintf(d->id, sizeof d->id, "%u", id);
                str_copy(d->name, sizeof d->name, desc[0] ? desc : (node_name[0] ? node_name : d->id));
                d->volume = vol < 0 ? 0 : vol;
                d->muted = muted;
                const char *def = is_sink ? def_sink : def_source;
                d->def = (def[0] && node_name[0] && !strcmp(def, node_name));
                if (is_sink) audio_state.noutputs++; else audio_state.ninputs++;
            } else {
                WlAudioStream *s = is_playback ? (audio_state.nplayback < AUDIO_MAX_STREAMS ? &audio_state.playback[audio_state.nplayback] : NULL)
                                             : (audio_state.nrecording < AUDIO_MAX_STREAMS ? &audio_state.recording[audio_state.nrecording] : NULL);
                if (!s) continue;
                memset(s, 0, sizeof *s);
                s->id = id;
                str_copy(s->name, sizeof s->name, app[0] ? app : (desc[0] ? desc : node_name));
                str_copy(s->title, sizeof s->title, media[0] ? media : "");
                if (!s->name[0]) snprintf(s->name, sizeof s->name, _("Stream %u"), id);
                s->volume = vol < 0 ? 0 : vol;
                s->muted = muted;
                if (is_playback) audio_state.nplayback++; else audio_state.nrecording++;
            }
        }
        return;
    }

    // Fallback: parse wpctl status (basic, names/ids/volume/default)
    buf[0] = 0;
    if (!run_capture(WPCTL "status 2>/dev/null", buf, sizeof buf)) return;
    enum { SEC_NONE, SEC_SINKS, SEC_SOURCES, SEC_STREAMS } sec = SEC_NONE;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (strstr(line, "Sinks:")) { sec = SEC_SINKS; continue; }
        if (strstr(line, "Sources:")) { sec = SEC_SOURCES; continue; }
        if (strstr(line, "Streams:")) { sec = SEC_STREAMS; continue; }
        if (strstr(line, "Filters:") || strstr(line, "Devices:") || strstr(line, "Settings:")) { sec = SEC_NONE; continue; }
        if (sec == SEC_NONE) continue;
        // lines like: " │  *   52. Built-in Audio Analog Stereo        [vol: 0.40 MUTED]"
        char *p = line;
        while (*p && (*p == ' ' || *p == '\t' || *p == '\xe2' || *p == '\x94' || *p == '\x82' || *p == '\x9c' || *p == '\x80' || *p == '|')) p++;
        bool is_def = (*p == '*');
        if (is_def) p++;
        while (*p == ' ') p++;
        if (!isdigit((unsigned char)*p)) continue;
        uint32_t id = (uint32_t)strtoul(p, &p, 10);
        if (*p == '.') p++;
        while (*p == ' ') p++;
        char name[AUDIO_NAME] = "";
        // name goes up to '[' or end
        char *br = strchr(p, '[');
        size_t nlen = br ? (size_t)(br - p) : strlen(p);
        while (nlen > 0 && p[nlen-1] == ' ') nlen--;
        if (nlen >= sizeof name) nlen = sizeof name - 1;
        memcpy(name, p, nlen); name[nlen] = 0;
        float vol = 1.0f; bool muted = false;
        if (br) {
            char *v = strstr(br, "vol:");
            if (v) vol = (float)strtod(v + 4, NULL);
            muted = strstr(br, "MUTED") != NULL;
        }
        if (sec == SEC_SINKS || sec == SEC_SOURCES) {
            AudioDevice *d = sec == SEC_SINKS ? (audio_state.noutputs < AUDIO_MAX_DEVICES ? &audio_state.outputs[audio_state.noutputs] : NULL)
                                              : (audio_state.ninputs < AUDIO_MAX_DEVICES ? &audio_state.inputs[audio_state.ninputs] : NULL);
            if (!d) continue;
            memset(d, 0, sizeof *d);
            snprintf(d->id, sizeof d->id, "%u", id);
            str_copy(d->name, sizeof d->name, name);
            d->volume = vol; d->muted = muted; d->def = is_def;
            if (sec == SEC_SINKS) audio_state.noutputs++; else audio_state.ninputs++;
        } else if (sec == SEC_STREAMS) {
            // wpctl status doesn't distinguish playback/recording clearly here; skip ambiguous parsing
            (void)id; (void)name; (void)vol; (void)muted;
        }
    }
}

/* ----------------------------------------------------------------- public */

static void add_alsa_device(void)
{
    // Expose the single ALSA master as one output device so the UI has something.
    if (!sys.has_volume || api != A_ALSA) return;
    AudioDevice *d = &audio_state.outputs[audio_state.noutputs++];
    memset(d, 0, sizeof *d);
    str_copy(d->id, sizeof d->id, "alsa");
    str_copy(d->name, sizeof d->name, sys.audio[0] ? sys.audio : _("ALSA output"));
    d->volume = sys.volume;
    d->muted = sys.muted;
    d->def = true;
}

void audio_read(void)
{
    char card[64], label[96];
    bool jack = jack_running(card, sizeof card);
    sys.has_volume = false;
    sys.audio[0] = 0;
    api = A_NONE;
    memset(&audio_state, 0, sizeof audio_state);

    if (pulse_running() && read_pulse(jack)) {
        api = A_PULSE;
        read_pulse_devices();
    } else if (pipewire_running() && read_pipewire(jack)) {
        api = A_PIPEWIRE;
        read_wpctl_devices();
    } else if (jack) {
        snprintf(label, sizeof label, "JACK (%s)", card);
        if (card[0] && have_cmd("amixer") && read_alsa(card, label)) api = A_ALSA;
        else str_copy(sys.audio, sizeof sys.audio, _("JACK, on a device without a mixer"));
    } else if (read_any_alsa()) api = A_ALSA;

    if (api == A_ALSA) add_alsa_device();

    // If pactl device list didn't include default info but we got volume, ensure sane default.
    if (api == A_PULSE && audio_state.noutputs == 0 && sys.has_volume) {
        // pactl json not available? add a synthetic default
        AudioDevice *d = &audio_state.outputs[audio_state.noutputs++];
        memset(d, 0, sizeof *d);
        str_copy(d->id, sizeof d->id, "@DEFAULT_SINK@");
        str_copy(d->name, sizeof d->name, _("Default output"));
        d->volume = sys.volume; d->muted = sys.muted; d->def = true;
    }

    if (api == A_NONE && !have_cmd("amixer") && !access("/dev/snd/controlC0", F_OK))
        str_copy(sys.audio, sizeof sys.audio, _("Install alsa-utils to control ALSA and JACK volume"));
}

/* ----------------------------------------------------------------- setting */

static float vol_max(void) { return cfg.volume_boost ? 1.5f : 1.0f; }

void audio_set_volume(float v)
{
    if (!sys.has_volume) return;
    float mx = vol_max();
    if (v < 0) v = 0; if (v > mx) v = mx;
    int pct = (int)lroundf(v * 100);
    bool unmute = sys.muted; // moving the slider unmutes, as on Windows
    sys.volume = v;
    sys.muted = false;
    char cmd[400] = "";
    if (api == A_PULSE)
        snprintf(cmd, sizeof cmd, "%s" PACTL "set-sink-volume @DEFAULT_SINK@ %d%%",
                 unmute ? PACTL "set-sink-mute @DEFAULT_SINK@ 0; " : "", pct);
    else if (api == A_PIPEWIRE) // "%d%%" rather than a fraction: no decimal point to get wrong
        snprintf(cmd, sizeof cmd, "%s" WPCTL "set-volume @DEFAULT_AUDIO_SINK@ %d%%",
                 unmute ? WPCTL "set-mute @DEFAULT_AUDIO_SINK@ 0; " : "", pct);
    else if (api == A_ALSA) {
        snprintf(cmd, sizeof cmd, AMIXER "-q -M -D %s sset %s %d%%%s", mixer, control, pct,
                 has_switch ? " unmute" : "");
    }
    if (cmd[0]) spawn(cmd);
    // keep state in sync
    for (int i = 0; i < audio_state.noutputs; i++) {
        if (audio_state.outputs[i].def) { audio_state.outputs[i].volume = v; audio_state.outputs[i].muted = false; }
    }
}

void audio_toggle_mute(void)
{
    if (!sys.has_volume) return;
    sys.muted = !sys.muted;
    char cmd[400] = "";
    if (api == A_PULSE) str_copy(cmd, sizeof cmd, PACTL "set-sink-mute @DEFAULT_SINK@ toggle");
    else if (api == A_PIPEWIRE) str_copy(cmd, sizeof cmd, WPCTL "set-mute @DEFAULT_AUDIO_SINK@ toggle");
    else if (api == A_ALSA && has_switch) snprintf(cmd, sizeof cmd, AMIXER "-q -D %s sset %s toggle", mixer, control);
    else if (api == A_ALSA) { // no mute switch: turn it to zero and back
        float to = sys.muted ? 0 : unmuted > 0 ? unmuted : 0.5f;
        if (sys.muted) unmuted = sys.volume;
        sys.volume = to;
        snprintf(cmd, sizeof cmd, AMIXER "-q -M -D %s sset %s %d%%", mixer, control, (int)lroundf(to * 100));
    }
    if (cmd[0]) spawn(cmd);
    for (int i = 0; i < audio_state.noutputs; i++) {
        if (audio_state.outputs[i].def) { audio_state.outputs[i].muted = sys.muted; audio_state.outputs[i].volume = sys.volume; }
    }
}

static AudioDevice *find_device(const char *id, bool is_input)
{
    AudioDevice *list = is_input ? audio_state.inputs : audio_state.outputs;
    int n = is_input ? audio_state.ninputs : audio_state.noutputs;
    for (int i = 0; i < n; i++) if (!strcmp(list[i].id, id)) return &list[i];
    return NULL;
}

static WlAudioStream *find_stream(uint32_t id, bool is_input)
{
    WlAudioStream *list = is_input ? audio_state.recording : audio_state.playback;
    int n = is_input ? audio_state.nrecording : audio_state.nplayback;
    for (int i = 0; i < n; i++) if (list[i].id == id) return &list[i];
    return NULL;
}

void audio_set_device_volume(const char *id, bool is_input, float v)
{
    float mx = vol_max();
    if (v < 0) v = 0;
    if (v > mx) v = mx;
    AudioDevice *d = find_device(id, is_input);
    if (d) { d->volume = v; if (v > 0) d->muted = false; }
    int pct = (int)lroundf(v * 100);
    char q[AUDIO_ID + 8];
    shell_quote(q, sizeof q, id);
    char cmd[512] = "";
    if (api == A_PULSE) {
        snprintf(cmd, sizeof cmd, PACTL "set-%s-volume %s %d%%", is_input ? "source" : "sink", q, pct);
        if (d && !d->muted) { /* also unmute */ }
        if (d) {
            char cmd2[512];
            snprintf(cmd2, sizeof cmd2, PACTL "set-%s-mute %s 0; %s", is_input ? "source" : "sink", q, cmd);
            str_copy(cmd, sizeof cmd, cmd2);
        }
    } else if (api == A_PIPEWIRE) {
        snprintf(cmd, sizeof cmd, WPCTL "set-volume %s %d%%", q, pct);
        if (d) {
            char cmd2[512]; snprintf(cmd2, sizeof cmd2, WPCTL "set-mute %s 0; %s", q, cmd); str_copy(cmd, sizeof cmd, cmd2);
        }
    } else if (api == A_ALSA && !is_input) {
        audio_set_volume(v);
        return;
    }
    if (cmd[0]) spawn(cmd);
    if (d && d->def && !is_input) { sys.volume = v; sys.muted = d->muted; }
}

void audio_toggle_device_mute(const char *id, bool is_input)
{
    AudioDevice *d = find_device(id, is_input);
    if (d) d->muted = !d->muted;
    char q[AUDIO_ID + 8]; shell_quote(q, sizeof q, id);
    char cmd[400] = "";
    if (api == A_PULSE)
        snprintf(cmd, sizeof cmd, PACTL "set-%s-mute %s toggle", is_input ? "source" : "sink", q);
    else if (api == A_PIPEWIRE)
        snprintf(cmd, sizeof cmd, WPCTL "set-mute %s toggle", q);
    else if (api == A_ALSA && !is_input) { audio_toggle_mute(); return; }
    if (cmd[0]) spawn(cmd);
    if (d && d->def && !is_input) sys.muted = d->muted;
}

void audio_set_default_device(const char *id, bool is_input)
{
    AudioDevice *list = is_input ? audio_state.inputs : audio_state.outputs;
    int n = is_input ? audio_state.ninputs : audio_state.noutputs;
    for (int i = 0; i < n; i++) list[i].def = !strcmp(list[i].id, id);
    char q[AUDIO_ID + 8]; shell_quote(q, sizeof q, id);
    char cmd[400] = "";
    if (api == A_PULSE)
        snprintf(cmd, sizeof cmd, PACTL "set-default-%s %s", is_input ? "source" : "sink", q);
    else if (api == A_PIPEWIRE)
        snprintf(cmd, sizeof cmd, WPCTL "set-default %s", q);
    if (cmd[0]) spawn(cmd);
    if (!is_input) {
        AudioDevice *d = find_device(id, false);
        if (d) { sys.volume = d->volume; sys.muted = d->muted; sys.has_volume = true; }
    }
}

void audio_set_stream_volume(uint32_t id, bool is_input, float v)
{
    float mx = vol_max();
    if (v < 0) v = 0;
    if (v > mx) v = mx;
    WlAudioStream *s = find_stream(id, is_input);
    if (s) { s->volume = v; if (v > 0) s->muted = false; }
    int pct = (int)lroundf(v * 100);
    char cmd[400] = "";
    if (api == A_PULSE)
        snprintf(cmd, sizeof cmd, PACTL "set-%s-mute %u 0; " PACTL "set-%s-volume %u %d%%",
                 is_input ? "source-output" : "sink-input", id,
                 is_input ? "source-output" : "sink-input", id, pct);
    else if (api == A_PIPEWIRE)
        snprintf(cmd, sizeof cmd, WPCTL "set-mute %u 0; " WPCTL "set-volume %u %d%%", id, id, pct);
    if (cmd[0]) spawn(cmd);
}

void audio_toggle_stream_mute(uint32_t id, bool is_input)
{
    WlAudioStream *s = find_stream(id, is_input);
    if (s) s->muted = !s->muted;
    char cmd[256] = "";
    if (api == A_PULSE)
        snprintf(cmd, sizeof cmd, PACTL "set-%s-mute %u toggle", is_input ? "source-output" : "sink-input", id);
    else if (api == A_PIPEWIRE)
        snprintf(cmd, sizeof cmd, WPCTL "set-mute %u toggle", id);
    if (cmd[0]) spawn(cmd);
}

void audio_move_stream(uint32_t id, bool is_input, const char *device_id)
{
    (void)id; (void)is_input; (void)device_id;
    // Not exposed in UI yet; keep for completeness.
}
