// Client-side audio libraries send a complete renderer configuration each update.
// Only the wave queue, decoder/filter histories and playback counters persist between them.
#include "audren_service.h"
#include "audren_fx.h"
#include "audren_pitch.h"
#include <math.h>
#include <time.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

enum { REV1 = 0x31564552, REV4 = 0x34564552, NO_MIX = 0x7fffffff,
       LANES = 24, CHANNELS = 6, WAVES = 4, FRAME = 240, BLOCKS = PLAT_APPLE ? 4 : 8,
       KERNEL_OUT_OF_RESOURCE = 0xce01 };
typedef struct {
    uint32_t rate, samples, buffers, submixes, voices, sinks, effects, perf;
    uint8_t voice_drop, pad[3];
    uint32_t splitters, destinations, mode, revision;
} renderer_param;
typedef struct {
    uint32_t revision, behavior, pools, voices, resources, effects, mixes, sinks, perf, splitter, reserved[5], total;
} update_header;
typedef struct { uint64_t addr, size; uint32_t state, pad[3]; } pool_in;
typedef struct { uint32_t id; float gain[LANES]; uint8_t used, pad[11]; } resource_in;
typedef struct { uint8_t on, pad; int16_t k[5]; } biquad;
typedef struct {
    uint64_t addr, size;
    int32_t start, end;
    uint8_t loop, eos, sent, pad[5];
    uint64_t context, context_size, reserved;
} wave_in;
typedef struct {
    uint32_t id, node;
    uint8_t fresh, used, play, format;
    uint32_t rate, priority, order, channels;
    float pitch, volume;
    biquad filters[2];
    uint32_t count;
    uint16_t head, pad;
    uint32_t reserved;
    uint64_t coef, coef_size;
    uint32_t dest, splitter;
    wave_in wave[WAVES];
    uint32_t resource[CHANNELS], tail[6];
} voice_in;
typedef struct {
    float volume;
    uint32_t rate, count;
    uint8_t used, pad[3];
    uint32_t id, reserved[4];
    float gain[LANES][LANES];
    uint32_t dest, splitter, tail;
} mix_in;
typedef struct {
    uint8_t type, fresh, enabled, pad;
    uint32_t mix;
    uint64_t work, work_size;
    uint32_t order, node;
    uint8_t source[LANES], dest[LANES];
    float gain[LANES];
    uint32_t count, tail[3];
} effect_in;
typedef struct {
    uint8_t type, used, reserved[30];
    char name[256];
    uint32_t count;
    uint8_t lane[CHANNELS], pad, custom;
    float downmix[4];
    uint8_t tail[4];
} sink_in;
_Static_assert(sizeof(renderer_param) == 0x34 && sizeof(update_header) == 0x40, "renderer header layout");
_Static_assert(sizeof(pool_in) == 0x20 && sizeof(resource_in) == 0x70, "renderer resource layout");
_Static_assert(sizeof(voice_in) == 0x170 && sizeof(wave_in) == 0x38, "renderer voice layout");
_Static_assert(sizeof(effect_in) == 0xc0, "renderer effect layout");
_Static_assert(sizeof(mix_in) == 0x930 && sizeof(sink_in) == 0x140, "renderer mix layout");

typedef struct {
    update_header *header;
    uint8_t *behavior;
    pool_in *pool;
    resource_in *resource;
    voice_in *voice;
    effect_in *effect;
    mix_in *mix;
    sink_in *sink;
    int16_t mix_index[256], resource_index[1024];
    unsigned offset[256], order[256], nmix;
    // Effects chained by processing order on each mix. Zero is the end of a chain.
    unsigned first_effect[256], next_effect[256];
} render_config;

// Own just the playable slice of each submitted wave. The audio thread never dereferences
// guest addresses, including after a pool detach or a failed subsequent update.
typedef struct {
    size_t bytes;
    uint32_t length, skip;
    uint8_t loop, eos, has_context, midstream;
    int16_t context[3];
    uint8_t data[];
} wave;
typedef struct {
    wave *queue[WAVES];
    unsigned head;
    int looping;
    uint32_t consumed;
    uint64_t played;
    unsigned at;                      // the next sample of the slice
    uint32_t fraction;                // Q15, how far the pitch filter stands past the first of its four samples
    int16_t taps[CHANNELS][4];        // those four, the oldest first
    int next;                         // ADPCM samples decoded in this slice
    int16_t h1, h2, coef[16], loop_h1, loop_h2;
    float history[2][CHANNELS][4];
    // The console slides from the last frame's volumes to this one's, and lets a voice that is stopped fade out from its last sample
    float volume, gain[CHANNELS][LANES], last[CHANNELS][LANES];
    uint8_t begun;                    // a new voice starts at its volumes
} voice_state;
typedef struct { void *next, *ptr; uint64_t cap, size; void *tag; } pcm_block;   // hle_audio.c's gbuf (nn::audio::AudioOutBuffer): the output reads the blocks as these
struct aud_renderer {
    renderer_param p;
    update_header input, output;
    render_config config[2], *active, *next;
    voice_state *voice;
    wave **pending;
    int16_t (*coef)[16];
    uint8_t *status;
    float (*mix)[FRAME], last[2], *depop;
    fx_state *fx[256];
    uint32_t fx_shape[256];
    size_t wave_bytes;
    uint32_t read_event, write_event, limit;
    pthread_mutex_t lock;
    pthread_t thread;
    _Atomic int open, started;
};
static unsigned renderers;            // service commands and closes are serialized by the session table

void *dm_pcmout_open(int channels);
void dm_pcmout_close(void *out);
void dm_pcmout_start(void *out);
int dm_pcmout_append(void *out, void *block);
void dm_host_helper_qos(plat_qos_t q);   // hle_thread.c
void *dm_pcmout_released(void *out);
void dm_pcmout_wait(void *out, int ms);
int svc_thread(int num, uint64_t *regs);

