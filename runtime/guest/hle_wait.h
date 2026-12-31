// A service call that can block indefinitely has no SVC gate. Tail-call
// the blocking path so its sp, lr and call-preserved registers are the
// guest's. Save them before C can spill them, in entry.S's gate layout.
// x18 comes from the guest slot at thr_svc_enter. Scratch registers from
// the host's lock and readiness checks must not go to the collector.
#pragma once
#include "hle.h"
#include "arm32_hooks.h"

#define HLE_WAIT(name, ret, ...) \
    static ret name##_body(uint64_t *) __attribute__((used)); \
    static ret __attribute__((naked)) name(__VA_ARGS__) { \
        __asm__("sub sp, sp, #800\nstp x0, x1, [sp]\n" \
                "stp x19, x20, [sp, #152]\nstp x21, x22, [sp, #168]\nstp x23, x24, [sp, #184]\n" \
                "stp x25, x26, [sp, #200]\nstp x27, x28, [sp, #216]\nstp x29, x30, [sp, #232]\n" \
                "str d8, [sp, #384]\nstr d9, [sp, #400]\nstr d10, [sp, #416]\nstr d11, [sp, #432]\n" \
                "str d12, [sp, #448]\nstr d13, [sp, #464]\nstr d14, [sp, #480]\nstr d15, [sp, #496]\n" \
                "mrs x9, fpsr\nstr x9, [sp, #776]\nmrs x9, fpcr\nstr x9, [sp, #784]\n" \
                "add x9, sp, #800\nstr x9, [sp, #792]\nmov x0, sp\nbl " PLAT_ASM_SYM(name##_body) "\n" \
                "ldr x30, [sp, #240]\nadd sp, sp, #800\nret"); \
    } \
    static ret name##_body(uint64_t *regs)

void thr_svc_enter(uint64_t *, uint64_t);
void thr_svc_leave(void);
static inline void hle_wait_enter(uint64_t *r) {
    memset(r + 2, 0, 17 * 8);
    memset(r + 31, 0, 17 * 8);
    for (int i = 49; i < 64; i += 2) r[i] = 0;
    memset(r + 64, 0, 33 * 8);
    const arm32_ctx_t *c = arm32_thread_ctx();
    thr_svc_enter(r, c ? c->r[15] : r[30]);
}
