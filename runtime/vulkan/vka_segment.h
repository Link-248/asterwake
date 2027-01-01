#pragma once
#include <stdint.h>
#include <string.h>

static int seg_mode(const char *env, int profile_submission) { return env && *env ? !strcmp(env, "segment") : !profile_submission; }
// The time (ns) a report gets: its submission's completion less the GPU time from it to the last report. A completion is handled some time after the GPU's end, so the first
// report of the next submission could read earlier than the last of this one, and a game's unsigned difference of the two would be huge: never before floor, the latest given so far
static uint64_t seg_time(uint64_t done, uint64_t back, uint64_t floor) {
    uint64_t t = done > back ? done - back : 0;
    return t > floor ? t : floor;
}
