// DM_REC, the recording of player 1's input as DM_KEYS steps (hid_record.c). hle_hid.c feeds it at the game's reads
#pragma once
#include <stdint.h>

extern const char *const dm_key_names[16];   // NpadButton bits 0..15 (dm_input.h): DM_KEYS and DM_CTL read them, DM_REC writes them
extern _Atomic int dm_rec_on;
void dm_rec_read(uint64_t btn, const int32_t a[4]);
void dm_rec_start(void);