static void event_svc(int cmd, uint32_t handle) {
    uint64_t regs[32] = {handle};
    svc_thread(cmd, regs);
}
void aud_service_close_event(uint32_t handle) { event_svc(0x16, handle); }
static int buffer_fits(aud_buffer b, uint64_t n) {
    return b.addr && b.size >= n && b.size <= UINTPTR_MAX - b.addr;
}
static Result write_buffer(aud_buffer b, const void *src, size_t n) {
    if (!buffer_fits(b, n)) return AUD_BAD_ADDRESS;
    return dm_guest_write_checked(b.addr, src, n) ? AUD_BAD_ADDRESS : RES_OK;
}
static Result parameter(const aud_request *req, renderer_param *p, uint64_t *work) {
    if (req->size < sizeof *p) return AUD_FAILED;
    memcpy(p, req->raw, sizeof *p);
    if ((p->revision & 0xffffff) != (REV1 & 0xffffff) || p->revision < REV1 || p->revision > REV4 ||
        p->splitters || p->destinations || p->mode) {
        fprintf(stderr, "[dm] audren:u refused: revision %#x, %u splitters, %u destinations, mode %u\n", p->revision, p->splitters, p->destinations, p->mode);
        return AUD_UNSUPPORTED;
    }
    if ((p->rate != 48000 && p->rate != 32000) || p->samples != p->rate / 200 ||
        !p->voices || p->voices > 1024 || !p->buffers || p->buffers > 256 ||
        p->submixes >= 256 || !p->sinks || p->sinks > 256 || p->effects > 256 || p->perf > 256) return AUD_FAILED;
    // The public SDK structure has separate device and execution-mode fields.
    uint32_t sdk[16] = {0};
    memcpy(sdk, p, 0x2c);
    sdk[0x34/4] = p->revision;
    *work = ar_service_work_size((const uint8_t *)sdk);
    return RES_OK;
}
static void layout(aud_renderer *r) {
    const renderer_param *p = &r->p;
    unsigned pools = 4 * p->voices + p->effects;
    r->input = (update_header){p->revision, 0x10, pools * sizeof(pool_in), p->voices * sizeof(voice_in),
        p->voices * sizeof(resource_in), p->effects * sizeof(effect_in), (1 + p->submixes) * sizeof(mix_in), p->sinks * sizeof(sink_in), 0x10};
    r->output = (update_header){p->revision, 0xb0, pools * 16, p->voices * 16, 0, p->effects * 16, 0, p->sinks * 32, 16};
    update_header *h = &r->input;
    h->total = sizeof *h + h->behavior + h->pools + h->resources + h->voices + h->effects + h->mixes + h->sinks + h->perf;
    h = &r->output;
    h->total = sizeof *h + h->pools + h->voices + h->effects + h->sinks + h->perf + h->behavior;
}
static int config_alloc(render_config *c, const update_header *h) {
    c->header = calloc(1, h->total);
    if (!c->header) return 0;
    c->behavior = (uint8_t *)(c->header + 1);
    c->pool = (void *)(c->behavior + h->behavior);
    c->resource = (void *)((uint8_t *)c->pool + h->pools);
    c->voice = (void *)((uint8_t *)c->resource + h->resources);
    c->effect = (void *)((uint8_t *)c->voice + h->voices);
    c->mix = (void *)((uint8_t *)c->effect + h->effects);
    c->sink = (void *)((uint8_t *)c->mix + h->mixes);
    return 1;
}
static int gains_valid(const float *g, unsigned n) {
    for (unsigned i = 0; i < n; i++) if (!isfinite(g[i])) return 0;
    return 1;
}
static Result validate_mix(aud_renderer *r, render_config *c) {
    unsigned nm = r->p.submixes + 1, used = 0, offset = 0, incoming[256] = {0};
    memset(c->mix_index, -1, nm * sizeof *c->mix_index);
    for (unsigned i = 0; i < nm; i++) {
        const mix_in *m = &c->mix[i];
        if (!m->used) continue;
        if (m->id >= nm || c->mix_index[m->id] >= 0) return AUD_BAD_GRAPH;
        c->mix_index[m->id] = (int16_t)i;
    }
    for (unsigned i = 0; i < nm; i++) {
        const mix_in *m = &c->mix[i];
        if (!m->used) continue;
        if (m->count > LANES || offset + m->count > r->p.buffers ||
            !isfinite(m->volume)) return AUD_BAD_UPDATE;
        if (m->rate != r->p.rate) return AUD_UNSUPPORTED;
        c->offset[i] = offset;
        offset += m->count;
        used++;
        if (!m->id || m->dest == NO_MIX) continue;
        if (m->dest >= nm || c->mix_index[m->dest] < 0) return AUD_BAD_GRAPH;
        const mix_in *d = &c->mix[c->mix_index[m->dest]];
        if (d->count > LANES) return AUD_BAD_UPDATE;
        for (unsigned j = 0; j < m->count; j++) if (!gains_valid(m->gain[j], d->count)) return AUD_BAD_UPDATE;
        incoming[c->mix_index[m->dest]]++;
    }
    c->nmix = 0;
    for (unsigned i = 0; i < nm; i++) if (c->mix[i].used && !incoming[i]) c->order[c->nmix++] = i;
    for (unsigned k = 0; k < c->nmix; k++) {
        unsigned i = c->order[k], d = c->mix[i].dest;
        if (c->mix[i].id && d != NO_MIX) {
            unsigned dest = c->mix_index[d];
            if (!--incoming[dest]) c->order[c->nmix++] = dest;
        }
    }
    if (c->nmix != used) return AUD_BAD_GRAPH;
    for (unsigned i = 0; i < r->p.sinks; i++) {
        const sink_in *s = &c->sink[i];
        if (!s->used) continue;
        if (s->type != 1) return AUD_UNSUPPORTED;
        if (s->count > CHANNELS || (s->custom && !gains_valid(s->downmix, 4))) return AUD_BAD_UPDATE;
        for (unsigned j = 0; j < s->count; j++)
            if (c->mix_index[0] < 0 || s->lane[j] >= c->mix[c->mix_index[0]].count) return AUD_BAD_UPDATE;
    }
    return RES_OK;
}
static void wave_free(aud_renderer *r, wave **slot) {
    if (*slot) { r->wave_bytes -= (*slot)->bytes; free(*slot); *slot = NULL; }
}
static int sample_range(const aud_renderer *r, aud_buffer b, size_t used) {
    if (!buffer_fits(b, used)) return 0;
    const render_config *c = r->next;
    if (c->behavior[8] & 1) return 1;  // client permits mapping waves without an attached pool
    for (unsigned i = 0; i < r->input.pools / sizeof(pool_in); i++) {
        const pool_in *p = &c->pool[i];
        if ((p->state == 4 || p->state == 5) && b.size <= p->size &&
            b.addr >= p->addr && b.addr - p->addr <= p->size - b.size) return 1;
    }
    return 0;
}
static Result load_wave(aud_renderer *r, const voice_in *v, const wave_in *in, wave **slot) {
    if (in->start < 0 || in->end <= in->start) return AUD_BAD_UPDATE;
    uint64_t start = (unsigned)in->start, end = (unsigned)in->end;
    uint64_t stride = 2 * v->channels;
    uint64_t first = v->format == 6 ? start / 14 * 8 : start * stride;
    uint64_t after = v->format == 6 ? (end + 13) / 14 * 8 : end * stride;
    if (!sample_range(r, (aud_buffer){in->addr, in->size}, after)) return AUD_BAD_ADDRESS;
    size_t bytes = after - first;
    // Bound private copies across all live and incoming buffers before allocating.
    if (bytes > (128u << 20) - r->wave_bytes) return AUD_FAILED;
    wave *w = calloc(1, sizeof *w + bytes);
    if (!w) return AUD_FAILED;
    *slot = w;
    w->bytes = bytes;
    r->wave_bytes += bytes;
    if (dm_guest_read_checked(in->addr + first, w->data, bytes)) return AUD_BAD_ADDRESS;
    w->length = end - start;
    w->loop = in->loop; w->eos = in->eos;
    if (v->format == 6) {
        w->skip = start % 14; w->midstream = start > 0;
        for (size_t i = 0; i < bytes; i += 8) if ((w->data[i] >> 4) >= 8) return AUD_BAD_UPDATE;
        if (in->context || in->context_size) {
            if (!sample_range(r, (aud_buffer){in->context, in->context_size}, 6) ||
                dm_guest_read_checked(in->context, w->context, 6)) return AUD_BAD_ADDRESS;
            if ((uint16_t)w->context[0] > 0x7f) return AUD_BAD_UPDATE;
            w->has_context = 1;
        }
    }
    return RES_OK;
}
static Result stage_voice(aud_renderer *r, unsigned i) {
    const voice_in *v = &r->next->voice[i], *old = &r->active->voice[i];
    if (!v->used) return RES_OK;
    if (v->format != 2 && v->format != 6) return AUD_UNSUPPORTED;
    if (!v->channels || v->channels > CHANNELS || (v->format == 6 && v->channels != 1) ||
        v->count > WAVES || v->head >= WAVES || v->play > 2 || !v->rate || v->rate > 384000 ||
        !isfinite(v->pitch) || v->pitch < 0 || v->pitch > 16 || !isfinite(v->volume)) return AUD_BAD_UPDATE;
    if (old->used && !v->fresh && (v->channels != old->channels || v->format != old->format)) return AUD_BAD_UPDATE;
    if (v->dest != NO_MIX && (v->dest > r->p.submixes || r->next->mix_index[v->dest] < 0)) return AUD_BAD_GRAPH;
    for (unsigned j = 0; j < v->channels; j++) if (v->resource[j] >= r->p.voices) return AUD_BAD_UPDATE;
    if (v->format == 6 && (v->coef || v->coef_size) &&
        (v->fresh || !old->used || v->coef != old->coef || v->coef_size != old->coef_size)) {
        if (!sample_range(r, (aud_buffer){v->coef, v->coef_size}, 32) || dm_guest_read_checked(v->coef, r->coef[i], 32)) return AUD_BAD_ADDRESS;
    } else memcpy(r->coef[i], r->voice[i].coef, 32);
    for (unsigned n = 0; n < v->count; n++) {
        unsigned k = (v->head + n) % WAVES;
        const wave_in *w = &v->wave[k];
        if (w->sent || (!w->addr && !w->size && !w->end)) continue;
        if (v->format == 6 && (!v->coef || v->coef_size < 32)) return AUD_BAD_ADDRESS;
        if (!v->fresh && r->voice[i].queue[k]) return AUD_BAD_UPDATE;
        Result rc = load_wave(r, v, w, &r->pending[i * WAVES + k]);
        if (rc) return rc;
    }
    return RES_OK;
}
// Where an effect takes its sound from and leaves it, in the order its code expects: the console hands the echo of a six-channel mix centre and bass before the rear pair
static unsigned effect_lanes(const effect_in *e, uint8_t *in, uint8_t *out) {
    static const uint8_t rear_last[FX_CH] = {0, 1, 4, 5, 2, 3};
    const void *p = e->source;
    if (e->type == FX_AUX) { const fx_aux_in *a = p; memcpy(in, a->in, LANES); memcpy(out, a->out, LANES); return a->channels; }
    unsigned n = e->type == FX_BIQUAD ? ((const fx_biquad_in *)p)->channels : ((const fx_io *)p)->channels;
    for (unsigned k = 0; k < n && k < FX_CH; k++) {
        unsigned from = e->type == FX_DELAY && n == FX_CH ? rear_last[k] : k;
        in[k] = ((const fx_io *)p)->in[from]; out[k] = ((const fx_io *)p)->out[from];
    }
    return n;
}
static int effect_fits(const render_config *c, unsigned submixes, const effect_in *e) {
    uint8_t in[LANES], out[LANES];
    if (e->mix > submixes || c->mix_index[e->mix] < 0 || !fx_valid(e->type, e->source)) return 0;
    unsigned n = effect_lanes(e, in, out), count = c->mix[c->mix_index[e->mix]].count;
    for (unsigned k = 0; k < n; k++) if (in[k] >= count || out[k] >= count) return 0;
    return 1;
}
// Echo and reverb keep their delay lines here. The console uses the memory the game hands over for that; nothing else reads it.
static void commit_effect(aud_renderer *r, unsigned i) {
    const effect_in *e = &r->next->effect[i];
    const void *p = e->source;
    int type = e->type >= FX_DELAY && e->type <= FX_BIQUAD && effect_fits(r->next, r->p.submixes, e) ? e->type : 0;
    uint32_t shape = type == FX_DELAY ? ((const fx_delay_in *)p)->io.channels << 16 | ((const fx_delay_in *)p)->max_ms : 0;
    if (r->fx[i] && (!type || r->fx[i]->type != type || r->fx_shape[i] != shape)) { free(r->fx[i]); r->fx[i] = NULL; }
    if (!type) return;
    if (!r->fx[i]) {
        r->fx[i] = fx_new(type, p, r->p.rate / 1000);
        r->fx_shape[i] = shape;
    } else if (e->fresh) r->fx[i]->status = FX_INIT;
    else if (r->fx[i]->status == FX_KEEP) {
        uint8_t status = type == FX_DELAY ? ((const fx_delay_in *)p)->status : type == FX_REVERB ? ((const fx_reverb_in *)p)->status
            : type == FX_I3DL2 ? ((const fx_i3dl2_in *)p)->status : ((const fx_biquad_in *)p)->status;
        r->fx[i]->status = status < FX_KEEP ? status : FX_KEEP;
    }
}
static Result stage_update(aud_renderer *r) {
    render_config *c = r->next;
    // Fixed section sizes come from the negotiated counts. Check all of them before
    // interpreting a record, including sections the client allocated but left idle.
    if (memcmp(c->header, &r->input, offsetof(update_header, reserved)) || c->header->total != r->input.total ||
        memcmp(c->behavior, &r->p.revision, 4)) return AUD_BAD_UPDATE;
    Result rc = validate_mix(r, c);
    if (rc) return rc;
    uint8_t *status = r->status + sizeof(update_header);
    for (unsigned i = 0; i < r->input.pools / sizeof(pool_in); i++, status += 16) {
        pool_in *p = &c->pool[i];
        if (p->state > 6) return AUD_BAD_UPDATE;
        if (!p->state) { *p = r->active->pool[i]; memset(status, 0, 4); continue; }
        if ((p->state == 4 || p->state == 5) && (!p->size || !buffer_fits((aud_buffer){p->addr, p->size}, 1))) return AUD_BAD_ADDRESS;
        uint32_t state = p->state == 4 ? 5 : p->state == 2 ? 3 : 0;
        memcpy(status, &state, 4);
        if (state) p->state = state;
    }
    memset(c->resource_index, -1, r->p.voices * sizeof *c->resource_index);
    for (unsigned i = 0; i < r->p.voices; i++, status += 16) {
        resource_in *res = &c->resource[i];
        if (res->used) {
            if (res->id >= r->p.voices || c->resource_index[res->id] >= 0 || !gains_valid(res->gain, LANES)) return AUD_BAD_UPDATE;
            c->resource_index[res->id] = (int16_t)i;
        }
        rc = stage_voice(r, i);
        if (rc) return rc;
        voice_in *v = &c->voice[i];
        voice_state *s = &r->voice[i];
        uint64_t played = 0;
        uint32_t consumed = 0;
        if (v->used) {
            if (!v->fresh) { played = s->played; consumed = s->consumed; }
            if (v->play == 1) {
                played = 0;
                for (unsigned k = 0; k < WAVES; k++)
                    consumed += !!(r->pending[i * WAVES + k] || (!v->fresh && s->queue[k]));
            }
        }
        memcpy(status, &played, 8);
        memcpy(status + 8, &consumed, 4);
    }
    // Per-effect failures are returned in the behavior error list. The remaining
    // voices and mixes can still be installed and the client can disable that effect.
    uint8_t *behavior = r->status + r->output.total - r->output.behavior;
    memset(behavior, 0, r->output.behavior);
    unsigned errors = 0;
    memset(c->first_effect, 0, sizeof c->first_effect);
    for (unsigned i = 0; i < r->p.effects; i++, status += 16) {
        const effect_in *e = &c->effect[i];
        status[0] = !e->type ? 0 : e->enabled ? 3 : 4;
        if (!e->type || (e->type == FX_MIX && !e->enabled)) continue;   // the others pass the sound on when they are off
        if (e->type > FX_BIQUAD || (e->type != FX_MIX && !effect_fits(c, r->p.submixes, e))) {
            uint32_t code = e->type > FX_BIQUAD ? AUD_UNSUPPORTED : AUD_BAD_UPDATE;
            if (e->enabled && errors < 10) memcpy(behavior + 16 * errors++, &code, sizeof code);
            status[0] = 4;
            continue;
        }
        if (e->mix > r->p.submixes || c->mix_index[e->mix] < 0 || (e->type == FX_MIX && e->count > LANES)) return AUD_BAD_UPDATE;
        unsigned count = c->mix[c->mix_index[e->mix]].count;
        for (unsigned k = 0; e->type == FX_MIX && k < e->count; k++)
            if (e->source[k] >= count || e->dest[k] >= count || !isfinite(e->gain[k])) return AUD_BAD_UPDATE;
        unsigned *link = &c->first_effect[e->mix];
        while (*link && c->effect[*link-1].order <= e->order) link = &c->next_effect[*link-1];
        c->next_effect[i] = *link;
        *link = i+1;
    }
    memcpy(behavior + 0xa0, &errors, 4);
    return RES_OK;
}
static void commit_voice(aud_renderer *r, unsigned i) {
    voice_in *v = &r->next->voice[i];
    voice_state *s = &r->voice[i];
    if (!v->used || v->fresh || !r->active->voice[i].used) {
        for (unsigned k = 0; k < WAVES; k++) wave_free(r, &s->queue[k]);
        memset(s, 0, sizeof *s);
        if (!v->used) return;
        s->head = v->head;
    }
    memcpy(s->coef, r->coef[i], sizeof s->coef);
    for (unsigned f = 0; f < 2; f++)
        if (!v->filters[f].on) memset(s->history[f], 0, sizeof s->history[f]);
    for (unsigned k = 0; k < WAVES; k++) {
        wave **w = &r->pending[i * WAVES + k];
        if (*w) { s->queue[k] = *w; *w = NULL; }
        if (s->queue[k] && v->play == 1) { wave_free(r, &s->queue[k]); s->consumed++; }
    }
    if (v->play == 1) { s->at = 0; s->fraction = 0; memset(s->taps, 0, sizeof s->taps); s->next = s->looping = 0; s->played = 0; s->h1 = s->h2 = 0; }
    else if (!s->queue[s->head]) {
        // A stopped voice may have returned several slots at once. Resume at the
        // first submitted buffer in the client's ring order.
        for (unsigned n = 0; n < WAVES; n++) {
            unsigned k = (v->head + n) % WAVES;
            if (s->queue[k]) { s->head = k; break; }
        }
    }
}
static Result request_update(aud_renderer *r, const aud_request *req) {
    dm_host_helper_qos(PLAT_QOS_USER_INITIATED);   // the game's thread that feeds the sound
    if (!buffer_fits(req->input, r->input.total) || !buffer_fits(req->output, r->output.total)) return AUD_BAD_UPDATE;
    if (dm_guest_read_checked(req->input.addr, r->next->header, r->input.total)) return AUD_BAD_ADDRESS;
    pthread_mutex_lock(&r->lock);
    Result rc = stage_update(r);
    if (!rc) rc = write_buffer(req->output, r->status, r->output.total);
    if (!rc) {
        for (unsigned i = 0; i < r->p.voices; i++) commit_voice(r, i);
        for (unsigned i = 0; i < r->p.effects; i++) commit_effect(r, i);
        // Rotate the wire buffers and their precomputed routing tables.
        render_config *tmp = r->active; r->active = r->next; r->next = tmp;
    } else {
        for (unsigned i = 0; i < r->p.voices * WAVES; i++) wave_free(r, &r->pending[i]);
    }
    pthread_mutex_unlock(&r->lock);
    return rc;
}

