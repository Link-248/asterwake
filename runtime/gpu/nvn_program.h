#pragma once
#include "gpu/nvn_obj.h"

// A program's per-stage shader key (nvn_program.c): the first 8 bytes of sha256(first 0x880 bytes of the control section (its own length when shorter) + code area). Computed at SetShaders (NVN lets the caller free the control section once it returns, and Unity does);
// a stage whose code area was not yet in any memory pool then is computed the first time it is asked for. Returns 0 = no such stage
int prog_key(const prog_t *p, unsigned stage, uint8_t key[8]);
int nvn_prog_key_ready(const prog_t *p, unsigned stage, uint8_t key[8]);   // the stage's key when nvnProgramSetShaders computed it; 0 = not yet (prog_key would compute it)
nvn_compute_tail nvn_prog_compute_tail(const prog_t *p);
int nvn_prog_restore_keys(const prog_t *p, const uint8_t key[6][8], uint8_t ok, const uint8_t layout[7]);
const uint8_t *nvn_prog_ctl(const prog_t *p, unsigned stage, uint32_t *size);   // owned until the next SetShaders or Finalize. NULL and size 0 for an uncaptured stage
const uint8_t *nvn_prog_tf(const prog_t *p, unsigned stage, uint32_t *size);    // an NVN2 stage's transform feedback table, owned as nvn_prog_ctl's; NULL and size 0: it has none
void nvn_ctl_lens(const void *control, uint32_t *nctl, uint32_t *ncode);   // a control section's bytes in the shader key and its code area's length (NVN or NVN2), nvn_program.c
void nvn_prog_keys_set(const prog_t *p, const uint8_t key[6][8], uint8_t ok);
