#pragma once
#include "base/dm.h"
#ifdef NVN_KEY_CHECK_MAPPING
#include "gpu/nvn_mtl.h"
#endif
#include "gpu/nvn_program.h"
#include <stdatomic.h>

// a program's per-stage keys (side table: guest NVNprogram address → host object; bit i of ok = stage i computed)
// off[i]..off[i+1] is stage i's snapshot in ctl. The guest may release every control as soon as SetShaders returns.
// A published table is not rewritten (only a key computed late, prog_key): the replay worker reads it without the game's locks, so SetShaders publishes a new one and
// hands the old one to mtl_prog_retire, as Finalize does
// copy: the program as BindProgram records name it (prog_copy), made at its first bind
typedef struct prog_keys prog_keys_t;
typedef struct prog_copy prog_copy;
struct prog_keys { uint8_t key[6][8], ok; uint16_t off[7], tf[7]; nvn_compute_tail tail; uint8_t reserved;
    prog_copy *copy;
    uint8_t ctl[];
};
_Static_assert(offsetof(struct prog_keys, ctl) % 8 == 0, "control alignment");
extern pthread_mutex_t nvn_pk_mu;
extern plat_ptrmap_t *nvn_pk;
extern _Atomic uint64_t nvn_prog_copies, nvn_prog_compact;
// NVN reads a program object only when it is bound, so a game may finalize it and reuse its memory as soon as the bind is recorded, or give it other shaders. The replay
// runs up to a frame behind and a command list can be submitted again much later: it read the stages from the reused memory (Assassin's Creed Brotherhood crashed so,
// found and fixed this way by 3decker-NX, 8909cf097 and aab69715c, GPL-3.0-or-later). So a record names a copy the host keeps, one for each SetShaders of a program that
// is bound, never freed: nothing says when the last list that names it is gone. Its key table is the program's own until SetShaders or Finalize replaces that,
// then a small one with the keys alone (nvn_pk_publish)
#define PROG_MAGIC MAGIC('P', 'R', 'O', 'G')
#define PROG_COPY_MAGIC MAGIC('P', 'R', 'G', 'C')
struct prog_copy { prog_t p; _Atomic(prog_keys_t *) keys; _Atomic int live; };   // live: the program still has these shaders, so a key not computed yet can be
static inline prog_copy *copy_of(const void *p) { return p && ((const prog_t *)p)->magic == PROG_COPY_MAGIC ? (prog_copy *)(uintptr_t)p : NULL; }
extern _Atomic int nvn_no_shaders;
extern _Atomic(prog_copy *) nvn_recent[1024];   // by serial, which no two SetShaders share: a bind of a program bound before takes no lock
static inline const prog_t *prog_copy_get(const prog_t *p) {   // for a record. NULL: no program (never given shaders, or finalized): its draws are skipped
    if (!p) return NULL;
    _Atomic(prog_copy *) *slot = &nvn_recent[p->serial % 1024];
    prog_copy *c = atomic_load_explicit(slot, memory_order_acquire);
    if (c && p->magic == PROG_MAGIC && c->p.serial == p->serial) return &c->p;
    pthread_mutex_lock(&nvn_pk_mu);
    prog_keys_t *k = nvn_pk ? plat_ptrmap_get(nvn_pk, p) : NULL;
    if (!k && p->magic == PROG_MAGIC && p->serial && (k = calloc(1, sizeof *k))) {   // the game moved the object to another address: its keys come at the first draw (prog_key)
        if (!nvn_pk) nvn_pk = plat_ptrmap_create();
        plat_ptrmap_set(nvn_pk, p, k);
    }
    c = k ? k->copy : NULL;
    if (k && !c && (c = calloc(1, sizeof *c))) {
        c->p = *p; c->p.magic = PROG_COPY_MAGIC; atomic_store(&c->keys, k); atomic_store(&c->live, 1); k->copy = c;
        atomic_fetch_add_explicit(&nvn_prog_copies, 1, memory_order_relaxed);
    }
    pthread_mutex_unlock(&nvn_pk_mu);
    if (!k) { if (atomic_fetch_add(&nvn_no_shaders, 1) < 4) LOG("[RED] BindProgram of %p, which has no shaders (finalized, or none set): its draws are skipped", (const void *)p); return NULL; }
    if (!c) die("no memory for a bound program's copy");
    atomic_store_explicit(slot, c, memory_order_release);
    return &c->p;
}
static inline prog_keys_t *pk_get(const void *p, int make) {
    prog_copy *c = copy_of(p); if (c) return atomic_load(&c->keys);
    pthread_mutex_lock(&nvn_pk_mu);
    if (!nvn_pk) nvn_pk = plat_ptrmap_create();
    prog_keys_t *k = (prog_keys_t *)plat_ptrmap_get(nvn_pk, p);
    if (!k && make) { k = calloc(1, sizeof *k); if (k) plat_ptrmap_set(nvn_pk, p, k); }
    pthread_mutex_unlock(&nvn_pk_mu);
    return k;
}
void nvn_pk_publish(const void *p, prog_keys_t *next);
const prog_t *nvn_prog_copy_have(const void *p);
prog_keys_t *nvn_pk_capture(int n, const NVNshaderData *sd);
unsigned nvn_program_stage_query(const NVNprogram *p, unsigned stage);

