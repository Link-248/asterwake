// Common entries + static stub tables.
// 0) unimpl_stubs: named stubs for unimplemented imports, the k-th = movz x9,#k; b unimpl_entry (static code; iOS does not allow runtime generation)
// 1) unimpl_entry: stub entry for unimplemented imports, x9 = stub number; save x0-x8+lr and call unimpl_c(idx, regs).
// 2) dm_gate_stubs + dm_gate: the rewriter replaces svc / cntpct reads with a gate block that pushes the guest's x29 / x30 and calls the address in the thread's KGATE slot, which is
//    this thread's stub (thread.c guest_gate_stack). The stub passes the top of the thread's gate stack to dm_gate, which saves x0-x30 there, calls gate_dispatch(ret, regs) on that stack,
//    writes the registers back and returns. Horizon's kernel never writes a thread's stack during an SVC; the gate stack keeps it so.
    .text
    .globl _unimpl_stubs
    .p2align 3
_unimpl_stubs:
    .set k, 0
    .rept 4096                // = hle.c MAX_STUB
    movz x9, #k
    b _unimpl_entry
    .set k, k + 1
    .endr

    .globl _unimpl_entry
    .p2align 2
_unimpl_entry:
    stp x29, x30, [sp, #-96]!
    mov x29, sp
    stp x0, x1, [sp, #16]
    stp x2, x3, [sp, #32]
    stp x4, x5, [sp, #48]
    stp x6, x7, [sp, #64]
    str x8, [sp, #80]
    mov x0, x9
    add x1, sp, #16
    bl _unimpl_c
    ldp x29, x30, [sp], #96
    ret

// The gate stacks' tops, one per gate slot (thread.c guest_gate_stack). Page-aligned, so that stub k reaches its entry with adrp and an immediate offset alone
    .globl _dm_gate_top
    .zerofill __DATA,__bss,_dm_gate_top,8192,12      // 8 × 1024 (= thread.c GATE_SLOTS)

// Fast-path gate dispatch tables (populated by hle.c; living in .bss here keeps entry.S self-contained for unit tests like t_thread_regs that link without hle.c).
// _dm_gate_tab: 32768 × 16-byte open-addressing hash slots { uint64_t ret; uint32_t kind; uint32_t arg; } (GATE_BITS = 15, 4 slots per cache line).
    .globl _dm_gate_tab
    .private_extern _dm_gate_tab
    .zerofill __DATA,__bss,_dm_gate_tab,524288,12

// _dm_cnt_fast: 64-byte seqlock-protected hardware counter calibration { seq, base_vct, base_ticks, mult, lshift, rshift }.
// seq == 0: disabled (slow path); odd: updating (slow path); even non-zero: inline cntvct_el0 fast path active.
    .globl _dm_cnt_fast
    .private_extern _dm_cnt_fast
    .zerofill __DATA,__bss,_dm_cnt_fast,64,6

// _dm_spin_fast: 64-byte spin-gate control { disable }; non-zero when suspended or fast gate disabled.
    .globl _dm_spin_fast
    .private_extern _dm_spin_fast
    .zerofill __DATA,__bss,_dm_spin_fast,64,6

// _dm_obs_fn: 64 observation gate callbacks (hle.c OBS_MAX <= 64); NULL callbacks fast-return without saving Q0-Q31/fpcr/fpsr.
    .globl _dm_obs_fn
    .private_extern _dm_obs_fn
    .zerofill __DATA,__bss,_dm_obs_fn,512,6

// Stub k (16 bytes) serves gate slot k: x29 = the return point (the gate block holds the guest's x29 at [sp] and reloads it after the gate), x30 = the slot's gate stack top
    .globl _dm_gate_stubs
    .p2align 4
_dm_gate_stubs:
    .set k, 0
    .rept 1024                // = thread.c GATE_SLOTS
    mov x29, x30
    adrp x30, _dm_gate_top@PAGE
    ldr x30, [x30, #(8 * k)]
    b _dm_gate
    .set k, k + 1
    .endr

    .globl _dm_gate
    .p2align 4
_dm_gate:
    // Fast-path entry: spill only 8 scratch GPRs (x10..x17, 64 bytes = 1 cache line) at the top of the thread's private gate stack
    // (never below guest sp: Streets of Rage 4 GC rule) and hold guest NZCV in x17. Zero Q0-Q31 / fpcr / fpsr traffic on fast paths!
    stp x10, x11, [x30, #-64]
    stp x12, x13, [x30, #-48]
    stp x14, x15, [x30, #-32]
    stp x16, x17, [x30, #-16]
    mrs x17, nzcv

    // Hash return point (x29) into _dm_gate_tab: ((ret >> 2) * 0x9E3779B97F4A7C15) >> 49  (GATE_BITS = 15)
    lsr x10, x29, #2
    movz x11, #0x7c15
    movk x11, #0x7f4a, lsl #16
    movk x11, #0x79b9, lsl #32
    movk x11, #0x9e37, lsl #48
    mul x10, x10, x11
    lsr x10, x10, #49
    adrp x11, _dm_gate_tab@PAGE
    add x11, x11, _dm_gate_tab@PAGEOFF

Lgate_probe:
    add x12, x11, x10, lsl #4
    ldp x13, x14, [x12]           // x13 = slot.ret, w14 = slot.kind, x14>>32 = slot.arg
    cmp x13, x29
    b.eq Lgate_hit
    cbz x13, Lgate_slow           // unknown gate -> C slow path calls die()
    add x10, x10, #1
    and x10, x10, #0x7fff
    b Lgate_probe

Lgate_hit:
    // Gate kinds (must match hle.c enum): 0=G_SVC, 1=G_CNTPCT, 2=G_CNTVCT, 3=G_OBS, 4=G_SPIN, 5=G_CNT_SAVED
    cmp w14, #1
    b.eq Lgate_fast_cnt
    cmp w14, #2
    b.eq Lgate_fast_cnt
    cmp w14, #4
    b.eq Lgate_fast_spin
    cmp w14, #5
    b.eq Lgate_fast_cnt_saved_chk
    cmp w14, #3
    b.ne Lgate_slow
    // G_OBS with no callback attached: return immediately without saving Q0-Q31 / fpcr / fpsr
    ubfx x13, x14, #32, #8
    adrp x10, _dm_obs_fn@PAGE
    add x10, x10, _dm_obs_fn@PAGEOFF
    ldr x11, [x10, x13, lsl #3]
    cbz x11, Lgate_fast_ret
    b Lgate_slow

Lgate_fast_cnt_saved_chk:
    lsr x13, x14, #32
    cmp w13, #18                  // x18 lives in platform TSD/TLS slot -> slow path
    b.eq Lgate_slow

// Fast Path A: inline cntvct_el0 -> Switch ticks (19.2 MHz / 31.25 MHz Ounce) via 128-bit umulh, seqlock-protected
Lgate_fast_cnt:
    adrp x10, _dm_cnt_fast@PAGE
    add x10, x10, _dm_cnt_fast@PAGEOFF
    ldar x11, [x10]               // seq1 (acquire)
    cbz x11, Lgate_slow           // 0 = disabled (frozen / detclock / uncalibrated / test mock)
    tbnz x11, #0, Lgate_slow      // odd = writer updating -> slow path
    mrs x12, cntvct_el0
    ldp x13, x15, [x10, #8]       // x13 = base_vct, x15 = base_ticks
    subs x12, x12, x13            // delta = vct - base_vct
    b.lo Lgate_slow               // raced with re-anchor -> slow path
    ldp x13, x16, [x10, #24]      // x13 = mult, x16 = lshift
    lsl x12, x12, x16
    umulh x12, x12, x13
    ldr x16, [x10, #40]           // x16 = rshift
    lsr x12, x12, x16
    add x12, x12, x15             // ticks = base_ticks + scaled_delta
    dmb ishld
    ldr x13, [x10]                // seq2
    cmp x11, x13
    b.ne Lgate_slow               // seqlock retry -> slow path

    cmp w14, #5                   // G_CNT_SAVED (x29 or x30 on gate block stack)?
    b.eq Lgate_wr_saved
    lsr x14, x14, #32             // target guest register N (0..31, never 18/29/30)
    cmp w14, #31                  // xzr -> no write
    b.hs Lgate_fast_ret
    adr x13, Lgate_wr_tab
    add x13, x13, x14, lsl #4
    br x13

Lgate_wr_saved:
    lsr x14, x14, #32             // 29 or 30
    cmp w14, #29
    b.ne 1f
    str x12, [sp, #0]             // gate block's saved x29
    b Lgate_fast_ret
1:  str x12, [sp, #8]             // gate block's saved x30
    b Lgate_fast_ret

// Fast Path B: inline G_SPIN back-edge budget check (avoids 800 B save/restore during short <2 ms spin polls)
Lgate_fast_spin:
    adrp x10, _dm_spin_fast@PAGE
    ldr x11, [x10, _dm_spin_fast@PAGEOFF]
    cbnz x11, Lgate_slow          // app suspended or fast gate disabled -> slow path
    sub x10, x30, #552            // &frame[31] (gate_stack_top - 800 + 248): unused slot in 800 B frame
    ldr x12, [x10]
    lsr x13, x12, #32
    movz x14, #0x494e             // "SPIN" tag (0x5350494E)
    movk x14, #0x5350, lsl #16
    cmp x13, x14
    b.ne Lgate_slow               // not armed or wiped by an SVC -> enter dm_spin_wait
    ands x13, x12, #0xffffffff
    b.eq Lgate_slow               // batch exhausted -> enter dm_spin_wait to check poll_ns / backoff
    sub x12, x12, #1
    str x12, [x10]
    yield
    b Lgate_fast_ret

// Write ticks (x12) into guest register xN (N = 0..28). Spilled regs x10..x17 update their spill slot at [x30, #-64..-8].
// Each entry is 16 bytes starting with BTI j (hint #36) for future BTI compatibility.
// Note: never use ';' as a statement separator in Mach-O arm64 assembly (it begins a line comment!).
    .macro gate_wr_reg r
    hint #36
    mov \r, x12
    b Lgate_fast_ret
    nop
    .endm
    .macro gate_wr_slot off
    hint #36
    str x12, [x30, #\off]
    b Lgate_fast_ret
    nop
    .endm
    .p2align 4
Lgate_wr_tab:
    gate_wr_reg x0
    gate_wr_reg x1
    gate_wr_reg x2
    gate_wr_reg x3
    gate_wr_reg x4
    gate_wr_reg x5
    gate_wr_reg x6
    gate_wr_reg x7
    gate_wr_reg x8
    gate_wr_reg x9
    gate_wr_slot -64    // x10
    gate_wr_slot -56    // x11
    gate_wr_slot -48    // x12
    gate_wr_slot -40    // x13
    gate_wr_slot -32    // x14
    gate_wr_slot -24    // x15
    gate_wr_slot -16    // x16
    gate_wr_slot -8     // x17
    hint #36            // x18 (handled by G_CNT_SAVED slow path)
    b Lgate_fast_ret
    nop
    nop
    gate_wr_reg x19
    gate_wr_reg x20
    gate_wr_reg x21
    gate_wr_reg x22
    gate_wr_reg x23
    gate_wr_reg x24
    gate_wr_reg x25
    gate_wr_reg x26
    gate_wr_reg x27
    gate_wr_reg x28

Lgate_fast_ret:
    msr nzcv, x17                 // restore guest NZCV before reloading x17 (no flag-setting insn after this)
    ldp x10, x11, [x30, #-64]
    ldp x12, x13, [x30, #-48]
    ldp x14, x15, [x30, #-32]
    ldp x16, x17, [x30, #-16]
    mov x30, x29
    ret

Lgate_slow:
    // The register frame (800 bytes) goes at the top of the gate stack, not below the guest's sp: on Horizon an SVC leaves the thread's stack as it was, including the words below sp.
    // A collector that records a thread's sp before a blocking call and then scans from there finds pointers its callees left below their returned frames: Streets of Rage 4's BRUTE
    // garbage collector parks a thread in Thread.Sleep with the caller's x20 only in such a word (main+0x2ff4c80's frame), which the old frame here overwrote, so a live array was freed.
    // Layout as before: x0..x30 at +0 (x30 = the return point), regs[31] at +248 (spin fast budget), q0..q31 at +256, nzcv / fpsr / fpcr at +768 / +776 / +784, and at +792 the gate block's sp
    // (the guest's x29 / x30 the block pushed; the guest's stack follows at +16)
    // Copy spilled x10..x17 from [x30, #-64..-16] into frame[+80..+143] BEFORE writing frame[+768] (which aliases [x30, #-32]).
    sub x10, x30, #800
    ldp x11, x12, [x30, #-64]
    stp x11, x12, [x10, #80]
    ldp x11, x12, [x30, #-48]
    stp x11, x12, [x10, #96]
    ldp x11, x12, [x30, #-32]
    stp x11, x12, [x10, #112]
    ldp x11, x12, [x30, #-16]
    stp x11, x12, [x10, #128]
    str x17, [x10, #768]          // guest nzcv (already captured at gate entry)
    mov x30, x10
    stp x0, x1, [x30, #0]
    stp x2, x3, [x30, #16]
    stp x4, x5, [x30, #32]
    stp x6, x7, [x30, #48]
    stp x8, x9, [x30, #64]
    stp x18, x19, [x30, #144]
    stp x20, x21, [x30, #160]
    stp x22, x23, [x30, #176]
    stp x24, x25, [x30, #192]
    stp x26, x27, [x30, #208]
    str x28, [x30, #224]
    str xzr, [x30, #248]          // wipe per-thread G_SPIN fast budget on every slow gate entry (re-armed only by G_SPIN)
    stp q0, q1, [x30, #256]
    stp q2, q3, [x30, #288]
    stp q4, q5, [x30, #320]
    stp q6, q7, [x30, #352]
    stp q8, q9, [x30, #384]
    stp q10, q11, [x30, #416]
    stp q12, q13, [x30, #448]
    stp q14, q15, [x30, #480]
    stp q16, q17, [x30, #512]
    stp q18, q19, [x30, #544]
    stp q20, q21, [x30, #576]
    stp q22, q23, [x30, #608]
    stp q24, q25, [x30, #640]
    stp q26, q27, [x30, #672]
    stp q28, q29, [x30, #704]
    stp q30, q31, [x30, #736]
    mrs x9, fpsr
    str x9, [x30, #776]
    mrs x9, fpcr
    str x9, [x30, #784]
    ldr x9, [sp]              // the guest's x29 (the crash backtrace walks the x29 chain from here)
    stp x9, x29, [x30, #232]  // x29, then x30 = the return point
    mov x9, sp
    str x9, [x30, #792]
    // A gate entered on its own gate stack would overwrite the frame of the gate below it: none is (gate handlers do not run guest code); stop if one ever is
    add x10, x30, #800
    cmp x9, x10
    b.hs 1f
    sub x10, x10, #0x100000   // = thread.c GATE_STACK_SIZE
    cmp x9, x10
    b.lo 1f
    mov sp, x30
    mov x0, x9
    bl _dm_gate_nested
1:  mov sp, x30
    ldr x29, [sp, #232]
    ldr x0, [sp, #240]        // Return point = gate identifier
    mov x1, sp                // regs
    bl _gate_dispatch
    // Fast Path C: skip context-synchronizing msr fpcr / msr fpsr whenever the host did not alter them (~30-60 cycles saved per SVC!)
    ldr x9, [sp, #784]
    mrs x10, fpcr
    cmp x9, x10
    b.eq 2f
    msr fpcr, x9
2:  ldr x9, [sp, #776]
    mrs x10, fpsr
    cmp x9, x10
    b.eq 3f
    msr fpsr, x9
3:  ldr x9, [sp, #768]
    msr nzcv, x9
    ldp q0, q1, [sp, #256]
    ldp q2, q3, [sp, #288]
    ldp q4, q5, [sp, #320]
    ldp q6, q7, [sp, #352]
    ldp q8, q9, [sp, #384]
    ldp q10, q11, [sp, #416]
    ldp q12, q13, [sp, #448]
    ldp q14, q15, [sp, #480]
    ldp q16, q17, [sp, #512]
    ldp q18, q19, [sp, #544]
    ldp q20, q21, [sp, #576]
    ldp q22, q23, [sp, #608]
    ldp q24, q25, [sp, #640]
    ldp q26, q27, [sp, #672]
    ldp q28, q29, [sp, #704]
    ldp q30, q31, [sp, #736]
    // A gate may modify any general-purpose register: svc out-parameters are in x0..x8, and the target of mrs cntpct can be any xN (14 of the 33 sites in sdk are x19..x23)
    // ⇒ read back all of x0..x28 (x18 is the Apple platform register; the guest's x18 has been rewritten to the thread slot, so skip it and leave it alone).
    // x29 / x30 are the gate block's to restore (from the words it pushed): here they carry the block's sp and the return point
    ldp x0, x1, [sp, #0]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldr x19, [sp, #152]
    ldp x20, x21, [sp, #160]
    ldp x22, x23, [sp, #176]
    ldp x24, x25, [sp, #192]
    ldp x26, x27, [sp, #208]
    ldr x28, [sp, #224]
    ldr x30, [sp, #240]
    ldr x29, [sp, #792]
    mov sp, x29
    ret

// 3) dm_thread_enter(entry, arg, sp): guest thread start. Switch to the guest stack given by the SDK and call entry with x0 = argument;
//    Horizon threads must exit via ExitThread; returning from entry is reported as an error.
    .globl _dm_thread_enter
    .p2align 2
_dm_thread_enter:
    mov sp, x2
    mov x29, #0
    mov x16, x0
    mov x0, x1
    // As Horizon starts a thread: every other register 0 (Atmosphere's TestSvc, test_thread_creation.cpp). Not x18 (the host's), x16 (the way in) and x30 (the report below)
    mov x1, #0
    mov x2, #0
    mov x3, #0
    mov x4, #0
    mov x5, #0
    mov x6, #0
    mov x7, #0
    mov x8, #0
    mov x9, #0
    mov x10, #0
    mov x11, #0
    mov x12, #0
    mov x13, #0
    mov x14, #0
    mov x15, #0
    mov x17, #0
    mov x19, #0
    mov x20, #0
    mov x21, #0
    mov x22, #0
    mov x23, #0
    mov x24, #0
    mov x25, #0
    mov x26, #0
    mov x27, #0
    mov x28, #0
    movi v0.2d, #0
    movi v1.2d, #0
    movi v2.2d, #0
    movi v3.2d, #0
    movi v4.2d, #0
    movi v5.2d, #0
    movi v6.2d, #0
    movi v7.2d, #0
    movi v8.2d, #0
    movi v9.2d, #0
    movi v10.2d, #0
    movi v11.2d, #0
    movi v12.2d, #0
    movi v13.2d, #0
    movi v14.2d, #0
    movi v15.2d, #0
    movi v16.2d, #0
    movi v17.2d, #0
    movi v18.2d, #0
    movi v19.2d, #0
    movi v20.2d, #0
    movi v21.2d, #0
    movi v22.2d, #0
    movi v23.2d, #0
    movi v24.2d, #0
    movi v25.2d, #0
    movi v26.2d, #0
    movi v27.2d, #0
    movi v28.2d, #0
    movi v29.2d, #0
    movi v30.2d, #0
    movi v31.2d, #0
    adr x30, 1f
    br x16
1:  bl _dm_thread_returned
    brk #0
