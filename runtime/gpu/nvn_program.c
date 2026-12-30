#include "gpu/nvn_keys.h"

// A program's key table replaced by SetShaders or dropped at its finalize: a backend that replays on another thread frees it once the work queued before has run (vka_worker.c)
__attribute__((weak)) void mtl_prog_retire(void *keys) { free(keys); }
pthread_mutex_t nvn_pk_mu = PTHREAD_MUTEX_INITIALIZER; plat_ptrmap_t *nvn_pk;   // a dedicated table (keys not shared with other side tables)
_Atomic uint64_t nvn_prog_copies, nvn_prog_compact;
_Atomic(prog_copy *) nvn_recent[1024];
_Atomic int nvn_no_shaders;
const prog_t *nvn_prog_copy_have(const void *p) {
    pthread_mutex_lock(&nvn_pk_mu);
    const prog_keys_t *k = nvn_pk ? plat_ptrmap_get(nvn_pk, p) : NULL; const prog_copy *c = k ? k->copy : NULL;
    pthread_mutex_unlock(&nvn_pk_mu);
    return c ? &c->p : NULL;
}
void nvn_pk_publish(const void *p, prog_keys_t *next) {
    pthread_mutex_lock(&nvn_pk_mu);
    if (!nvn_pk) nvn_pk = plat_ptrmap_create();
    prog_keys_t *old = plat_ptrmap_get(nvn_pk, p);
    if (next) plat_ptrmap_set(nvn_pk, p, next);
    else if (old) plat_ptrmap_remove(nvn_pk, p);
    pthread_mutex_unlock(&nvn_pk_mu);
    if (old && old->copy) {   // command lists may still name the copy: it keeps the keys, without the controls (up to 13 KB)
        prog_keys_t *k = calloc(1, sizeof *k);
        if (!k) return;       // (the old table stays, then)
        memcpy(k->key, old->key, sizeof k->key); k->ok = old->ok; k->tail = old->tail;
        atomic_store(&old->copy->live, 0); atomic_store(&old->copy->keys, k);
        atomic_fetch_add_explicit(&nvn_prog_compact, 1, memory_order_relaxed);
    }
    if (old) mtl_prog_retire(old);
}
// The control section's bytes in the key and the code area's length. NVN: +0x704 is the code area's length; +0x20 holds the section's own length: sections of at least
// 0x880 bytes (all of Mario's, Engage's, Dread's and 13 Sentinels') use the first 0x880; SDK 10's 3D World has 0x850-byte ones followed by other data, so only their own
// length is used (shader_key.py ctl_len). NVN2 (Switch 2, version 0xc9 at +4): the code area's length at +0x44; the key takes the first 0x48 bytes (through the shader's
// own hash at +0x20 and the code lengths), +0x30 hashed as zero: Donkey Kong Bananza's BNSH files hold the section's length there (0xd8, 0xd0 in effects), agl's BAHS 0, also in memory
void nvn_ctl_lens(const void *control, uint32_t *nctl, uint32_t *ncode) {
    const uint8_t *c = control; uint32_t own;
    if (ctl_version(c) == 0xc9) { memcpy(ncode, c + 0x44, 4); *nctl = NVN2_KEY_CTL; return; }
    memcpy(ncode, c + 0x704, 4);
    memcpy(&own, c + 0x20, 4);
    *nctl = own >= 0x760 && own < 0x880 ? own : 0x880;
}
// Snapshot the prefixes used by the key and translator. Six Maxwell controls total at most 0x3300 bytes.
// Packed storage available at the image table after the aligned rows
// preceding it. The translated driver table has an independent upper bound.
static nvn_compute_tail nvn_compute_layout(const uint8_t *c, uint32_t n) {
    if (!c || n != NVN2_CAPTURE_SIZE || c[0x56] != 5) return (nvn_compute_tail){0};
    uint32_t minor;
    memcpy(&minor, c + 8, sizeof minor);
    if (minor > 20) return (nvn_compute_tail){0};
    unsigned base = 16 + ((4u * c[0xa9] + 15) & ~15u) + ((4u * c[0xaa] + 15) & ~15u) +
                    16u * (c[0xb1] + c[0xb2]) + 8u * (c[0xb3] + c[0xb4] + c[0xb5]);
    unsigned bytes = c[0xba] | (unsigned)c[0xbb] << 8;
    unsigned room = bytes > base ? bytes - base : 0;
    return (nvn_compute_tail){1, c[0xb6], c[0xb7], minor >= 3 && c[0xd0],
                              !!c[0xb4], (uint8_t)room, (uint8_t)(room >> 8)};
}
// NVN2 keeps the transform feedback layout outside the control section's fixed part: +0x54 is the number of buffers, +0xc4 the table's distance from the section's start. The table: u32 1,
// then for n buffers u16 strides, u8 streams, u8 output counts, and for each buffer its outputs' locations, first components and component counts, a byte each (Metroid Prime 4's sdk+0x5c05d0)
static uint32_t nvn2_tf_table(const uint8_t *c, const uint8_t **table) {
    unsigned n = c[0x54]; uint32_t at, version;
    memcpy(&at, c + 0xc4, 4);
    if (!n || n > 4 || at < 0xc8 || at > 0x1000) return 0;
    memcpy(&version, c + at, 4);
    if (version != 1) return 0;
    *table = c + at;
    uint32_t size = 4 + 4 * n;
    for (unsigned i = 0; i < n; i++) size += 3u * c[at + 4 + 3 * n + i];
    return size;
}
prog_keys_t *nvn_pk_capture(int n, const NVNshaderData *sd) {
    uint16_t off[7] = {0}, tf[7] = {0}; const uint8_t *table[6] = {0};
    for (int i = 0; i < n; i++) {
        uint32_t ver = sd[i].control ? ctl_version(sd[i].control) : 0, size = 0, ncode;
        if (ver == 0xc9) size = NVN2_CAPTURE_SIZE;
        else if (ver == 1) nvn_ctl_lens(sd[i].control, &size, &ncode);
        off[i + 1] = off[i] + size;
        tf[i + 1] = tf[i] + (ver == 0xc9 ? nvn2_tf_table(sd[i].control, &table[i]) : 0);
    }
    prog_keys_t *k = calloc(1, sizeof *k + off[n] + tf[n]);
    if (!k) return NULL;
    memcpy(k->off, off, sizeof off);
    for (int i = 0; i <= n; i++) k->tf[i] = off[n] + tf[i];
    for (int i = 0; i < n; i++) if (tf[i + 1] > tf[i]) memcpy(k->ctl + k->tf[i], table[i], tf[i + 1] - tf[i]);
    for (int i = 0; i < n; i++) {
        unsigned size = off[i + 1] - off[i];
        if (!size) continue;
        if (size == NVN2_CAPTURE_SIZE) {
            // Effect controls can end at 0xd0. Preserve the fixed snapshot stride
            // expected by the translator and leave its last eight bytes zero.
            uint32_t own;
            memcpy(&own, (const uint8_t *)sd[i].control + 0x30, sizeof own);
            if (own == 0xd0) size = own;
        }
        memcpy(k->ctl + off[i], sd[i].control, size);
        if (!k->tail.tag) k->tail = nvn_compute_layout(k->ctl + off[i], off[i + 1] - off[i]);
    }
    return k;
}
int prog_key(const prog_t *p, unsigned st, uint8_t key[8]) {
    if (st >= p->nstage || st >= 6) return 0;
    prog_keys_t *k = pk_get(p, 1);
    if (!k) { memset(key, 0, 8); return 0; }
    if (!(k->ok >> st & 1)) {
        const prog_copy *c = copy_of(p);
        if (c && !atomic_load(&c->live)) { memset(key, 0, 8); return 0; }   // the program is gone, and with it perhaps its code
        NVNshaderData sd = p->sd[st];
        if (k->off[st + 1] > k->off[st]) sd.control = k->ctl + k->off[st];
        keys_hash(&sd, k->key[st]);
        k->ok |= (uint8_t)(1u << st);
    }
    memcpy(key, k->key[st], 8);
    return 1;
}
const uint8_t *nvn_prog_ctl(const prog_t *p, unsigned st, uint32_t *size) {
    prog_keys_t *k = st < p->nstage && st < 6 ? pk_get(p, 0) : NULL;
    *size = k && k->off[st + 1] > k->off[st] ? k->off[st + 1] - k->off[st] : 0;   // (a table read while SetShaders changes the stage count: past its stages off is 0)
    return *size ? k->ctl + k->off[st] : NULL;
}
const uint8_t *nvn_prog_tf(const prog_t *p, unsigned st, uint32_t *size) {
    prog_keys_t *k = st < p->nstage && st < 6 ? pk_get(p, 0) : NULL;
    *size = k && k->tf[st + 1] > k->tf[st] ? k->tf[st + 1] - k->tf[st] : 0;
    return *size ? k->ctl + k->tf[st] : NULL;
}
// Read the saved stage while holding the publication lock. SetShaders can replace the
// table and release its predecessor, and the original control need no longer exist.
unsigned nvn_program_stage_query(const NVNprogram *p, unsigned stage) {
    unsigned result = 0;
    pthread_mutex_lock(&nvn_pk_mu);
    const prog_keys_t *k = nvn_pk ? plat_ptrmap_get(nvn_pk, p) : NULL;
    for (unsigned i = 0; k && i < 6; i++) {
        if (k->off[i + 1] - k->off[i] != NVN2_CAPTURE_SIZE) continue;
        const uint8_t *c = k->ctl + k->off[i];
        if (c[0x56] != stage) continue;
        if (stage == 1) {
            // The fragment limit takes priority over the override.
            result = c[0x5f] ? 24 : c[0x60] ? 6 : 32;
        } else if (c[0xa8] == 1) {
            // The device layout starts at 0xa8. Its 16-bit size at +0x12 excludes the prefix.
            unsigned payload = c[0xba] | ((unsigned)c[0xbb] << 8);
            result = (payload + 0x130u + 255u) & ~255u;
        }
        break;
    }
    pthread_mutex_unlock(&nvn_pk_mu);
    return result;
}
// A stage's key only if nvnProgramSetShaders computed it (its code was in a pool): prog_key would hash it now, and a code area filled in later would then keep a wrong key
int nvn_prog_key_ready(const prog_t *p, unsigned st, uint8_t key[8]) { prog_keys_t *k = st < 6 && st < p->nstage ? pk_get(p, 0) : NULL; if (!k || !(k->ok >> st & 1)) return 0; memcpy(key, k->key[st], 8); return 1; }
// The Android frame replayer (vka_replay.c): a captured program's stage keys (its shader data is not in the capture)
nvn_compute_tail nvn_prog_compute_tail(const prog_t *p) {
    const prog_keys_t *k = pk_get(p, 0);
    return k ? k->tail : (nvn_compute_tail){0};
}
int nvn_prog_restore_keys(const prog_t *p, const uint8_t key[6][8], uint8_t ok, const uint8_t layout[7]) {
    nvn_compute_tail tail = {0};
    if (layout && !layout[0] && memcmp(layout, &tail, sizeof tail)) return 0;
    if (layout && layout[0]) {
        memcpy(&tail, layout, sizeof tail);
        if (tail.tag != 1 || tail.message > 1 || tail.separate > 1) return 0;
    }
    prog_keys_t *k = calloc(1, sizeof *k);
    if (!k) return 0;
    memcpy(k->key, key, sizeof k->key);
    k->ok = ok;
    k->tail = tail;
    nvn_pk_publish(p, k);
    return 1;
}
void nvn_prog_keys_set(const prog_t *p, const uint8_t key[6][8], uint8_t ok) {
    nvn_prog_restore_keys(p, key, ok, NULL);
}
