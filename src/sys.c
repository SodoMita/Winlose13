// Real system information. Controls are only offered when a backend exists.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>

#include "sys.h"
#include "util.h"

SysState sys = { .battery = -1 };

static bool read_file_str(const char *path, char *out, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t l = fread(out, 1, n - 1, f);
    fclose(f);
    out[l] = 0;
    out[strcspn(out, "\n")] = 0;
    return true;
}

void sys_sample_load(void)
{
    static unsigned long long prev_total, prev_idle;
    unsigned long long v[8] = { 0 };
    FILE *f = fopen("/proc/stat", "r");
    if (f) {
        if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                   &v[6], &v[7]) >= 4) {
            unsigned long long total = 0, idle = v[3] + v[4];
            for (int i = 0; i < 8; i++) total += v[i];
            if (prev_total && total > prev_total)
                sys.cpu = 1.0f - (float)(idle - prev_idle) / (float)(total - prev_total);
            prev_total = total;
            prev_idle = idle;
        }
        fclose(f);
    }
    f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        unsigned long long total = 0, avail = 0, kb;
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "MemTotal: %llu", &kb) == 1) total = kb;
            if (sscanf(line, "MemAvailable: %llu", &kb) == 1) avail = kb;
        }
        fclose(f);
        sys.mem_total_gb = total / 1048576.0f;
        sys.mem_used_gb = (total - avail) / 1048576.0f;
    }
    memmove(sys.cpu_hist, sys.cpu_hist + 1, sizeof(float) * (CPU_HISTORY - 1));
    memmove(sys.mem_hist, sys.mem_hist + 1, sizeof(float) * (CPU_HISTORY - 1));
    sys.cpu_hist[CPU_HISTORY - 1] = sys.cpu;
    sys.mem_hist[CPU_HISTORY - 1] = sys.mem_total_gb > 0 ? sys.mem_used_gb / sys.mem_total_gb : 0;
    char buf[64];
    if (read_file_str("/proc/uptime", buf, sizeof buf)) sys.uptime = atol(buf);
}

static void read_battery(void)
{
    sys.battery = -1;
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        char path[512], val[64];
        snprintf(path, sizeof path, "/sys/class/power_supply/%s/type", e->d_name);
        if (e->d_name[0] == '.' || !read_file_str(path, val, sizeof val) || strcmp(val, "Battery")) continue;
        snprintf(path, sizeof path, "/sys/class/power_supply/%s/scope", e->d_name);
        if (read_file_str(path, val, sizeof val) && !strcmp(val, "Device")) continue; // mouse etc.
        snprintf(path, sizeof path, "/sys/class/power_supply/%s/capacity", e->d_name);
        if (!read_file_str(path, val, sizeof val)) continue;
        sys.battery = atoi(val);
        snprintf(path, sizeof path, "/sys/class/power_supply/%s/status", e->d_name);
        sys.charging = read_file_str(path, val, sizeof val) && strcmp(val, "Discharging");
        break;
    }
    closedir(d);
}

static void read_network(void)
{
    sys.net = 0;
    sys.has_wifi = false;
    sys.net_name[0] = 0;
    char wifi_if[64] = "";
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "lo")) continue;
        if (!strncmp(e->d_name, "veth", 4) || !strncmp(e->d_name, "docker", 6) || !strncmp(e->d_name, "br-", 3) ||
            !strncmp(e->d_name, "virbr", 5))
            continue;
        char path[512], val[32];
        snprintf(path, sizeof path, "/sys/class/net/%s/wireless", e->d_name);
        bool wireless = dir_exists(path);
        if (wireless) sys.has_wifi = true;
        snprintf(path, sizeof path, "/sys/class/net/%s/operstate", e->d_name);
        if (!read_file_str(path, val, sizeof val) || strcmp(val, "up")) continue;
        if (wireless) {
            sys.net = 2;
            str_copy(wifi_if, sizeof wifi_if, e->d_name);
        } else if (!sys.net) {
            sys.net = 1;
            str_copy(sys.net_name, sizeof sys.net_name, "Ethernet");
        }
    }
    closedir(d);
    if (sys.net == 2) {
        if (!(have_cmd("iwgetid") && run_capture("iwgetid -r 2>/dev/null", sys.net_name, sizeof sys.net_name)) &&
            !(have_cmd("nmcli") &&
              run_capture("nmcli -t -f NAME connection show --active 2>/dev/null | head -n1", sys.net_name,
                          sizeof sys.net_name)))
            str_copy(sys.net_name, sizeof sys.net_name, "Wi-Fi");
    }
    char out[64];
    sys.wifi_on = sys.net == 2;
    if (sys.has_wifi && have_cmd("nmcli") && run_capture("nmcli radio wifi 2>/dev/null", out, sizeof out))
        sys.wifi_on = !strcmp(out, "enabled");
    sys.has_wifi = sys.has_wifi && have_cmd("nmcli");
}

