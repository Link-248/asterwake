static void bind_program(vka_dstate *d, const prog_t *program, int mask) {
    vka_state_op(d, OP_BIND_PROGRAM, &(p_bind_program){program, mask});
}
static unsigned generation=1, lookups, wanted;
static vka_shader vert, frag, other;
unsigned vka_layer_gen(void) { return generation; }
void vka_layer_want(const prog_t *p) { assert(p->serial==1 || p->serial==3); wanted++; }
int vka_prog_shaders(const prog_t *p, vka_progsh *ps) {
    lookups++;
    *ps=(vka_progsh){0};
    if (p->serial==2) ps->sh[1]=&other;
    else if (p->serial==3) { ps->sh[1]=&other; ps->bad=VKA_BAD_MISSING; }
    else {
        ps->sh[0]=&vert; ps->layer_gen=generation;
        if (generation==1) ps->bad=VKA_BAD_MISSING;
        else if (generation==2) ps->bad=1u<<1;
        else ps->sh[1]=&frag;
    }
    return 1;
}
static unsigned draw(vka_dstate *d, vka_shader *expected) {
    unsigned bad=0;
    vka_shader *sh[5];
    for (int i=0;i<5;i++) assert(resolve(d->bst[i],i,&sh[i],&bad));
    assert(sh[0]==&vert && sh[1]==expected);
    return bad;
}
static void programs(void) {
    const prog_t p={.serial=1,.nstage=2}, q={.serial=2,.nstage=1};
    static vka_dstate d = {.inited=1};
    bind_program(&d,&p,NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    bind_program(&d,NULL,NVN_SHADER_STAGE_FRAGMENT_BIT);
    assert(!draw(&d,NULL));  // depth only, even while p's fragment is missing
    bind_program(&d,&q,NVN_SHADER_STAGE_FRAGMENT_BIT);
    assert(!draw(&d,&other) && lookups==2);
    bind_program(&d,&p,NVN_SHADER_STAGE_FRAGMENT_BIT);
    assert(draw(&d,NULL)==(VKA_BAD_MISSING|2) && wanted && lookups==2);
    generation++;
    assert(draw(&d,NULL)==2 && lookups==3);  // found but refused
    generation++;
    assert(!draw(&d,&frag) && lookups==4);
    const prog_t r={.serial=3,.nstage=2};
    bind_program(&d,&r,NVN_SHADER_STAGE_FRAGMENT_BIT);
    assert(!draw(&d,&other));  // r's vertex is missing, only its fragment was selected
    vka_shader *sh;
    unsigned bad=0;
    assert(resolve(&r,0,&sh,&bad) && !sh && bad==(VKA_BAD_MISSING|1));
    assert(resolve(&r,1,&sh,&bad) && sh==&other && bad==(VKA_BAD_MISSING|1));
}

#include "vka_draw_skip.h"
#undef DRAW_COUNT_AS
#define DRAW_COUNT_AS(...) ((void)0)
static unsigned reads, ready = 1;
int nvn_prog_key_ready(const prog_t *p, unsigned i, uint8_t *key) { reads++; return ready >> i & 1; }
static int missing(prog_t *v, prog_t *f) { DRAW_SKIP_VERTEX(v, f); }
static int vertex(void) {
    prog_t v = {.serial=22, .nstage=2}, f = {.serial=33, .nstage=1};
    missing(NULL, &f); missing(&v, &f); ready = 3; missing(&v, &v);
    missing(NULL, NULL); missing(&v, &f);
    return reads != 4;
}

int g_nvn2_calls = 1;
static void invalid_stage(void) {
    _Alignas(8) uint8_t bytes[256];
    NVNcommandBuffer c = {0};
    h_nvnCommandBufferInitialize(&c, NULL);
    cmd_new_segment(CB(&c), bytes, sizeof bytes);
    h_nvnCommandBufferBeginRecording(&c);
    h_nvnCommandBufferBindTexture(&c, NVN_SHADER_STAGE_FRAGMENT, 3, 42);
    uint8_t *end = CB(&c)->cur;
    // These non-existent stages look like short records for the fragment stage.
    rec_ssbo(&c, BIND_SSBO_SMALL | NVN_SHADER_STAGE_FRAGMENT, 2, 0x4000, 64);
    h_nvnCommandBufferBindTexture(&c, BIND_TEX1_NVN2 | NVN_SHADER_STAGE_FRAGMENT, 3, 99);
    op_hdr *h = (op_hdr *)bytes;
    assert(end == CB(&c)->cur && end == bytes + h->size && h->op == OP_BIND_TEX1);
    p_bind_handles tmp;
    const p_bind_handles *b = bind_rec(h->op, h + 1, &tmp);
    assert(b->stage == NVN_SHADER_STAGE_FRAGMENT && b->first == 3 && b->h[0] == 42);
}
uint64_t now_ns(void) { return 0; }
