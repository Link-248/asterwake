// A 32-bit program that uses what a game's modules use of the loader. Each check has a bit; run() gives the bits of the failed ones
typedef unsigned long long u64;
typedef unsigned u32;
extern int sdk_counter;
int sdk_add(int, int), sdk_calls_both(void), sdk_apply(int (*)(int), int), sdk_inits(void);
double sdk_mix(float, double, int, u64);
__attribute__((weak)) void nobody_has_this(void);
u64 svc_tick(void);
u32 read_tls(void);

int both(void) { return 1; }
static int square(int x) { return x * x; }
static int (*volatile table[])(int) = {square};           // a relative relocation
static const char *volatile names[] = {"alpha", "beta"};
static int *volatile counter = &sdk_counter;                    // an absolute relocation to another module
static int g_inits;
static volatile u32 g_zero[0x3000];
__attribute__((constructor)) static void init(void) { g_inits += sdk_inits(); }   // the sdk's ran before
__attribute__((visibility("hidden"))) extern void (*__init_start[])(void), (*__init_end[])(void);
void _init(void) { for (void (**f)(void) = __init_start; f < __init_end; f++) (*f)(); }

__attribute__((noinline)) static u64 divide(u64 a, u32 b) { u64 q = 0, r = 0; for (int i = 63; i >= 0; i--) { r = r << 1 | (a >> i & 1); if (r >= b) { r -= b; q |= 1ull << i; } } return q; }
__attribute__((noinline)) static float sum(const float *p, int n) { float s = 0; for (int i = 0; i < n; i++) s += p[i] * 2.0f; return s; }

u32 run(u32 tls) {
    u32 bad = 0;
#define CHECK(bit, ok) do { if (!(ok)) bad |= 1u << (bit); } while (0)
    CHECK(0, sdk_add(1, 2) == 10);
    CHECK(1, *counter == 7 && sdk_counter == 7);
    sdk_counter = 8; CHECK(2, *counter == 8 && sdk_add(0, 0) == 8);
    CHECK(3, sdk_mix(1.5f, 4.0, 3, 1ull << 40) == 9.0 + 1099511627776.0);
    CHECK(4, sdk_calls_both() == 1);
    CHECK(5, sdk_apply(table[0], 5) == 30);
    CHECK(6, names[1][0] == 'b' && names[1][3] == 'a');
    CHECK(7, g_inits == 1);
    CHECK(8, !nobody_has_this);
    CHECK(9, divide(1000000007ull * 12345, 12345) == 1000000007ull);
    float v[37]; for (int i = 0; i < 37; i++) v[i] = i; CHECK(10, sum(v, 37) == 1332.0f);
    u32 any = 0; for (int i = 0; i < 0x3000; i++) any |= g_zero[i]; CHECK(11, !any);
    CHECK(12, read_tls() == tls);
    u64 a = svc_tick(), b = svc_tick(); CHECK(13, a == 0x123456789ull && b == a + 1);
    return bad;
}
// What a module loaded later gives: 0 without it, else what its function answers and a number read through an address with an addend
int plugin_add(int);
extern int plugin_numbers[];
static int *volatile third = &plugin_numbers[2];
int use_plugin(int loaded) { int v = plugin_add(5); return loaded ? v * 100 + *third : v; }
void host_function_nobody_wrote(int);
void call_missing(void) { host_function_nobody_wrote(1); }
__attribute__((visibility("hidden"))) extern volatile u32 image_start[];
void write_code(void) { image_start[0] = 0; }