static void read_audio(void)
{
    static int backend = -1; // 0 none, 1 wpctl, 2 pactl
    if (backend < 0) backend = have_cmd("wpctl") ? 1 : have_cmd("pactl") ? 2 : 0;
    char out[256];
    sys.has_volume = false;
    if (backend == 1 && run_capture("wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", out, sizeof out)) {
        float v;
        if (sscanf(out, "Volume: %f", &v) == 1) {
            sys.volume = v > 1 ? 1 : v;
            sys.muted = strstr(out, "MUTED") != NULL;
            sys.has_volume = true;
        }
    } else if (backend == 2 && run_capture("pactl get-sink-volume @DEFAULT_SINK@ 2>/dev/null", out, sizeof out)) {
        char *pct = strchr(out, '%');
        if (pct) {
            char *s = pct;
            while (s > out && s[-1] >= '0' && s[-1] <= '9') s--;
            sys.volume = atoi(s) / 100.0f;
            sys.has_volume = true;
            sys.muted = run_capture("pactl get-sink-mute @DEFAULT_SINK@ 2>/dev/null", out, sizeof out) &&
                        strstr(out, "yes");
        }
    }
}

static char backlight[256];

static void read_brightness(void)
{
    sys.has_brightness = false;
    DIR *d = opendir("/sys/class/backlight");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[600], a[32], b[32];
        snprintf(path, sizeof path, "/sys/class/backlight/%s/brightness", e->d_name);
        if (!read_file_str(path, a, sizeof a)) continue;
        snprintf(path, sizeof path, "/sys/class/backlight/%s/max_brightness", e->d_name);
        if (!read_file_str(path, b, sizeof b) || atoi(b) <= 0) continue;
        sys.brightness = (float)atoi(a) / atoi(b);
        sys.has_brightness = have_cmd("brightnessctl") || have_cmd("busctl");
        str_copy(backlight, sizeof backlight, e->d_name);
        break;
    }
    closedir(d);
}

static void read_radios(void)
{
    sys.has_bt = false;
    sys.has_rfkill = have_cmd("rfkill");
    DIR *d = opendir("/sys/class/rfkill");
    int total = 0, blocked = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char path[512], type[32], soft[8];
            snprintf(path, sizeof path, "/sys/class/rfkill/%s/type", e->d_name);
            if (!read_file_str(path, type, sizeof type)) continue;
            snprintf(path, sizeof path, "/sys/class/rfkill/%s/soft", e->d_name);
            bool b = read_file_str(path, soft, sizeof soft) && atoi(soft);
            total++;
            blocked += b;
            if (!strcmp(type, "bluetooth")) {
                sys.has_bt = sys.has_rfkill;
                sys.bt_on = !b;
            }
        }
        closedir(d);
    }
    sys.has_rfkill = sys.has_rfkill && total > 0;
    sys.airplane = total > 0 && blocked == total;
}

void sys_refresh(void)
{
    read_battery();
    read_network();
    read_audio();
    read_brightness();
    read_radios();
    sys.has_night_light = have_cmd("wlsunset") || have_cmd("gammastep");
    struct statvfs s;
    if (statvfs(home_dir(), &s) == 0) {
        sys.disk_total_gb = (double)s.f_blocks * s.f_frsize / 1073741824.0;
        sys.disk_used_gb = (double)(s.f_blocks - s.f_bfree) * s.f_frsize / 1073741824.0;
    }
}

void sys_set_volume(float v)
{
    if (!sys.has_volume) return;
    sys.volume = v;
    char cmd[200];
    if (have_cmd("wpctl")) snprintf(cmd, sizeof cmd, "wpctl set-volume @DEFAULT_AUDIO_SINK@ %.2f", v);
    else snprintf(cmd, sizeof cmd, "pactl set-sink-volume @DEFAULT_SINK@ %d%%", (int)lroundf(v * 100));
    spawn(cmd);
}

void sys_toggle_mute(void)
{
    if (!sys.has_volume) return;
    sys.muted = !sys.muted;
    spawn(have_cmd("wpctl") ? "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle"
                            : "pactl set-sink-mute @DEFAULT_SINK@ toggle");
}

void sys_set_brightness(float v)
{
    if (!sys.has_brightness) return;
    if (v < 0.05f) v = 0.05f;
    sys.brightness = v;
    char cmd[600];
    if (have_cmd("brightnessctl")) snprintf(cmd, sizeof cmd, "brightnessctl -q set %d%%", (int)lroundf(v * 100));
    else {
        char path[512], max[32];
        snprintf(path, sizeof path, "/sys/class/backlight/%s/max_brightness", backlight);
        if (!read_file_str(path, max, sizeof max)) return;
        snprintf(cmd, sizeof cmd,
                 "busctl call org.freedesktop.login1 /org/freedesktop/login1/session/auto "
                 "org.freedesktop.login1.Session SetBrightness ssu backlight %s %d",
                 backlight, (int)(v * atoi(max)));
    }
    spawn(cmd);
}

void sys_set_wifi(bool on)
{
    sys.wifi_on = on;
    spawn(on ? "nmcli radio wifi on" : "nmcli radio wifi off");
}

void sys_set_bluetooth(bool on)
{
    sys.bt_on = on;
    spawn(on ? "rfkill unblock bluetooth" : "rfkill block bluetooth");
}

void sys_set_airplane(bool on)
{
    sys.airplane = on;
    spawn(on ? "rfkill block all" : "rfkill unblock all");
}

void sys_set_night_light(bool on)
{
    if (!on) {
        spawn("pkill -x wlsunset; pkill -x gammastep");
        return;
    }
    if (have_cmd("gammastep")) spawn("pkill -x gammastep; exec gammastep -O 4000 >/dev/null 2>&1");
    else spawn("pkill -x wlsunset; exec wlsunset -T 4001 -t 4000 >/dev/null 2>&1");
}
