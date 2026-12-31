// AAC for the movie decoder (hle_movie.c) on Android: the phone's AMediaCodec "audio/mp4a-latm" decoder, fed raw AAC frames with the AudioSpecificConfig as csd-0
#pragma once
#include <stdint.h>
#include <stddef.h>

typedef struct maac maac;
// rate / ch: the track's (Configure's MediaData), 0 when not known; filled from the AudioSpecificConfig, or 48 kHz stereo. Without a configuration an AAC-LC one is made from them.
// NULL when the phone has no AAC decoder or it refuses the configuration
maac *maac_new(int *rate, int *ch, const uint8_t *asc, int asc_n);
void maac_free(maac *m);
// One AAC frame in, at most max_vals interleaved PCM16 values out (0 while priming). *pts_us goes in with the packet and comes back with the samples.
// end drains the decoder after the packet, which can be empty. Further calls without input take the remaining samples.
int maac_decode(maac *m, const uint8_t *p, int n, int64_t *pts_us, int end, int16_t *out, int max_vals);
int maac_pending(const maac *m);
