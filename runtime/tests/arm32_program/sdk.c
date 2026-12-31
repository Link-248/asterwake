// The second module: what main imports from another module, and a name both define
typedef unsigned long long u64;
int sdk_counter = 7;                                   // reached from main through its GOT
int sdk_add(int a, int b) { return a + b + sdk_counter; }
double sdk_mix(float a, double b, int c, u64 d) { return a * b + c + (double)(unsigned)(d >> 32) * 4294967296.0 + (unsigned)d; }
int both(void) { return 2; }                           // main's definition comes first in load order: every caller gets that one
int sdk_calls_both(void) { return both(); }
int sdk_apply(int (*f)(int), int n) { int s = 0; for (int i = 0; i < n; i++) s += f(i); return s; }
static int g_inits;
__attribute__((constructor)) static void init(void) { g_inits++; }
int sdk_inits(void) { return g_inits; }
__attribute__((visibility("hidden"))) extern void (*__init_start[])(void), (*__init_end[])(void);
void _init(void) { for (void (**f)(void) = __init_start; f < __init_end; f++) (*f)(); }
void _ZN2nn2ro10InitializeEv(void) {}   // the host takes this one over
unsigned _ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE[2] = {0, 0x5a5a5a5a};   // one pointer, and what follows it