#define NVN2_KEY_CTL 0x48
static inline uint32_t ctl_version(const void *control) {
    uint32_t h[2]; memcpy(h, control, sizeof h);
    return h[0] == 0x98761234u ? h[1] : 0;
}
// NVN_KEY_CHECK_MAPPING: computed only when the code area is in a registered memory pool (at SetShaders: Mario sets some programs with an unmapped address first and fills it in before the first draw)
static inline int keys_hash(const NVNshaderData *sd, uint8_t out[8]) {
    uint32_t ncode = 0, nctl;
    if (!sd->control) return 0;
    nvn_ctl_lens(sd->control, &nctl, &ncode);
    int code = sd->data && ncode && ncode < (1u << 24);
#ifdef NVN_KEY_CHECK_MAPPING
    void *mb; uint64_t mo;
    if (!(code && (mtl_addr(sd->data, ncode, &mb, &mo) || nvn_shader_code_readable(sd->data, ncode)))) return 0;   // (a shader-code pool not placed: guest memory, read here as placed memory is)
#endif
    uint8_t md[32]; plat_sha256_t hc; plat_sha256_init(&hc);
    // Profile key shader_key_skip: bytes of the control section hashed as zeros (shader_program.py key_ctl). Batman: Arkham Knight's engine shares one control section among shaders whose
    // sections differ only in GLSLC's compile information (+0x778..+0x791, +0x7d0..+0x7e7): it hands a program the section of an earlier shader with the same rest, so the bytes there name another shader
    if (ctl_version(sd->control) == 0xc9) {
        uint8_t ctl[NVN2_KEY_CTL]; memcpy(ctl, sd->control, NVN2_KEY_CTL); memset(ctl + 0x30, 0, 4);
        plat_sha256_update(&hc, ctl, NVN2_KEY_CTL);
    } else if (DM_GAME_SHADER_KEY_SKIP_LEN && DM_GAME_SHADER_KEY_SKIP_OFF + DM_GAME_SHADER_KEY_SKIP_LEN <= nctl) {
        uint8_t ctl[0x880]; memcpy(ctl, sd->control, nctl); memset(ctl + DM_GAME_SHADER_KEY_SKIP_OFF, 0, DM_GAME_SHADER_KEY_SKIP_LEN);
        plat_sha256_update(&hc, ctl, nctl);
    } else plat_sha256_update(&hc, sd->control, nctl);
    if (code) plat_sha256_update(&hc, (const void *)(uintptr_t)sd->data, ncode);
    plat_sha256_final(md, &hc); memcpy(out, md, 8);
    return 1;
}