// Batch ADPCM decoder: decodes `count` samples starting at w->skip + s->at directly into dst,
// hoisting per-frame header/scale/coef lookups outside the 14-sample inner loop (zero per-sample /14 or %14).
static void adpcm_decode_batch(voice_state *s, const wave *w, int16_t *dst, unsigned count) {
    int context = w->has_context && (s->looping || w->midstream);
    int16_t h1 = s->h1, h2 = s->h2;
    unsigned ix = (unsigned)s->next;
    if (!ix) {
        if (context) {
            h1 = w->context[1]; h2 = w->context[2];
            ix = w->skip;
        }
        s->loop_h1 = h1; s->loop_h2 = h2;
    }
    unsigned start_ix = w->skip + s->at;
    unsigned end_ix = start_ix + count;
    unsigned frame_idx = ix / 14;
    unsigned k = ix % 14;
    while (ix < end_ix) {
        const uint8_t *frame = w->data + (size_t)frame_idx * 8;
        uint8_t hdr = (context && frame_idx == 0) ? (uint8_t)w->context[0] : frame[0];
        int64_t scale = (int64_t)(1 << (hdr & 15)) * 2048;
        const int16_t *coef = &s->coef[2 * (hdr >> 4)];
        int64_t c0 = coef[0], c1 = coef[1];
        unsigned frame_end = (frame_idx + 1) * 14;
        unsigned stop_k = end_ix < frame_end ? (end_ix - frame_idx * 14) : 14;
        for (; k < stop_k; k++, ix++) {
            int byte = frame[1 + (k >> 1)];
            int nibble = (k & 1) ? (byte & 15) : (byte >> 4);
            if (nibble >= 8) nibble -= 16;
            int64_t x = (int64_t)nibble * scale + 1024 + (int64_t)h1 * c0 + (int64_t)h2 * c1;
            x >>= 11;
            h2 = h1;
            h1 = x < -32768 ? -32768 : x > 32767 ? 32767 : (int16_t)x;
            if (ix >= start_ix) dst[ix - start_ix] = h1;
        }
        k = 0;
        frame_idx++;
    }
    s->h1 = h1; s->h2 = h2; s->next = (int)ix;
}

