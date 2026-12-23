// Output volume through PulseAudio, PipeWire, JACK2 or ALSA. Fills the
// has_volume, muted, volume and audio fields of `sys`.
#ifndef WINLOSE_AUDIO_H
#define WINLOSE_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#define AUDIO_MAX_DEVICES 24
#define AUDIO_MAX_STREAMS 48
#define AUDIO_NAME 128
#define AUDIO_ID 96

typedef struct {
    char id[AUDIO_ID];      // backend id (sink/source name or node id)
    char name[AUDIO_NAME];  // human label
    float volume;           // 0..1
    bool muted;
    bool def;               // default device
} AudioDevice;

typedef struct {
    uint32_t id;            // stream id (sink-input/source-output index or node id)
    char name[AUDIO_NAME];  // application name
    char title[AUDIO_NAME]; // media/title
    float volume;           // 0..1
    bool muted;
    char device[AUDIO_ID];  // owning device id (best effort)
} WlAudioStream;

typedef struct {
    AudioDevice outputs[AUDIO_MAX_DEVICES];
    int noutputs;
    AudioDevice inputs[AUDIO_MAX_DEVICES];
    int ninputs;
    WlAudioStream playback[AUDIO_MAX_STREAMS];  // output clients (sink inputs)
    int nplayback;
    WlAudioStream recording[AUDIO_MAX_STREAMS]; // input clients (source outputs)
    int nrecording;
} AudioState;

extern AudioState audio_state;

void audio_read(void);
void audio_set_volume(float v); // 0..1; unmutes default output
void audio_toggle_mute(void);   // default output

// Per-device/stream control. is_input selects source/source-output vs sink/sink-input.
void audio_set_device_volume(const char *id, bool is_input, float v);
void audio_toggle_device_mute(const char *id, bool is_input);
void audio_set_default_device(const char *id, bool is_input);
void audio_set_stream_volume(uint32_t id, bool is_input, float v);
void audio_toggle_stream_mute(uint32_t id, bool is_input);
void audio_move_stream(uint32_t id, bool is_input, const char *device_id);

#endif
