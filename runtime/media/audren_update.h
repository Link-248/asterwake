#pragma once
// Renderer parameters and REV1–REV4 update records. On both client ABIs the addresses
// occupy eight bytes on the wire. The values are addresses in the client's process.
#include "guest/arm32.h"
#include "audren_service.h"
#include "base/service_log.h"
#include <stdint.h>
#include <stddef.h>

enum { REV1 = 0x31564552, REV4 = 0x34564552, REV15 = 0x3f564552, NO_MIX = 0x7fffffff,
       LANES = 24, CHANNELS = 6, WAVES = 4, FRAME = 240 };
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
_Static_assert(offsetof(voice_in, coef) == 0x48 && offsetof(voice_in, wave) == 0x60 && offsetof(wave_in, context) == 0x20, "renderer sample addresses");

// HIPC has converted the addresses of the update buffers. Inside them, compare
// ranges in client coordinates and translate only the addresses we actually use.
static uint64_t client_address(uint64_t addr, uint64_t size) {
    if (!addr) return 0;   // no buffer, on both ABIs
    if (!g_is_arm32) return size <= UINTPTR_MAX - addr ? addr : 0;
    if (addr > UINT32_MAX || size > (1ull << 32) - addr) return 0;
    return (uintptr_t)arm32_ptr((uint32_t)addr);
}

static Result renderer_parameter(const aud_request *req, int sizing, renderer_param *p, uint64_t *work) {
    if (req->size < sizeof *p) return AUD_FAILED;
    memcpy(p, req->raw, sizeof *p);
    // Sizing uses the service budget, independent of which update records
    // the host mixer understands. Opening still needs a supported layout.
    int splits = p->splitters || p->destinations;
    if ((p->revision & 0xffffff) != (REV1 & 0xffffff) || p->revision < REV1 || p->revision > REV15 ||
        p->mode || (splits && p->revision == REV1) || (!sizing && (p->revision > REV4 || splits))) {
        DM_SERVICE_NOTE(0, AUD_UNSUPPORTED, "audren:u %s(revision=%#x rate=%u voices=%u splitters=%u destinations=%u mode=%u)",
                        sizing ? "GetAudioRendererWorkBufferSize" : "OpenAudioRenderer", p->revision, p->rate, p->voices, p->splitters, p->destinations, p->mode);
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
    return *work ? RES_OK : AUD_FAILED;
}
