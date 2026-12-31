// What an NSO starts with: a branch, the offset of MOD0, MOD0 itself. Then the kernel calls the C parts use
    .syntax unified
    .arm
    .hidden __bss_start
    .hidden __bss_end
    .hidden _DYNAMIC
    .section .text.start, "ax"
    .global image_start
    .hidden image_start
image_start:
start:
    b start
    .word mod0 - start
#ifdef NRO
    .space 0x78                        // an NRO's header
#endif
mod0:
    .ascii "MOD0"
    .word _DYNAMIC - mod0, __bss_start - mod0, __bss_end - mod0, 0, 0, 0
    .text
    .space 0x8000                      // so that whole 16 KB pages hold only code
    .global svc_tick
    .type svc_tick, %function
svc_tick:
    svc 0x1e
    bx lr
    .global read_tls
    .type read_tls, %function
read_tls:
    mrc p15, 0, r0, c13, c0, 3
    bx lr
