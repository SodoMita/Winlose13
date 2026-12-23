#ifndef WINLOSE_SYS_H
#define WINLOSE_SYS_H

#include <stdbool.h>

#define CPU_HISTORY 60

typedef struct {
    float cpu;                        // 0..1
    float cpu_hist[CPU_HISTORY];
    float mem_used_gb, mem_total_gb;
    float mem_hist[CPU_HISTORY];
    float disk_used_gb, disk_total_gb;
    long uptime;

    int battery;                      // percent, -1 if none
    bool charging;

    bool has_volume, muted;
    float volume;                     // 0..1
    char audio[256];                   // the sound system, such as "PipeWire" or "JACK (hw:PCH)"
    bool has_brightness;
    float brightness;                 // 0..1

    int net;                          // 0 offline, 1 wired, 2 wireless
    char net_name[64];
    bool has_wifi, wifi_on;
    bool has_bt, bt_on;
    bool has_rfkill, airplane;
    bool has_night_light;
} SysState;

extern SysState sys;

void sys_sample_load(void);    // cpu + memory, call once per second
void sys_refresh(void);        // battery, network, audio, radios
void sys_refresh_audio(void);  // the volume alone
void sys_set_volume(float v);
void sys_toggle_mute(void);
void sys_set_brightness(float v);
void sys_set_wifi(bool on);
void sys_set_bluetooth(bool on);
void sys_set_airplane(bool on);
void sys_set_night_light(bool on);

#endif
