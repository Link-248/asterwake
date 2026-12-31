// For arm32_functions.py: what a compiler for the console's processor (ARMv8, 32-bit) makes and the NDK's ARMv7 libraries do not hold. Built as ARM and as Thumb code
#include <arm_acle.h>
#include <arm_neon.h>
#include <stdarg.h>
#include <stdint.h>
#define N2(a, b) a##b
#define N1(a, b) N2(a, b)
#define F(name) N1(name, FORM)
#define ATOMIC(bits) \
    uint##bits##_t F(v8_atomic##bits)(uint##bits##_t *p, uint##bits##_t a, uint##bits##_t b) { \
        p = (void *)((uintptr_t)p & ~7u); \
        uint##bits##_t s = __atomic_fetch_add(p, a, __ATOMIC_SEQ_CST); s ^= __atomic_exchange_n(p, b, __ATOMIC_ACQ_REL); s ^= __atomic_fetch_or(p, a, __ATOMIC_RELAXED); \
        s ^= __atomic_sub_fetch(p, 3, __ATOMIC_RELEASE); s ^= __atomic_fetch_nand(p, a, __ATOMIC_ACQUIRE); uint##bits##_t e = b; \
        s += __atomic_compare_exchange_n(p, &e, a, 0, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE); s += __atomic_compare_exchange_n(p, &e, b, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED); \
        __atomic_store_n(p + 1, s, __ATOMIC_RELEASE); return s ^ __atomic_load_n(p, __ATOMIC_ACQUIRE) ^ e; }
ATOMIC(8) ATOMIC(16) ATOMIC(32) ATOMIC(64)
uint32_t F(v8_failed_exclusive)(uint32_t *p, uint32_t a) {   // a store whose reservation is gone fails
    p = (void *)((uintptr_t)p & ~7u); uint32_t v = __builtin_arm_ldrex(p); __builtin_arm_clrex(); uint32_t failed = __builtin_arm_strex(v + a, p); return failed << 31 | (v & 0xFFFF);
}
uint32_t F(v8_crc)(uint32_t c, uint32_t a, uint64_t b) { return __crc32cd(__crc32d(__crc32cw(__crc32w(__crc32ch(__crc32h(__crc32cb(__crc32b(c, a), a), a), a), a), a), b), b); }
uint8x16_t F(v8_aes)(uint8x16_t a, uint8x16_t k) { a = vaesmcq_u8(vaeseq_u8(a, k)); return vaesimcq_u8(vaesdq_u8(a, k)); }
uint32x4_t F(v8_sha)(uint32x4_t a, uint32x4_t b, uint32x4_t c) {
    uint32x4_t r = vsha1cq_u32(a, vgetq_lane_u32(b, 1), c); r = vsha1mq_u32(r, vsha1h_u32(vgetq_lane_u32(a, 0)), vsha1su1q_u32(vsha1su0q_u32(a, b, c), b)); r = vsha1pq_u32(r, 7, b);
    return veorq_u32(vsha256hq_u32(r, b, c), vsha256h2q_u32(a, vsha256su1q_u32(vsha256su0q_u32(a, b), b, c), r));
}
float F(v8_round)(float a, float b, double c, double d) {
    float r = __builtin_floorf(a) + __builtin_ceilf(b) * 3 + __builtin_truncf(a * b) + __builtin_rintf(a / 3) + __builtin_roundf(b / 7) + __builtin_nearbyintf(a + b);
    r += __builtin_fmaxf(a, b) - __builtin_fminf(a, 2) + (float)(__builtin_floor(c) + __builtin_ceil(d) + __builtin_fmax(c, d) + __builtin_round(c * d)); r += a > b ? (float)c : b; r += c >= d ? a : 2;
    return __builtin_fmaf(a, b, r) + (float)__builtin_fma(c, d, -c);
}
int F(v8_convert)(float a, double b, int i, unsigned u) {
    return (int)__builtin_floorf(a) + (int)__builtin_ceil(b) * 5 + (int)__builtin_roundf(a) + (unsigned)(b * b) + (int)((float)i * .25f) + (int)((double)u / 3) + (int)(long long)(a * 1e6f) + (int)(__fp16)(a / 9);
}
int F(v8_switch)(int k, int a, int b) {
    switch (k & 15) {
    case 0: return a + b; case 1: return a - b; case 2: return a * b; case 3: return b ? a / b : 0; case 4: return b ? (int)((unsigned)a % (unsigned)b) : 1; case 5: return a ^ b;
    case 6: return a & b; case 7: return a | b; case 8: return a << (b & 31); case 9: return a >> (b & 31); case 10: return (int)((unsigned)a >> (b & 31)); case 11: return __builtin_clz(a | 1) + b;
    case 12: return __builtin_bswap32(a) + b; case 13: return __builtin_bitreverse32(a) - b; case 14: return a > b ? a : b; default: return ~a; }
}
int F(v8_saturate)(int a, int b) { int r = 0; r += __builtin_add_overflow(a, b, &a) * 2; r += __builtin_mul_overflow(a, b, &b); return __ssat(a, 9) + __usat(b, 7) + __qadd(a, b) + __qsub(b, a) + __smulbb(a, b) + (int)__sadd8(a, b) + (int)__sel(a, b) + r; }
__attribute__((noinline)) static long long F(sum)(int n, ...) { va_list v; va_start(v, n); long long s = 0; for (int i = 0; i < n; i++) s = s * 3 + (i & 1 ? va_arg(v, long long) : i & 2 ? (long long)va_arg(v, double) : va_arg(v, int)); va_end(v); return s; }
long long F(v8_varargs)(int a, long long b, double c) { return F(sum)(5, a, b, c, b + a, 7); }
int F(v8_recursion)(int n) { return (n &= 15) < 2 ? n : F(v8_recursion)(n - 1) + F(v8_recursion)(n - 2); }
void F(v8_matrix)(float *restrict o, const float *a, const float *b) { for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float s = 0; for (int k = 0; k < 4; k++) s += a[i * 4 + k] * b[k * 4 + j]; o[i * 4 + j] = s; } }
void F(v8_mix)(int16_t *restrict o, const int16_t *a, const int16_t *b, int n) { for (int i = 0; i < (n & 255); i++) { int v = (a[i] * 23170 >> 15) + (b[i] * 11585 >> 14); o[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : v; } }
void F(v8_pixels)(uint8_t *restrict o, const uint8_t *a, int n) { for (int i = 0; i < (n & 127); i++) { o[i * 4] = a[i * 3 + 2]; o[i * 4 + 1] = a[i * 3 + 1]; o[i * 4 + 2] = a[i * 3]; o[i * 4 + 3] = 255; } }
uint32_t F(v8_status)(float a, float b) { uint32_t s; __asm__("vcmpe.f32 %1, %2\n vmrs APSR_nzcv, fpscr\n mrs %0, cpsr" : "=r"(s) : "t"(a), "t"(b) : "cc"); return s & 0xF0000000; }
#ifdef __thumb__
__attribute__((naked)) int F(v8_jump_row)(int k, int a, int b) {   // a switch as a compiler writes it for tables too far for TBH
    __asm__("and r0, r0, #3\n adr.w r3, 1f\n add.w r3, r3, r0, lsl #2\n mov pc, r3\n .p2align 2\n 1: b.w 2f\n b.w 3f\n b.w 4f\n b.w 5f\n"
            "2: adds r0, r1, r2\n bx lr\n 3: subs r0, r1, r2\n bx lr\n 4: eors r1, r2\n mov r0, r1\n bx lr\n 5: mul r0, r1, r2\n bx lr");
}
#endif