enum { WIN_BATCH = 512 };
// Bulk-fill `need` source samples into win[ch][4 .. 4 + need - 1] (zero per-sample memmove).
static void fill_samples(aud_renderer *r, const voice_in *v, voice_state *s, int16_t win[CHANNELS][4 + WIN_BATCH], unsigned need) {
    unsigned filled = 0, nch = v->channels;
    while (filled < need) {
        wave *w = s->queue[s->head];
        if (!w) {
            unsigned rem = need - filled;
            for (unsigned ch = 0; ch < nch; ch++) memset(&win[ch][4 + filled], 0, rem * sizeof(int16_t));
            break;
        }
        unsigned avail = w->length - s->at;
        unsigned take = need - filled < avail ? need - filled : avail;
        if (v->format == 6) {
            adpcm_decode_batch(s, w, &win[0][4 + filled], take);
        } else if (nch == 1) {
            memcpy(&win[0][4 + filled], ((const int16_t *)w->data) + s->at, take * sizeof(int16_t));
        } else if (nch == 2) {
            const int16_t *src = ((const int16_t *)w->data) + (size_t)s->at * 2;
            int16_t *d0 = &win[0][4 + filled], *d1 = &win[1][4 + filled];
            unsigned m = 0;
#if defined(__aarch64__)
            for (; m + 16 <= take; m += 16) {
                int16x8x2_t a = vld2q_s16(src + 2 * m);
                int16x8x2_t b = vld2q_s16(src + 2 * (m + 8));
                vst1q_s16(d0 + m, a.val[0]); vst1q_s16(d1 + m, a.val[1]);
                vst1q_s16(d0 + m + 8, b.val[0]); vst1q_s16(d1 + m + 8, b.val[1]);
            }
            for (; m + 8 <= take; m += 8) {
                int16x8x2_t a = vld2q_s16(src + 2 * m);
                vst1q_s16(d0 + m, a.val[0]); vst1q_s16(d1 + m, a.val[1]);
            }
#endif
            for (; m < take; m++) { d0[m] = src[2 * m]; d1[m] = src[2 * m + 1]; }
        } else if (nch == 4) {
            const int16_t *src = ((const int16_t *)w->data) + (size_t)s->at * 4;
            int16_t *d0 = &win[0][4 + filled], *d1 = &win[1][4 + filled];
            int16_t *d2 = &win[2][4 + filled], *d3 = &win[3][4 + filled];
            unsigned m = 0;
#if defined(__aarch64__)
            for (; m + 8 <= take; m += 8) {
                int16x8x4_t a = vld4q_s16(src + 4 * m);
                vst1q_s16(d0 + m, a.val[0]); vst1q_s16(d1 + m, a.val[1]);
                vst1q_s16(d2 + m, a.val[2]); vst1q_s16(d3 + m, a.val[3]);
            }
#endif
            for (; m < take; m++) {
                d0[m] = src[4 * m + 0]; d1[m] = src[4 * m + 1];
                d2[m] = src[4 * m + 2]; d3[m] = src[4 * m + 3];
            }
        } else {
            const int16_t *src = ((const int16_t *)w->data) + (size_t)s->at * nch;
            for (unsigned m = 0; m < take; m++)
                for (unsigned ch = 0; ch < nch; ch++)
                    win[ch][4 + filled + m] = src[m * nch + ch];
        }
        s->played += take;
        s->at += take;
        filled += take;
        if (s->at >= w->length) {
            s->at = 0; s->next = 0;
            s->looping = w->loop;
            if (w->loop) {
                s->h1 = s->loop_h1; s->h2 = s->loop_h2;
            } else {
                if (w->eos) s->played = 0;
                wave_free(r, &s->queue[s->head]);
                s->consumed++;
                s->head = (s->head + 1) % WAVES;
            }
        }
    }
}

