#include "fixture.h"
#include <signal.h>
#include "vka_query.c"
#include "vka_gputime.c"

qstate S;
VkCommandBuffer g_cb = (VkCommandBuffer)1;
static int allow=1, opened, closed, scratch;
int vka_rp_is_open(void) { return 1; }
int vka_enc_call(void (*fn)(const void *), const void *arg, size_t n) {
    assert(n == sizeof(rcg_arg));
    if (((const rcg_arg *)arg)->begin) opened++; else closed++;
    return 1;
}
int vka_scratch(uint64_t n, uint64_t a, vka_span *args) {
    assert(n==20 && a==4);
    scratch++;
    args->buf=(VkBuffer)99;
    return allow;
}
uint64_t vka_done(void) { return 8176; }
uint64_t vka_fence_queued(void) { return 8180; }
static void (*dump)(void);
void crash_set_gpu_dump(void (*fn)(void)) { dump = fn; }
static void handler(int sig) { dump(); }
int main(void) {
    V.query_draw_count = 1;
    G.buf = (VkBuffer)123;
    S.rc_gpu = 1;
    S.rc_slot = 12;
    vka_visibility_setup(2);
    int mesh[] = {0, 1, 0};
 vka_span args={0};
 for(unsigned i=0;i<sizeof(mesh)/sizeof(*mesh);i++){
    S.rc_slot=i;
    vka_span a=vka_rcg_draw(1,mesh[i]?NULL:&args);
    assert(a.buf==G.buf&&a.off==4*i&&!g_rcg_on);
 }
 assert(g_rc_paths==3&&opened==0&&closed==0&&scratch==2);
 S.rc_inv=1;assert(!vka_rcg_draw(1,NULL).buf&&g_rcg_on);
 S.rc_inv=0;assert(!vka_rcg_draw(0,NULL).buf&&g_rcg_on);
 assert(vka_rcg_draw(1,NULL).buf&&!g_rcg_on&&closed==1&&opened==1);
 allow=0;assert(!vka_rcg_draw(1,&args).buf&&g_rcg_on);
 V.query_draw_count=0;assert(!vka_rcg_draw(1,NULL).buf&&g_rcg_on);
 vka_rcg_pass_end();assert(opened==closed&&g_rc_paths==7);
 S.rc_gpu=0;assert(!vka_rcg_draw(1,&args).buf&&!g_rcg_on);
 for (uint64_t i=1; i<=2000000; i++) record_visibility(i, 1, RC_DIRECT);
 record_visibility(8161,999,7);record_visibility(8177,289,RC_DIRECT);
 assert(atomic_load(&g_visibility[8177%NHREC])==((8177ULL<<19)|(289<<3)|RC_DIRECT));
 record_visibility(8177,1,RC_MESH|RC_PRED);
 assert(atomic_load(&g_visibility[8177%NHREC])==((8177ULL<<19)|(290<<3)|7));
 record_visibility(8177,65535,0);
 assert(atomic_load(&g_visibility[8177%NHREC])==((8177ULL<<19)|(65535<<3)|7));
 signal(SIGUSR1,handler);raise(SIGUSR1);
 atomic_store(&g_last_visibility,0);
 dump();
 return 0;
}
