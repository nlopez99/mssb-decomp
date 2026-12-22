// The ends of the mixer in port/src/host/mixer.c: streamed music, and the output for the browser.
// Called by port/tests/sound.test.mjs.
#include "check.h"

#define SAMPLES 160 // 5 ms, as the sound library makes them

extern f64 sin(f64 value);

static s16 samples[SAMPLES][2]; // right before left

// A tone on the left side only.
void sound_tone(u32 frequency, u32 loudness, u32 first) {
    u32 i;
    for (i = 0; i < SAMPLES; i++) {
        samples[i][0] = 0;
        samples[i][1] = sin(6.283185307179586 * frequency * (first + i) / 32000) * loudness;
    }
    port_audio_output(samples, SAMPLES);
}

void sound_nothing(void) {
    port_audio_output(NULL, SAMPLES);
}

void sound_music(u32 disc_offset, u32 length, u32 left, u32 right) {
    port_stream_start(disc_offset, length);
    port_stream_control(TRUE, left, right);
}

void sound_music_finished(u32 finished) {
    CHECK(port_stream_finished() == finished);
}
