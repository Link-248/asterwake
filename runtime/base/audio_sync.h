// The audio renderer's output follows the game's pace (audio_sync.c).
// A Switch game whose logic counts frames runs its timeline at 1/60 s per presented frame, while its sound plays in real time. On the console both come from one
// clock and the game holds its frame rate. Here the panel can refresh slower than 60 Hz (the AYN Thor: 59.84 Hz) and a heavy scene runs slower than 60 fps, so
// the frame timeline falls behind the sound. A game that keeps a sound in step with its timeline catches up itself: Super Mario Odyssey pauses its synced
// streams for about 100 ms each time the sound is about 100 ms ahead (the intro: every few seconds at 58-59 fps; Bonneton's first scene at 47.5 fps: every 0.5 s).
// The host can play the game's sound at the game's pace instead: it measures game time (presented frames / the game's frame rate) against real time, and how far
// the sound ran ahead of the game, and sets the tempo so both stay together (0.5x to 1.03x). The pitch stays: a time-stretch (WSOLA) changes the tempo, a
// resampler takes only the last 1 % (inaudible). Loads, pauses and menus (no frames, or a pace far from the game's rate) play in real time.
// DM_AUDIO_FOLLOW=1 (the default) follows within 1 % only, through the resampler, and keeps the sound's speed otherwise. Following in full (the time-stretch)
// is DM_AUDIO_FOLLOW=2 only: under a frame rate cap below the game's own rate the game runs slower than real time and resyncs its sound, and following it in
// full slowed and stretched the sound (Breath of the Wild, Tears of the Kingdom at a 30 fps cap). DM_AUDIO_FOLLOW=0 turns it off.
#pragma once
#include <stdint.h>

// One presented game frame (the present thread, just after the present); fps is the game's own frame rate (60, or 30 for a game on present interval 2)
void audio_sync_frame(int fps);
// The render thread of renderer `index` starts: its stretch and resampler start empty (a renderer closed and opened again plays nothing of the last one's sound)
void audio_sync_start(int index);
// The render thread of renderer `index`: `n` stereo int16 frames of the renderer's 48 kHz output in buf, replaced by what to play now, at the game's pace (at
// most `cap` frames; 0 while the stretch fills its look-ahead). Returns the number of frames now in buf
int audio_sync_follow(int index, int16_t *buf, int n, int cap);
// The tempo the output follows now (1 = real time); for the log and the tests
double audio_sync_tempo(void);
// A group of the game's voices was paused and started again within 300 ms (hle_audren.c, the game's thread)
void audio_sync_resync(void);
// For the tests: forget every state (renderers, frames, tempo) and read DM_AUDIO_FOLLOW again
void audio_sync_reset(void);
// For the tests: the tempo is `t` from now on (no measurement), or measured again with t <= 0
void audio_sync_force(double t);
