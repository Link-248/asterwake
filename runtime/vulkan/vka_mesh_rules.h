// Mesh look-ahead decisions for the replay.
#pragma once

// A task or mesh shader whose compute may run before draws that came before a game barrier in the pass: it writes no memory (those draws may read what it overwrites)
// and samples no texture or image (one may be what they draw into). Earlier mesh writes stop look-ahead at the barrier. A graphics write drops entries past the
// next barrier at the draw site, even if the pass ends early. 378 of OoT's 495 mesh shaders bind neither
static int memu_hoistable(const vka_shader *s) {
    if (!s || !s->e || !s->b) return 1;
    for (unsigned i = 0; i < s->e->bind_count; i++) switch (s->b[i].kind) {
        case DMSH_VK_KIND_SBUF: case DMSH_VK_KIND_SBUF_UBO: if (s->b[i].flags & DMSH_VK_BF_RW) return 0; break;
        case DMSH_VK_KIND_TEX: case DMSH_VK_KIND_TBUF: case DMSH_VK_KIND_IMG: case DMSH_VK_KIND_IMG_UBO:
        case DMSH_VK_KIND_TEX_UBO: case DMSH_VK_KIND_TEX_C2A: case DMSH_VK_KIND_TEX_POOL:
        case DMSH_VK_KIND_GMEM_LOG: case DMSH_VK_KIND_UNKNOWN: return 0;
        default: break;
    }
    return 1;
}
// A task or mesh shader whose compute may run for a draw a render condition may skip: it writes no memory (storage buffers bound read-write, images, the guest memory
// log, bindings of unknown kind count as writes). Sampling is fine: the draw's compute reads what the draw would have read at the same point of the replay
static int memu_writeless(const vka_shader *s) {
    if (!s || !s->e || !s->b) return 1;
    for (unsigned i = 0; i < s->e->bind_count; i++) switch (s->b[i].kind) {
        case DMSH_VK_KIND_SBUF: case DMSH_VK_KIND_SBUF_UBO: if (s->b[i].flags & DMSH_VK_BF_RW) return 0; break;
        case DMSH_VK_KIND_IMG: case DMSH_VK_KIND_IMG_UBO: case DMSH_VK_KIND_GMEM_LOG: case DMSH_VK_KIND_UNKNOWN: return 0;
        default: break;
    }
    return 1;
}

// The caller commits writes only if it successfully prepares the entry.
static inline __attribute__((always_inline)) int memu_can_add(const vka_shader *ts, const vka_shader *ms,
                                                             int res, int bars, int cond, int prior, int *writes) {
    // Indirect counts are copied before any task or mesh dispatch in the batch. A consumer after a game barrier
    // must wait for earlier shader writes, even if its own shaders only read. The draw site sees a replacement VS.
    if (bars > 0 && (prior || !res || !memu_hoistable(ts) || !memu_hoistable(ms))) return 0;
    // Hoistable shaders are already known to be read-only.
    *writes = !bars && res && (cond || !prior) && (!memu_writeless(ts) || !memu_writeless(ms));
    if (cond && (!res || *writes)) return -1;
    return 1;
}

static inline void indirect_mesh_writer(int writes) {
    if (writes) vka_ind_writer();   // a later quad draw can read the result
}