// 4-tap polyphase resampling from contiguous window `p` into `dst[0..count-1]`.
// Bit-exact to (float)((int64_t)a[0]*k[0] + a[1]*k[1] + a[2]*k[2] + a[3]*k[3]) / PITCH_ONE:
// max |sum(a[m]*k[m])| <= 32768 * 36000 < 1.2e9 < INT32_MAX, and 1/32768 is an exact power of two.
static void resample_channel(const int16_t *p, float *dst, unsigned count, uint32_t ratio, uint32_t frac0) {
    const int16_t (*tab)[4] = ratio <= PITCH_ONE ? pitch_slow : ratio > PITCH_THIRD ? pitch_fast : pitch_near;
    const float inv = 1.0f / (float)PITCH_ONE;
    unsigned j = 0;
#if defined(__aarch64__)
    if (ratio == PITCH_ONE && frac0 == 0) {
        const int16_t k0 = tab[0][0], k1 = tab[0][1], k2 = tab[0][2], k3 = tab[0][3];
        for (; j + 4 <= count; j += 4) {
            int32x4_t acc = vmull_n_s16(vld1_s16(p + j + 0), k0);
            acc = vmlal_n_s16(acc, vld1_s16(p + j + 1), k1);
            acc = vmlal_n_s16(acc, vld1_s16(p + j + 2), k2);
            acc = vmlal_n_s16(acc, vld1_s16(p + j + 3), k3);
            vst1q_f32(dst + j, vmulq_n_f32(vcvtq_f32_s32(acc), inv));
        }
        for (; j < count; j++) {
            int32_t acc = (int32_t)p[j]*k0 + (int32_t)p[j+1]*k1 + (int32_t)p[j+2]*k2 + (int32_t)p[j+3]*k3;
            dst[j] = (float)acc * inv;
        }
        return;
    }
    uint64_t pos = frac0;
    for (; j + 4 <= count; j += 4) {
        uint64_t p0 = pos, p1 = pos + ratio, p2 = pos + 2ull * ratio, p3 = pos + 3ull * ratio;
        pos += 4ull * ratio;
        int32x4_t m0 = vmull_s16(vld1_s16(p + (p0 >> 15)), vld1_s16(tab[(p0 & 0x7fffu) >> 8]));
        int32x4_t m1 = vmull_s16(vld1_s16(p + (p1 >> 15)), vld1_s16(tab[(p1 & 0x7fffu) >> 8]));
        int32x4_t m2 = vmull_s16(vld1_s16(p + (p2 >> 15)), vld1_s16(tab[(p2 & 0x7fffu) >> 8]));
        int32x4_t m3 = vmull_s16(vld1_s16(p + (p3 >> 15)), vld1_s16(tab[(p3 & 0x7fffu) >> 8]));
        int32x4_t dots = vpaddq_s32(vpaddq_s32(m0, m1), vpaddq_s32(m2, m3));
        vst1q_f32(dst + j, vmulq_n_f32(vcvtq_f32_s32(dots), inv));
    }
    for (; j < count; j++) {
        const int16_t *a = p + (pos >> 15);
        const int16_t *k = tab[(pos & 0x7fffu) >> 8];
        int32_t acc = (int32_t)a[0]*k[0] + (int32_t)a[1]*k[1] + (int32_t)a[2]*k[2] + (int32_t)a[3]*k[3];
        dst[j] = (float)acc * inv;
        pos += ratio;
    }
#else
    uint64_t pos = frac0;
    for (; j < count; j++) {
        const int16_t *a = p + (pos >> 15);
        const int16_t *k = tab[(pos & 0x7fffu) >> 8];
        dst[j] = (float)((int64_t)a[0]*k[0] + a[1]*k[1] + (int64_t)a[2]*k[2] + a[3]*k[3]) * inv;
        pos += ratio;
    }
#endif
}

static inline void mul_gain_buf(float *buf, unsigned n, float from, float to) {
    unsigned j = 0;
    if (from == to) {
        if (from == 1.0f) return;
#if defined(__aarch64__)
        for (; j + 4 <= n; j += 4) vst1q_f32(buf + j, vmulq_n_f32(vld1q_f32(buf + j), from));
#endif
        for (; j < n; j++) buf[j] *= from;
        return;
    }
    float step = (to - from) / (float)n;
#if defined(__aarch64__)
    const float32x4_t iota = {0.0f, 1.0f, 2.0f, 3.0f};
    float32x4_t vg = vfmaq_n_f32(vdupq_n_f32(from), iota, step);
    float32x4_t vstep = vdupq_n_f32(4.0f * step);
    for (; j + 4 <= n; j += 4) {
        vst1q_f32(buf + j, vmulq_f32(vld1q_f32(buf + j), vg));
        vg = vaddq_f32(vg, vstep);
    }
#endif
    for (; j < n; j++) buf[j] *= from + (to - from) * j / n;
}

static inline float mac_gain_buf(float *mix, const float *src, unsigned n, float from, float to) {
    if (!n) return 0.0f;
    unsigned j = 0;
    if (from == to) {
#if defined(__aarch64__)
        for (; j + 4 <= n; j += 4)
            vst1q_f32(mix + j, vfmaq_n_f32(vld1q_f32(mix + j), vld1q_f32(src + j), from));
#endif
        for (; j < n; j++) mix[j] += src[j] * from;
        return src[n - 1] * from;
    }
    float step = (to - from) / (float)n;
#if defined(__aarch64__)
    const float32x4_t iota = {0.0f, 1.0f, 2.0f, 3.0f};
    float32x4_t vg = vfmaq_n_f32(vdupq_n_f32(from), iota, step);
    float32x4_t vstep = vdupq_n_f32(4.0f * step);
    for (; j + 4 <= n; j += 4) {
        vst1q_f32(mix + j, vfmaq_f32(vld1q_f32(mix + j), vld1q_f32(src + j), vg));
        vg = vaddq_f32(vg, vstep);
    }
#endif
    for (; j < n; j++) mix[j] += src[j] * (from + (to - from) * j / n);
    return src[n - 1] * (from + (to - from) * (n - 1) / n);
}

