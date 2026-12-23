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

// C locale: translated words and decimal commas would not parse.
#define PACTL "LC_ALL=C pactl "
#define WPCTL "LC_ALL=C wpctl "
#define AMIXER "LC_ALL=C amixer "

static enum { A_NONE, A_PULSE, A_PIPEWIRE, A_ALSA } api;
static char mixer[96];   // ALSA: the mixer device, shell-quoted
static char control[96]; // ALSA: the playback control, "Master,0", shell-quoted
static bool has_switch;  // ALSA: the control can mute
static float unmuted;    // ALSA without a mute switch (muted is 0%): what to return to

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
    const int nbest = sizeof best / sizeof *best;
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

void audio_read(void)
{
    char card[64], label[96];
    bool jack = jack_running(card, sizeof card);
    sys.has_volume = false;
    sys.audio[0] = 0;
    api = A_NONE;
    if (pulse_running() && read_pulse(jack)) api = A_PULSE;
    else if (pipewire_running() && read_pipewire(jack)) api = A_PIPEWIRE;
    else if (jack) {
        snprintf(label, sizeof label, "JACK (%s)", card);
        if (card[0] && have_cmd("amixer") && read_alsa(card, label)) api = A_ALSA;
        else str_copy(sys.audio, sizeof sys.audio, "JACK, on a device without a mixer");
    } else if (read_any_alsa()) api = A_ALSA;
    if (api == A_NONE && !have_cmd("amixer") && !access("/dev/snd/controlC0", F_OK))
        str_copy(sys.audio, sizeof sys.audio, "Install alsa-utils to control ALSA and JACK volume");
}

/* ----------------------------------------------------------------- setting */

void audio_set_volume(float v)
{
    if (!sys.has_volume) return;
    v = v < 0 ? 0 : v > 1 ? 1 : v;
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
}
