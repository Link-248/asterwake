#define NX_LSFG
#define NX_HEXAGON
#include "fixture.h"
#include "vka_framegen.c"

static int posted, joined, released, closed;
static uint64_t now = 2000000000;
static int answered, fail, slow, sets = 1, history = 3;
uint64_t now_ns(void) { return now; }
int lsfg_npu_pipe_answered(lsfg_npu_pipe *pipe) { return answered; }
void lsfg_npu_pipe_post(lsfg_npu_pipe *pipe, uint64_t token, uint64_t count, lsfg_npu_xfer *x, int wait, int limit, int early, int ng) {
    assert(!H.pending && posted == released && token == (H.async ? 3 : 0));
    assert(limit == 32 && wait == (H.async ? 100 : 32) && ng == 1);
    posted++;
}
int lsfg_npu_pipe_join(lsfg_npu_pipe *pipe, lsfg_npu_answer *a) {
    assert(H.pending && joined < posted);
    *a = (lsfg_npu_answer){ {history}, sets, {22.0, 0.1, slow ? 20.0 : 2.1, 0.1} };
    joined++;
    return !fail;
}
void lsfg_npu_pipe_mot_release(lsfg_npu_pipe *pipe, uint64_t token) { assert(++released == joined); }
void lsfg_npu_pipe_close(lsfg_npu_pipe *pipe) { assert(!H.pending && posted == joined); closed++; }
int vka_present_motion(int release, uint64_t deadline, int (*ready)(void)) {
    assert(release);
    return deadline > now && ready();
}
static int request(int ng, double game_t) {
    lsfg_npu_answer a;
    return flow_request(2, posted, ng, now-22000000, game_t, H.async, &a);
}
static void history_budget(void) {
    flow_pipe = (lsfg_npu_pipe *)1;
    F.pacer.smoothed_interval = .032;
    H.shared = (VkBuffer)1; H.async = H.enabled = answered = 1;
    for (int i = 0; i < 2; i++) {
        assert(!request(1, 1.975) && H.pending && flow_reap());
    }
    for (int i = 0; i < 24; i++) assert(request(1, 1.975) && !H.pending && !H.slow);
    assert(H.x.mot_direct);
    assert(!request(0, 1.975) && H.pending && flow_reap() && !H.late);
    assert(!request(1, 1.900) && H.pending && H.late == 1 && flow_reap()); // stale backlog
    sets = 0;
    assert(!request(1, 1.975) && !H.pending);
    sets = 1; history = 2;
    assert(!request(1, 1.975) && !H.pending);
    history = 3; answered = 0;
    assert(!request(1, 1.975) && H.pending && H.late == 2);
    for (int i = 0; i < 5; i++) assert(!flow_reap() && joined == posted-1);
    answered = 1;
    assert(flow_reap() && H.streak == 0 && H.busy == 5);
    assert(!request(1, 1.975) && H.pending);
    flow_stop();
    assert(closed == 1 && !H.enabled && joined == released);
    H.enabled = 1;
    fail = 1;
    assert(!request(1, 1.975) && flow_reap() && !H.enabled && closed == 2);
    fail = 0;
    for (int async = 0; async < 2; async++) {
        H.async = slow = async;
        H.streak = 3; H.enabled = 1; H.slow = flow_over_budget = 0;
        for (int i = 0; i < 4; i++) assert(request(1, 1.975));
        assert(!request(1, 1.975) && flow_over_budget && !H.enabled);
    }
    slow = flow_over_budget = 0;
    for (int busy = 0; busy <= 1; busy++) {
        H.streak = busy ? 0 : 3;
        H.enabled = 1;
        H.missed = flow_async_stopped = 0;
        for (unsigned i = 1; i <= 5; i++) {
            answered = !busy;
            assert(!request(1, busy ? 1.975 : 1.900) && H.pending);
            if (busy) assert(!flow_reap() && !flow_reap());
            answered = 1;
            assert(flow_reap() && H.missed == i && H.enabled == (i < 5));
        }
        assert(flow_async_stopped);
    }
    flow_async_stopped = 0;
    H.enabled = 1;
    flow_disconnect();
    assert(!flow_async_stopped && posted == joined && joined == released);
}
static void layout(void) {
    lsfg_npu_msg l = {.mem_size = 4096, .nmotion = 3};
    H.x.ow = H.x.oh = 4;
    for (int i = 0; i < 7; i++) {
        H.x.w[i] = H.x.h[i] = 16;
        l.mip[i] = (lsfg_npu_region){256*i,16,16,1,1};
    }
    for (int i = 0; i < 3; i++) l.motion[i] = (lsfg_npu_region){2048+128*i,4,4,4,2,{'2'-i,0}};
    assert(flow_layout(&l) && H.motion_off[0] == 2304);
    l.motion[0].name[0] = '1'; assert(!flow_layout(&l));
    l.motion[0].name[0] = '2';
    l.motion[0].off = 4096; assert(!flow_layout(&l));
    l.motion[0].off = 2041; assert(!flow_layout(&l));
    l.motion[0].off = 256; assert(!flow_layout(&l));
    l.motion[0].off = 2048; l.motion[0].ch = 2; assert(!flow_layout(&l));
    l.motion[0].ch = 4; l.mip[0].w++; assert(!flow_layout(&l));
    l.mip[0].w--; l.mip[1].bytes = 2; assert(!flow_layout(&l));
}

static int retired, freed, ticks, status;
int vka_queue_idle(void) { return retired; }
void vka_tex_drop(vka_img *im) { abort(); }
void vka_fps_fg(int state, int mult) { status = state; }
void lsfg_chain_free(lsfg_chain *chain) { assert(chain == F.chain); freed++; }
void lsfg_pacer_reset(lsfg_pacer *p) {}
lsfg_plan lsfg_pacer_plan(lsfg_pacer *p, size_t cap, int mult, int target, double t) {
    ticks++;
    return (lsfg_plan){0};
}
static void busy(void) {
    double period = 0;
    F.chain = (lsfg_chain *)1; F.pacer.issued = F.warm_streak = H.pending = 1;
    F.out_period = 17;
    assert(!flow_can_start(0, 2, 0, 1, &period) && period == 17 && ticks == 1 && !F.pacer.issued && !F.warm_streak);
    H.pending = 0;
    flow_async_stopped = 1;
    assert(!flow_can_start(0, 2, 0, 1, &period) && status == -1 && F.state == -1 && F.chain && !freed);
    retired = 1;
    assert(!flow_can_start(0, 2, 0, 1, &period) && !flow_can_start(0, 2, 0, 1, &period) && freed == 1 && ticks == 1);
    assert(flow_can_start(1, 2, 0, 1, &period));
}

int main(int argc, char **argv) {
    if (!strcmp(argv[1], "busy")) { busy(); return 0; }
    if (!strcmp(argv[1], "layout")) layout();
    else history_budget();
}