static void mix_voice(aud_renderer *r, unsigned i) {
    const render_config *c = r->active;
    const voice_in *v = &c->voice[i];
    if (!v->used) return;
    voice_state *s = &r->voice[i];
    const mix_in *m = v->dest == NO_MIX ? NULL : &c->mix[c->mix_index[v->dest]];
    unsigned n = r->p.samples, offset = m ? c->offset[c->mix_index[v->dest]] : 0;
    if (v->play) {      // stopped or paused: its last sample fades out in render_frame, and it comes back from silence
        for (unsigned ch = 0; ch < v->channels; ch++) for (unsigned lane = 0; m && lane < m->count; lane++) r->depop[offset + lane] += s->last[ch][lane];
        memset(s->last, 0, sizeof s->last);
        s->volume = 0;
        return;
    }
    if (!s->queue[s->head]) {       // out of data: the filter's last samples still come out, then nothing until the game sends more
        int left = 0;
        for (unsigned ch = 0; ch < v->channels; ch++) for (int k = 0; k < 4; k++) left |= s->taps[ch][k];
        if (!left) { s->begun = 0; memset(s->last, 0, sizeof s->last); return; }
    }
    float x[CHANNELS][FRAME];
    int16_t win[CHANNELS][4 + WIN_BATCH];
    uint32_t ratio = (uint32_t)((double)v->rate / r->p.rate * v->pitch * PITCH_ONE);
    unsigned done = 0;
    while (done < n) {
        unsigned rem = n - done;
        uint64_t total_frac = (uint64_t)s->fraction + (uint64_t)rem * ratio;
        unsigned chunk_out = rem;
        if ((total_frac >> 15) > WIN_BATCH) {
            uint64_t max_frac = ((uint64_t)WIN_BATCH << 15) + (PITCH_ONE - 1) - s->fraction;
            chunk_out = (unsigned)(max_frac / ratio);
            if (!chunk_out) chunk_out = 1;
            if (chunk_out > rem) chunk_out = rem;
        }
        uint64_t chunk_end = (uint64_t)s->fraction + (uint64_t)chunk_out * ratio;
        unsigned chunk_need = (unsigned)(chunk_end >> 15);
        for (unsigned ch = 0; ch < v->channels; ch++) memcpy(win[ch], s->taps[ch], 4 * sizeof(int16_t));
        if (chunk_need) fill_samples(r, v, s, win, chunk_need);
        uint32_t frac0 = s->fraction;
        for (unsigned ch = 0; ch < v->channels; ch++)
            resample_channel(win[ch], &x[ch][done], chunk_out, ratio, frac0);
        for (unsigned ch = 0; ch < v->channels; ch++) memcpy(s->taps[ch], &win[ch][chunk_need], 4 * sizeof(int16_t));
        s->fraction = (uint32_t)(chunk_end & (PITCH_ONE - 1));
        done += chunk_out;
    }
    if (!m) return;
    if (!s->begun) s->volume = v->volume;
    for (unsigned f = 0; f < 2; f++) {
        if (!v->filters[f].on) continue;
        unsigned ch = 0;
        for (; ch + 4 <= v->channels; ch += 4)
            biquad_run4(v->filters[f].k, s->history[f][ch], s->history[f][ch+1], s->history[f][ch+2], s->history[f][ch+3],
                        x[ch], x[ch+1], x[ch+2], x[ch+3], x[ch], x[ch+1], x[ch+2], x[ch+3], n);
        for (; ch + 2 <= v->channels; ch += 2)
            biquad_run2(v->filters[f].k, s->history[f][ch], s->history[f][ch+1], x[ch], x[ch+1], x[ch], x[ch+1], n);
        for (; ch < v->channels; ch++)
            biquad_run(v->filters[f].k, s->history[f][ch], x[ch], x[ch], n);
    }
    for (unsigned ch = 0; ch < v->channels; ch++) {
        mul_gain_buf(x[ch], n, s->volume, v->volume);
        int res = c->resource_index[v->resource[ch]];
        for (unsigned lane = 0; res >= 0 && lane < m->count; lane++) {
            float to = c->resource[res].gain[lane], from = s->begun ? s->gain[ch][lane] : to, y = 0, *mix = r->mix[offset + lane];
            s->gain[ch][lane] = to;
            if (from || to) y = mac_gain_buf(mix, x[ch], n, from, to);
            s->last[ch][lane] = y;
        }
    }
    s->volume = v->volume;
    s->begun = 1;
}
// The game's own effect: the mix goes out into a ring in its memory, what it left in a second ring comes back
static uint32_t aux_ring(aud_renderer *r, uint64_t info, uint32_t storage, uint32_t field, uint32_t at, uint32_t step, int32_t *pcm, int out) {
    uint32_t base, n = r->p.samples;
    if (!info || !storage || dm_guest_read_checked(info + 0x40 + field, &base, 4)) return 0;
    if (base >= storage || at > storage) return 0;
    uint64_t data = info + 0x80;
    for (uint32_t done = 0, p = (base + at) % storage; done < n; p = 0) {
        uint32_t part = storage - p < n - done ? storage - p : n - done;
        if (out ? dm_guest_write_checked(data + 4ull * p, pcm + done, 4 * part) : dm_guest_read_checked(data + 4ull * p, pcm + done, 4 * part)) return 0;
        done += part;
    }
    if (step) { base = (base + step) % storage; dm_guest_write_checked(info + 0x40 + field, &base, 4); }
    return n;
}
static void aux_effect(aud_renderer *r, const effect_in *e, float **in, float **out, unsigned count) {
    const fx_aux_in *p = (const void *)e->source;
    unsigned n = r->p.samples;
    if (!e->enabled) {
        static const uint32_t zero[2];
        for (int k = 0; k < 2; k++) {
            uint64_t info = (k ? p->return_info : p->send_info) + 0x40;
            if (info > 0x40) { dm_guest_write_checked(info, zero, 8); dm_guest_write_checked(info + 12, zero, 4); }
        }
        return;
    }
    if (!p->send_info || !p->return_info) return;
    for (unsigned k = 0; k < count; k++) {
        int32_t pcm[FRAME];
        uint32_t step = k + 1 == count ? count * n : 0;
        for (unsigned j = 0; j < n; j++) pcm[j] = fabsf(in[k][j]) < 1e9f ? (int32_t)in[k][j] : 0;
        aux_ring(r, p->send_info, p->storage, 4, k * n, step, pcm, 1);
        if (!aux_ring(r, p->return_info, p->storage, 0, k * n, step, pcm, 0)) memset(pcm, 0, sizeof pcm);
        for (unsigned j = 0; j < n; j++) out[k][j] = pcm[j];
    }
}
static void run_effect(aud_renderer *r, const render_config *c, unsigned i, unsigned offset) {
    const effect_in *e = &c->effect[i];
    unsigned n = r->p.samples;
    if (e->type == FX_MIX) {
        for (unsigned k = 0; k < e->count; k++) {
            const float *src = r->mix[offset + e->source[k]];
            float *dst = r->mix[offset + e->dest[k]];
            float g = e->gain[k];
            if (!g) continue;
            unsigned j = 0;
#if defined(__aarch64__)
            for (; j + 4 <= n; j += 4)
                vst1q_f32(dst + j, vfmaq_n_f32(vld1q_f32(dst + j), vld1q_f32(src + j), g));
#endif
            for (; j < n; j++) dst[j] += src[j] * g;
        }
        return;
    }
    uint8_t from[LANES], to[LANES];
    float *in[LANES], *out[LANES];
    unsigned count = effect_lanes(e, from, to);
    for (unsigned k = 0; k < count; k++) { in[k] = r->mix[offset + from[k]]; out[k] = r->mix[offset + to[k]]; }
    fx_state *s = r->fx[i];
    if (e->type == FX_AUX) aux_effect(r, e, in, out, count);
    if (!e->enabled || (e->type != FX_AUX && !s)) {
        for (unsigned k = 0; k < count; k++) if (in[k] != out[k]) memcpy(out[k], in[k], n * sizeof(float));
        return;
    }
    if (e->type == FX_AUX) return;
    if (e->type == FX_BIQUAD) {
        if (s->status != FX_KEEP) memset(s->biquad, 0, sizeof s->biquad);
        const int16_t *bk = ((const fx_biquad_in *)e->source)->k;
        unsigned k = 0;
        for (; k + 4 <= count; k += 4)
            biquad_run4(bk, s->biquad[k], s->biquad[k+1], s->biquad[k+2], s->biquad[k+3],
                        in[k], in[k+1], in[k+2], in[k+3], out[k], out[k+1], out[k+2], out[k+3], n);
        for (; k + 2 <= count; k += 2)
            biquad_run2(bk, s->biquad[k], s->biquad[k+1], in[k], in[k+1], out[k], out[k+1], n);
        for (; k < count; k++) biquad_run(bk, s->biquad[k], in[k], out[k], n);
    } else fx_run(s, e->source, s->status, in, out, n, r->p.rate / 1000);
    s->status = FX_KEEP;
}
static int16_t pcm16(float x) {
    if (isnan(x)) return 0;
    return x >= 32767 ? 32767 : x <= -32768 ? -32768 : (int16_t)x;
}
static void render_frame(aud_renderer *r, int16_t *out) {
    render_config *c = r->active;
    unsigned n = r->p.samples;
    memset(r->mix, 0, r->p.buffers * sizeof *r->mix);
    for (unsigned i = 0; i < r->p.voices; i++) mix_voice(r, i);
    for (unsigned k = 0; k < c->nmix; k++) {
        unsigned i = c->order[k];
        const mix_in *m = &c->mix[i];
        for (unsigned lane = 0; lane < m->count; lane++) {
            float d = r->depop[c->offset[i] + lane], *mix = r->mix[c->offset[i] + lane];
            if (!d) continue;
            float decay = r->p.rate == 48000 ? 0.962189f : 0.943695f;
            for (unsigned j = 0; j < n; j++) mix[j] += d *= decay;
            r->depop[c->offset[i] + lane] = fabsf(d) >= 1 && fabsf(d) < 1e9f ? d : 0;
        }
        for (unsigned fx = c->first_effect[m->id]; fx; fx = c->next_effect[fx-1]) run_effect(r, c, fx - 1, c->offset[i]);
        if (!m->id || m->dest == NO_MIX) continue;
        unsigned dest = c->mix_index[m->dest];
        for (unsigned a = 0; a < m->count; a++) for (unsigned b = 0; b < c->mix[dest].count; b++) {
            float gain = m->volume * m->gain[a][b];
            if (!gain) continue;
            float *dst = r->mix[c->offset[dest]+b];
            const float *src = r->mix[c->offset[i]+a];
            unsigned j = 0;
#if defined(__aarch64__)
            for (; j + 4 <= n; j += 4)
                vst1q_f32(dst + j, vfmaq_n_f32(vld1q_f32(dst + j), vld1q_f32(src + j), gain));
#endif
            for (; j < n; j++) dst[j] += gain * src[j];
        }
    }
    float stereo[FRAME][2] = {0};
    for (unsigned i = 0; i < r->p.sinks; i++) {
        const sink_in *s = &c->sink[i];
        if (!s->used || !s->count) continue;
        unsigned final = c->mix_index[0];
        static const float standard[] = {1, 0.707f, 0.251f, 0.707f};   // front, centre, bass, rear (Ryujinx.Audio's Constants.cs)
        const float *g = s->custom ? s->downmix : standard;
        float vol = c->mix[final].volume;
        const float *b0 = r->mix[c->offset[final] + s->lane[0]];
        const float *b1 = s->count > 1 ? r->mix[c->offset[final] + s->lane[1]] : b0;
        const float *b2 = s->count > 2 ? r->mix[c->offset[final] + s->lane[2]] : NULL;
        const float *b3 = s->count > 3 ? r->mix[c->offset[final] + s->lane[3]] : NULL;
        const float *b4 = s->count > 4 ? r->mix[c->offset[final] + s->lane[4]] : NULL;
        const float *b5 = s->count > 5 ? r->mix[c->offset[final] + s->lane[5]] : NULL;
        unsigned j = 0;
#if defined(__aarch64__)
        for (; j + 4 <= n; j += 4) {
            float32x4_t vl = vmulq_n_f32(vld1q_f32(b0 + j), g[0]);
            float32x4_t vr = vmulq_n_f32(vld1q_f32(b1 + j), g[0]);
            if (b2) {
                float32x4_t vc = vmulq_n_f32(vld1q_f32(b2 + j), g[1]);
                if (b3) vc = vfmaq_n_f32(vc, vld1q_f32(b3 + j), g[2]);
                vl = vaddq_f32(vl, vc);
                vr = vaddq_f32(vr, vc);
                if (b4) vl = vfmaq_n_f32(vl, vld1q_f32(b4 + j), g[3]);
                if (b5) vr = vfmaq_n_f32(vr, vld1q_f32(b5 + j), g[3]);
            }
            float32x4x2_t prev = vld2q_f32(&stereo[j][0]);
            prev.val[0] = vfmaq_n_f32(prev.val[0], vl, vol);
            prev.val[1] = vfmaq_n_f32(prev.val[1], vr, vol);
            vst2q_f32(&stereo[j][0], prev);
        }
#endif
        for (; j < n; j++) {
            float ch[CHANNELS] = {0};
            for (unsigned k = 0; k < s->count; k++) ch[k] = r->mix[c->offset[final]+s->lane[k]][j];
            float center = ch[2] * g[1] + ch[3] * g[2];
            stereo[j][0] += vol * (ch[0]*g[0] + center + ch[4]*g[3]);
            stereo[j][1] += vol * ((s->count == 1 ? ch[0] : ch[1])*g[0] + center + ch[5]*g[3]);
        }
    }
    if (n == FRAME) {
        unsigned j = 0;
#if defined(__aarch64__)
        // FCVTZS maps NaN->0, +Inf->INT32_MAX, -Inf->INT32_MIN and truncates toward zero;
        // SQXTN saturates to [-32768, 32767] — 100% bit-exact to pcm16() for all IEEE-754 floats.
        const float *sf = &stereo[0][0];
        for (; j + 8 <= 2 * FRAME; j += 8) {
            int16x4_t lo = vqmovn_s32(vcvtq_s32_f32(vld1q_f32(sf + j)));
            int16x4_t hi = vqmovn_s32(vcvtq_s32_f32(vld1q_f32(sf + j + 4)));
            vst1q_s16(out + j, vcombine_s16(lo, hi));
        }
#endif
        for (; j < 2 * FRAME; j++) out[j] = pcm16((&stereo[0][0])[j]);
    } else {
        for (unsigned j = 0; j < FRAME; j++) {
            // 32 kHz: interpolate from the preceding sample, also across block boundaries.
            unsigned at = j * 2 / 3;
            float frac = (float)(j * 2 % 3) / 3;
            const float *prev = at ? stereo[at-1] : r->last;
            for (unsigned ch = 0; ch < 2; ch++)
                out[2*j+ch] = pcm16(prev[ch] + frac * (stereo[at][ch] - prev[ch]));
        }
    }
    memcpy(r->last, stereo[n - 1], sizeof r->last);
}
static void *render_thread(void *arg) {
    aud_renderer *r = arg;
    int16_t samples[BLOCKS][2 * FRAME];
    pcm_block blocks[BLOCKS], *available[BLOCKS];
    unsigned count = BLOCKS;
    void *output = dm_pcmout_open(2);
    for (unsigned i = 0; i < BLOCKS; i++) {
        blocks[i] = (pcm_block){.ptr = samples[i], .cap = sizeof samples[i], .size = sizeof samples[i]};
        available[i] = &blocks[i];
    }
    dm_pcmout_start(output);
    uint64_t next = now_ns();
    while (atomic_load(&r->open)) {
        if (!atomic_load(&r->started)) {
            nanosleep(&(struct timespec){0, 5000000}, NULL);
            next = now_ns();
            continue;
        }
        if (!count) {
            pcm_block *released = dm_pcmout_released(output);
            if (!released) { dm_pcmout_wait(output, 5); continue; }
            available[count++] = released;
        }
        uint64_t now = now_ns();
        if (next > now) nanosleep(&(struct timespec){0, (long)(next - now)}, NULL);
        if (now > next + BLOCKS * 5000000) next = now;
        next += 5000000 - 25000;   // keep enough queued for a burst from the 48 kHz output
        pthread_mutex_lock(&r->lock);
        if (atomic_load(&r->started)) {
            pcm_block *block = available[count-1];
            render_frame(r, block->ptr); aud_device_apply(block->ptr, 2 * FRAME);
            if (dm_pcmout_append(output, block)) count--;
            event_svc(0x11, r->write_event);
        }
        pthread_mutex_unlock(&r->lock);
    }
    dm_pcmout_close(output);  // releases all outstanding pointers into samples
    return NULL;
}
static void renderer_free(aud_renderer *r) {
    if (r->voice) for (unsigned i = 0; i < r->p.voices; i++)
        for (unsigned k = 0; k < WAVES; k++) wave_free(r, &r->voice[i].queue[k]);
    if (r->write_event) aud_service_close_event(r->write_event);
    if (r->read_event) aud_service_close_event(r->read_event);
    pthread_mutex_destroy(&r->lock);
    free(r->active->header); free(r->next->header); free(r->status);
    free(r->coef); free(r->pending); free(r->voice); free(r->mix); free(r->depop);
    for (unsigned i = 0; i < 256; i++) free(r->fx[i]);
    free(r);
}
static Result open_renderer(const renderer_param *p, aud_reply *reply) {
    if (renderers >= 2) return AUD_FAILED;
    aud_renderer *r = calloc(1, sizeof *r);
    if (!r) return AUD_FAILED;
    r->p = *p; r->limit = 100;
    r->active = &r->config[0]; r->next = &r->config[1];
    if (pthread_mutex_init(&r->lock, NULL)) { free(r); return AUD_FAILED; }
    layout(r);
    r->voice = calloc(p->voices, sizeof *r->voice);
    r->pending = calloc(p->voices * WAVES, sizeof *r->pending);
    r->coef = calloc(p->voices, sizeof *r->coef);
    r->mix = calloc(p->buffers, sizeof *r->mix);
    r->depop = calloc(p->buffers, sizeof *r->depop);
    r->status = calloc(1, r->output.total);
    if (!r->voice || !r->pending || !r->coef || !r->mix || !r->depop || !r->status ||
        !config_alloc(r->active, &r->input) || !config_alloc(r->next, &r->input)) {
        renderer_free(r); return AUD_FAILED;
    }
    memcpy(r->status, &r->output, sizeof r->output);
    r->read_event = hle_try_new_event(&r->write_event);
    if (!r->read_event) { renderer_free(r); return KERNEL_OUT_OF_RESOURCE; }
    atomic_init(&r->started, 0); atomic_init(&r->open, 1);
    if (pthread_create(&r->thread, NULL, render_thread, r)) { renderer_free(r); return AUD_FAILED; }
    renderers++;
    reply->child = (aud_object){AUD_RENDERER, r};
    LOGQ(audio, "audren:u opened at %u Hz with %u voices and %u mixes", p->rate, p->voices, p->submixes + 1);
    return RES_OK;
}
void aud_service_close(aud_object object) {
    if (object.kind != AUD_RENDERER) return;
    aud_renderer *r = object.renderer;
    atomic_store(&r->open, 0);
    dm_host_thread_join(r->thread, NULL);
    renderer_free(r);
    renderers--;
}
static Result reply_u32(aud_reply *reply, uint32_t value) {
    reply->value = value;
    reply->value_size = 4;
    return RES_OK;
}
static int device_name(const aud_request *req, char *name) {   // the request's device, ended by a zero; 0 when read
    size_t n = req->input.size < AUD_DEVICE_NAME ? req->input.size : AUD_DEVICE_NAME - 1;
    return dm_guest_read_checked(req->input.addr, name, n) ? 1 : 0;
}
static Result device_command(unsigned cmd, const aud_request *req, aud_reply *reply) {
    char name[AUD_DEVICES * AUD_DEVICE_NAME] = {0};
    switch (cmd) {
    case 0: case 6: {
        size_t room = req->output.size / AUD_DEVICE_NAME;
        int n = aud_device_list(name, room < AUD_DEVICES ? (int)room : AUD_DEVICES);
        reply_u32(reply, (uint32_t)n);
        return n ? write_buffer(req->output, name, (size_t)n * AUD_DEVICE_NAME) : RES_OK;
    }
    case 3: case 10:
        strlcpy(name, aud_device_active(), AUD_DEVICE_NAME);
        return write_buffer(req->output, name, AUD_DEVICE_NAME);
    case 1: case 7: {
        float v;
        if (req->size < sizeof v || device_name(req, name)) return AUD_FAILED;
        memcpy(&v, req->raw, sizeof v);
        if (!isfinite(v) || v < 0 || v > 1) return AUD_FAILED;
        aud_device_set_volume(name, v);
        return RES_OK;
    }
    case 2: case 8: {
        if (device_name(req, name)) return AUD_FAILED;
        float v = aud_device_volume(name);
        memcpy(&reply->value, &v, sizeof v); reply->value_size = sizeof v; return RES_OK;
    }
    case 4: case 11: case 12:
        reply->copy = hle_try_new_event(NULL); return reply->copy ? RES_OK : KERNEL_OUT_OF_RESOURCE;
    case 5: return reply_u32(reply, 2);
    default: return SF_UNKNOWN_COMMAND;
    }
}
Result aud_service_command(aud_object object, unsigned cmd, const aud_request *req, aud_reply *reply) {
    if (object.kind == AUD_DEVICE) return device_command(cmd, req, reply);
    if (object.kind == AUD_MANAGER) {
        if (cmd == 2 || cmd == 4) {
            if (req->size < (cmd == 2 ? 8 : 16)) return AUD_FAILED;
            reply->child.kind = AUD_DEVICE;
            return RES_OK;
        }
        if (cmd == 3) return AUD_UNSUPPORTED;  // manual execution
        if (cmd != 0 && cmd != 1) return SF_UNKNOWN_COMMAND;
        renderer_param p;
        uint64_t work;
        Result rc = parameter(req, &p, &work);
        if (rc) return rc;
        if (cmd == 1) { reply->value = work; reply->value_size = sizeof work; return RES_OK; }
        if (req->size < 0x48 || req->copies != 2) return AUD_FAILED;
        uint64_t size;
        memcpy(&size, req->raw + 0x38, 8);
        if (size < work) return AUD_SMALL_WORK;
        return open_renderer(&p, reply);
    }
    aud_renderer *r = object.renderer;
    switch (cmd) {
    case 0: return reply_u32(reply, r->p.rate);
    case 1: return reply_u32(reply, r->p.samples);
    case 2: return reply_u32(reply, r->p.buffers);
    case 3: return reply_u32(reply, !atomic_load(&r->started));
    case 4: case 10: return request_update(r, req);
    case 5: case 6:
        pthread_mutex_lock(&r->lock);
        atomic_store(&r->started, cmd == 5);
        pthread_mutex_unlock(&r->lock);
        return RES_OK;
    case 7: reply->copy = hle_try_dup_readable_handle(r->read_event); return reply->copy ? RES_OK : KERNEL_OUT_OF_RESOURCE;
    case 8: {
        uint32_t limit;
        if (req->size < 4) return AUD_FAILED;
        memcpy(&limit, req->raw, 4);
        if (limit > 100) return AUD_FAILED;
        r->limit = limit;
        return RES_OK;
    }
    case 9: return reply_u32(reply, r->limit);
    default: return SF_UNKNOWN_COMMAND;
    }
}
