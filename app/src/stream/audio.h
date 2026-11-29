/* Opus decoding (moonlight-common-c's audio thread) into xsdk's 6-channel 48 kHz output (a feeder thread), mixed with
 * AirPlay's sound when a phone plays too. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <Limelight.h>

extern AUDIO_RENDERER_CALLBACKS audio_callbacks;

typedef struct {
    uint32_t silent_frames;   /* 5.33 ms output frames played as silence (underruns) */
    uint32_t overflows;       /* decoded samples dropped because the queue was full */
} AudioStats;

void audio_get_stats(AudioStats *stats);
/* Before a stream starts: false receives and decodes audio but never opens the console's audio output (a test). */
void audio_set_output_enabled(bool enabled);

/* PCM from elsewhere than Moonlight (AirPlay): interleaved float samples at any rate, resampled to 48 kHz. It
 * opens the console's output, or joins a game's stream on it: the two are mixed (a phone's music during a game). */
int audio_pcm_open(int channels, int prebuffer_ms);
void audio_pcm_push(const float *interleaved, int frames, int rate);
void audio_pcm_set_volume(float volume);   /* 0 to 1 */
void audio_pcm_close(void);
