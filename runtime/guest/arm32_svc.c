// 32-bit games: system calls. Moves the 32-bit register layout of each call into the 64-bit one svc_dispatch() takes, and back.
// From seedds/nxnative runtime/hle_arm32.c (MIT, third_party/nxnative/LICENSE).
#include "hle.h"
#include "arm32.h"
#include <stdatomic.h>

uint64_t svc_dispatch(int num, uint64_t *regs, uint64_t orig_addr);

// Translates Horizon 32-bit SVC register conventions (verified against RF4S sdk.bin) into 64-bit svc_dispatch().
static inline uint64_t g32_to_host(uint32_t a) { return a ? (uint64_t)(uintptr_t)(g_guest32_base + (uint64_t)a) : 0; }
static inline uint32_t host_to_g32(uint64_t a) {
    if (!a) return 0;
    uintptr_t b = (uintptr_t)g_guest32_base;
    if (a >= b && a < b + 0x100000000ULL) return (uint32_t)(a - b);
    return (uint32_t)a;
}

void thr_svc_enter(uint64_t *regs, uint64_t pc);
void thr_svc_leave(void);

static void dispatch(uint32_t num, arm32_ctx_t *ctx, uint64_t *r) {
    uint32_t *g = ctx->r;
    uint32_t pc = ctx->r[15];
    switch (num) {
    case 0x01: // SetHeapSize: in r1=size; out r0=res, r1=addr32
        r[1] = g[1];
        svc_dispatch(0x01, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = host_to_g32(r[1]);
        return;
    case 0x02: // SetMemoryPermission(addr, size, perm)
        r[0] = g32_to_host(g[0]); r[1] = g[1]; r[2] = g[2];
        svc_dispatch(0x02, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x03: // SetMemoryAttribute(addr, size, mask, attr)
        r[0] = g32_to_host(g[0]); r[1] = g[1]; r[2] = g[2]; r[3] = g[3];
        svc_dispatch(0x03, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x04: case 0x05: // MapMemory / UnmapMemory(dst, src, size)
        r[0] = g32_to_host(g[0]); r[1] = g32_to_host(g[1]); r[2] = g[2];
        svc_dispatch((int)num, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x06: { // QueryMemory(MemoryInfo *out [r0], PageInfo *pout, addr [r2]) -> r0=res, r1=pageinfo
        uint64_t *mi = (uint64_t *)arm32_ptr(g[0]);
        r[0] = (uint64_t)(uintptr_t)mi; r[1] = 0; r[2] = g32_to_host(g[2]);
        svc_dispatch(0x06, r, pc);
        if (r[0] == 0 && mi) {   // base and size are 64 bits wide here too: the part of the range inside the window, whose end is the end of the address space
            uint64_t b = (uintptr_t)g_guest32_base, e = b + 0x100000000ULL, lo = mi[0], hi = mi[0] + mi[1];
            if (lo < b) lo = b;
            if (hi > e || hi < lo) hi = e;
            mi[0] = lo - b; mi[1] = hi - lo;
        }
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1];
        return;
    }
    case 0x07: // ExitProcess
        svc_dispatch(0x07, r, pc);
        return;
    case 0x08: // CreateThread: in r0=prio, r1=entry, r2=arg, r3=stack_top, r4=core -> out r0=res, r1=handle
        r[1] = g32_to_host(g[1]); r[2] = g[2]; r[3] = g32_to_host(g[3]); r[4] = (int32_t)g[0]; r[5] = (int32_t)g[4];
        svc_dispatch(0x08, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1];
        return;
    case 0x09: case 0x0A: case 0x11: case 0x12: case 0x16: case 0x17: case 0x19: // single handle/void SVCs
        r[0] = g[0];
        svc_dispatch((int)num, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x0B: // SleepThread(int64_t ns in r0:r1)
        r[0] = ((uint64_t)g[1] << 32) | g[0];
        svc_dispatch(0x0B, r, pc);
        return;
    case 0x0C: // GetThreadPriority(out*, handle [r1]) -> r0=res, r1=prio
        r[1] = g[1];
        svc_dispatch(0x0C, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1];
        return;
    case 0x0D: // SetThreadPriority(handle [r0], prio [r1])
        r[0] = g[0]; r[1] = g[1];
        svc_dispatch(0x0D, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x0E: // GetThreadCoreMask(handle [r2]) -> r0=res, r1=core, r2:r3=mask
        r[2] = g[2];
        svc_dispatch(0x0E, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1]; g[2] = (uint32_t)r[2]; g[3] = (uint32_t)(r[2] >> 32);
        return;
    case 0x0F: // SetThreadCoreMask(handle [r0], core [r1], mask [r2:r3])
        r[0] = g[0]; r[1] = (int32_t)g[1]; r[2] = ((uint64_t)g[3] << 32) | g[2];
        svc_dispatch(0x0F, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x10: // GetCurrentProcessorNumber -> r0
        svc_dispatch(0x10, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x13: case 0x14: // MapSharedMemory / UnmapSharedMemory(handle, addr, size, perm)
        r[0] = g[0]; r[1] = g32_to_host(g[1]); r[2] = g[2]; r[3] = g[3];
        svc_dispatch((int)num, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x15: // CreateTransferMemory(addr [r1], size [r2], perm [r3]) -> r0=res, r1=handle
        r[1] = g32_to_host(g[1]); r[2] = g[2]; r[3] = g[3];
        svc_dispatch(0x15, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1];
        return;
    case 0x18: // WaitSynchronization: r0:r3=timeout, r1=handles*, r2=num -> r0=res, r1=idx
        r[1] = g32_to_host(g[1]); r[2] = g[2]; r[3] = ((uint64_t)g[3] << 32) | g[0];
        svc_dispatch(0x18, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1];
        return;
    case 0x1A: // ArbitrateLock(owner [r0], addr [r1], self [r2])
        r[0] = g[0]; r[1] = g32_to_host(g[1]); r[2] = g[2];
        svc_dispatch(0x1A, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x1B: // ArbitrateUnlock(addr [r0])
        r[0] = g32_to_host(g[0]);
        svc_dispatch(0x1B, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x1C: // WaitProcessWideKeyAtomic(addr [r0], cv [r1], self [r2], timeout [r3:r4])
        r[0] = g32_to_host(g[0]); r[1] = g32_to_host(g[1]); r[2] = g[2]; r[3] = ((uint64_t)g[4] << 32) | g[3];
        svc_dispatch(0x1C, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x1D: // SignalProcessWideKey(cv [r0], count [r1])
        r[0] = g32_to_host(g[0]); r[1] = (int32_t)g[1];
        svc_dispatch(0x1D, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x1E: // GetSystemTick -> r0:r1
        guest_clock_read_wait(); r[0] = guest_ticks();
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)(r[0] >> 32);
        return;
    case 0x1F: // ConnectToNamedPort(name [r1]) -> r0=res, r1=handle
        r[1] = g32_to_host(g[1]);
        svc_dispatch(0x1F, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1];
        return;
    case 0x21: { // SendSyncRequest(handle [r0]) -> message is at TLR[0..0x100)
        g[0] = sf_send_sync_request(g[0], (uint32_t *)arm32_ptr(ctx->tls32), 0x100);
        return;
    }
    case 0x22: { // SendSyncRequestWithUserBuffer(buf [r0], size [r1], handle [r2])
        g[0] = sf_send_sync_request(g[2], (uint32_t *)arm32_ptr(g[0]), g[1]);
        return;
    }
    case 0x24: // GetProcessId(handle [r1]) -> r0=res, r1:r2=pid
    case 0x25: // GetThreadId(handle [r1]) -> r0=res, r1:r2=tid
        r[1] = g[1];
        svc_dispatch((int)num, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1]; g[2] = (uint32_t)(r[1] >> 32);
        return;
    case 0x26: { // Break(reason, ptr, size)
        // Both logs use the same snapshot. The payload and the end of a worker stack can be unreadable.
        uint32_t poff = 0, loff = 0, val = 0;
        int have = g[1] && g[2] >= 4 && g[1] <= UINT32_MAX - 3 && !plat_mem_read(g32_to_host(g[1]), &val, sizeof val);
        const char *pm = arm32_pc_desc(ctx->r[15], &poff), *lm = arm32_pc_desc(ctx->r[14], &loff);
        LOG("arm32 Break at %s+%#x lr=%s+%#x r0=%#x r1=%#x(*=%#x) r2=%#x fp=%#x sp=%#x", pm, poff, lm, loff, g[0], g[1], have ? val : 0, g[2], g[11], g[13]);
        // Keep the scan bounded. A worker stack's guard can precede the next 64 KiB boundary.
        char bt[512] = {0}; int pos = 0;
        uint32_t sp = g[13], sp_lim = (sp + 0x10000u) & ~0xffffu;
        if (sp_lim - sp > 0x400) sp_lim = sp + 0x400;
        for (uint32_t a = sp; a + 4 <= sp_lim && pos < 440; a += 4) {
            if (a < ARM32_MOD_START || a >= ARM32_HEAP_START + ARM32_HEAP_SIZE) break;
            uint32_t w;
            if (plat_mem_read(g32_to_host(a), &w, sizeof w)) break;
            uint32_t moff = 0; const char *mn = arm32_pc_desc(w, &moff);
            if (mn && mn[0] != '?') pos += snprintf(bt + pos, sizeof bt - (size_t)pos, " [+0x%x]%s+%#x", a - sp, mn, moff);
        }
        if (pos) LOG("arm32 stack:%s", bt);
        r[0] = g[0]; r[1] = have ? (uintptr_t)&val : 0; r[2] = have ? sizeof val : 0;
        svc_dispatch(0x26, r, pc);
        return;
    }
    case 0x27: // OutputDebugString(ptr, len)
        r[0] = g32_to_host(g[0]); r[1] = g[1];
        svc_dispatch(0x27, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x29: { // GetInfo: r1=id, r2=handle, r0:r3=subid -> r0=res, r1:r2=val
        uint32_t id = g[1];
        r[1] = id; r[2] = g[2]; r[3] = ((uint64_t)g[3] << 32) | g[0];
        svc_dispatch(0x29, r, pc);
        uint64_t v = r[1];
        if (id == 20) {   // the user exception context area, which the game writes to
            static _Atomic uint32_t area; uint32_t none = 0;
            if (!atomic_load(&area)) atomic_compare_exchange_strong(&area, &none, arm32_alloc_aux(0x1000, 0x1000));
            v = atomic_load(&area);
        } else if (id == 36) v = 0x100000000ULL;   // the address space
        else if (r[0] == 0 && (id == 2 || id == 4 || id == 12 || id == 14)) v = host_to_g32(v);   // the alias, heap, ASLR and stack regions' addresses
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)v; g[2] = (uint32_t)(v >> 32);
        return;
    }
    case 0x2C: case 0x2D: // MapPhysicalMemory / UnmapPhysicalMemory(addr, size)
        r[0] = g32_to_host(g[0]); r[1] = g[1];
        svc_dispatch((int)num, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x32: // SetThreadActivity(thread [r0], activity [r1])
        r[0] = g[0]; r[1] = g[1];
        svc_dispatch(0x32, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x33: // GetThreadContext3(out [r0], thread [r1])
        r[0] = g32_to_host(g[0]); r[1] = g[1];
        svc_dispatch(0x33, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x34: // WaitForAddress(addr [r0], arb_type [r1], value [r2], timeout [r3:r4])
        r[0] = g32_to_host(g[0]); r[1] = g[1]; r[2] = g[2]; r[3] = ((uint64_t)g[4] << 32) | g[3];
        svc_dispatch(0x34, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x35: // SignalToAddress(addr [r0], sig_type [r1], value [r2], count [r3])
        r[0] = g32_to_host(g[0]); r[1] = g[1]; r[2] = g[2]; r[3] = (int32_t)g[3];
        svc_dispatch(0x35, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    case 0x45: // CreateEvent() -> r0=res, r1=write_handle, r2=read_handle
        svc_dispatch(0x45, r, pc);
        g[0] = (uint32_t)r[0]; g[1] = (uint32_t)r[1]; g[2] = (uint32_t)r[2];
        return;
    default:
        r[0] = g[0]; r[1] = g[1]; r[2] = g[2]; r[3] = g[3];
        svc_dispatch((int)num, r, pc);
        g[0] = (uint32_t)r[0];
        return;
    }
}


// The registers as the kernel code of a 64-bit game finds them (entry.S's gate frame), for what reads more than the arguments: the call's return address (30),
// the floating point status and modes a new thread inherits (97, 98) and the caller's frame record (99)
void arm32_svc_dispatch(uint32_t num, arm32_ctx_t *ctx) {
    uint64_t r[100] = {0}, frame[2] = {0, ctx->r[14]};
    r[30] = ctx->r[14]; r[99] = (uint64_t)(uintptr_t)frame;
    for (int i = 4; i < 12; i++) r[15 + i] = ctx->r[i];   // the caller's own registers (x19 to x28 there): they tell a wait that makes progress from one that does not
#ifdef __aarch64__
    __asm__ volatile("mrs %0, fpsr\n\tmrs %1, fpcr" : "=r"(r[97]), "=r"(r[98]));
#endif
    thr_svc_enter(r, ctx->r[15]);
    if (__builtin_expect(dm_guest_suspended(), 0)) dm_guest_suspend_wait();
    dispatch(num, ctx, r);
    thr_svc_leave();
}
