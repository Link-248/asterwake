// Exercise the older Opus C hooks against synthetic module exports. Run once with a
// complete set of exports and once with --incomplete to check the cached SDK choice.
// From runtime/tests: make GAME=<id> t_opus_exports 'CFLAGS=-O1 -fsanitize=address,undefined -I.. $(GINC)'
#undef NDEBUG
#include "media/hle_codec.c"
#include <assert.h>

__asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(dm_bigstack_enter) "\n"
        PLAT_ASM_SYM(dm_bigstack_enter) ":\n    br x16\n");
uint64_t g_t0_ns;
uint64_t now_ns(void) { return 1; }
static char decoder;
static void *mapped;
void *objmap_get(const void *key) { assert(key == &decoder); return mapped; }
void objmap_put(const void *key, void *state) { assert(key == &decoder && !mapped); mapped = state; }
void *objmap_del(const void *key) { void *state = objmap_get(key); mapped = NULL; return state; }
void *guest_sym(const char *name) { (void)name; abort(); }
void hle_bind_system_event(void *ev, int autoclear) { (void)ev; (void)autoclear; abort(); }
uint64_t hle_system_event_binding(void *ev) { (void)ev; abort(); }
int hle_signal_system_event_binding(uint64_t binding) { (void)binding; abort(); }

static int game_size(int channels) { assert(channels == 2); return sizeof(int); }
static int game_init(void *state, int32_t rate, int channels) {
    assert(rate == 48000 && channels == 2);
    *(int *)state = 123;
    return 0;
}
static int game_decode(void *state, const uint8_t *in, int32_t len, int16_t *out, int frames, int fec) {
    assert(*(int *)state == 123 && len == 1 && *in == 42 && frames == 1 && !fec);
    out[0] = 11; out[1] = 22;
    return 1;
}
static int game_ctl(void *state, int request, ...) { assert(request == 4028); *(int *)state = 0; return 0; }

static unsigned probes;
void *module_sym(module_t *m, const char *name) {
    probes++;
    for (unsigned i = 1; i < m->nsym; i++) {
        const Elf64_Sym *s = &m->symtab[i];
        if (s->st_shndx && !strcmp(name, m->strtab + s->st_name)) return m->base + s->st_value;
    }
    return NULL;
}
module_t *g_mod;
int g_nmod;

int main(int argc, char **argv) {
    int complete = argc == 1;
    assert(complete || (argc == 2 && !strcmp(argv[1], "--incomplete")));
    enum { SDK, NRO, UNLOADED, FIRST_HALF, SECOND_HALF, PRIVATE, DATA, ABSOLUTE, OUTSIDE_TEXT, GAME, COUNT };
    module_t mods[COUNT] = {0};
    Elf64_Sym symbols[COUNT][5] = {0};
    const char names[] = "opus_decoder_get_size\0opus_decoder_init\0opus_decode\0opus_decoder_ctl";
    uintptr_t functions[] = {(uintptr_t)game_size, (uintptr_t)game_init, (uintptr_t)game_decode, (uintptr_t)game_ctl};
    uintptr_t lo = functions[0], hi = lo;
    for (unsigned i = 1; i < 4; i++) {
        if (functions[i] < lo) lo = functions[i];
        if (functions[i] > hi) hi = functions[i];
    }
    for (unsigned i = 0; i < COUNT; i++) {
        module_t *m = &mods[i];
        m->loaded = i != UNLOADED; m->nro = i == NRO;
        snprintf(m->name, sizeof m->name, "subsdk%u", i);
        m->base = (uint8_t *)lo; m->text_end = hi - lo + 4;
        m->strtab = names; m->symtab = symbols[i]; m->nsym = 5;
        unsigned off = 0;
        for (unsigned j = 0; j < 4; j++) {
            symbols[i][j+1] = (Elf64_Sym){.st_shndx = 1, .st_info = 0x12, .st_name = off, .st_value = functions[j] - lo};
            off += strlen(names + off) + 1;
        }
    }
    strcpy(mods[SDK].name, "sdk");
    symbols[FIRST_HALF][3].st_shndx = symbols[FIRST_HALF][4].st_shndx = 0;
    symbols[SECOND_HALF][1].st_shndx = symbols[SECOND_HALF][2].st_shndx = 0;
    symbols[PRIVATE][2].st_other = 2;   // hidden
    symbols[DATA][3].st_info = 0x11;    // global object
    symbols[ABSOLUTE][3].st_shndx = 0xfff1;
    symbols[OUTSIDE_TEXT][4].st_value = mods[OUTSIDE_TEXT].text_end;
    symbols[GAME][4].st_info = complete ? 0x22 : 0x02;   // weak or local function
    g_mod = mods; g_nmod = COUNT;
    assert(opus_use_game() == complete && probes == COUNT - 3 && !mapped);
    unsigned initial_probes = probes;
    symbols[GAME][4].st_info = complete ? 0x02 : 0x22;
    assert(opus_use_game() == complete && probes == initial_probes);
    if (complete) {
        assert(!h_codec_HwOpusInit(&decoder, 48000, 2, NULL, 0, 0));
        assert(h_codec_HwOpusRate(&decoder) == 48000 && h_codec_HwOpusCh(&decoder) == 2);
        uint8_t packet[] = {0, 0, 0, 1, 0, 0, 0, 0, 42};
        int16_t pcm[2]; size_t used = 0; int frames = 0;
        assert(!h_codec_HwOpusDecode(&decoder, &used, &frames, pcm, sizeof pcm, packet, sizeof packet));
        assert(used == sizeof packet && frames == 1 && pcm[0] == 11 && pcm[1] == 22);
        h_codec_HwOpusReset(&decoder);
        assert(*(int *)((opus_game_dec *)mapped)->state == 0);
        h_codec_HwOpusFini(&decoder);
        assert(!mapped && probes == initial_probes);
    }
    puts("PASS Opus export selection");
    return 0;
}
