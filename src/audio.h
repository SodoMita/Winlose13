// Output volume through PulseAudio, PipeWire, JACK2 or ALSA. Fills the
// has_volume, muted, volume and audio fields of `sys`.
#ifndef WINLOSE_AUDIO_H
#define WINLOSE_AUDIO_H

void audio_read(void);
void audio_set_volume(float v); // 0..1; unmutes
void audio_toggle_mute(void);

#endif
