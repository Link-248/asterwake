// For arm32_functions.py: C++ exceptions, which walk the stack by the tables of the code and put the registers back
#define N2(a, b) a##b
#define N1(a, b) N2(a, b)
#define F(name) N1(name, FORM)
using size_t = decltype(sizeof 0);
#ifdef RUNTIME   // once for all four builds
extern "C" {
extern const char __exidx_start[], __exidx_end[];
const void *__gnu_Unwind_Find_exidx(unsigned, int *n) { *n = int(__exidx_end - __exidx_start) / 8; return __exidx_start; }
// No system behind this test: memory that is never given back, and one thread
alignas(16) char pool[0x4000]; size_t pool_used;
void *malloc(size_t n) { void *p = pool + pool_used; pool_used += (n + 15) & ~size_t(15); return pool_used <= sizeof pool ? p : nullptr; }
int posix_memalign(void **p, size_t, size_t n) { *p = malloc(n); return *p ? 0 : 12; }
void *calloc(size_t n, size_t m) { return malloc(n * m); }
void free(void *) {}
unsigned long getauxval(unsigned long) { return 0; }   // asked for the processor's features when memcpy and others choose their version
void *globals[4];
void *__cxa_get_globals() { return globals; }
void *__cxa_get_globals_fast() { return globals; }
}
#endif
namespace {
struct Count { int &n; ~Count() { n += 3; } };
struct Base { virtual ~Base() {} int v; explicit Base(int v) : v(v) {} };
struct Derived : Base { using Base::Base; };
__attribute__((noinline)) double deep(int n, int k, double x, int &undone) {
    Count c{undone};
    if (!n) { if (k % 3 == 0) throw Derived(k); if (k % 3 == 1) throw k * 2; throw x; }
    return deep(n - 1, k, x * 1.5, undone) + k;
}
}
extern "C" int F(v8_throw)(int depth, unsigned k, double x) {
    int undone = 0; double kept = x * 2;   // kept in a register that the callees use too
    k &= 0xFFFF;
    try { try { deep(depth & 7, int(k), x, undone); } catch (int v) { undone += v; throw; } }
    catch (const Base &b) { undone += b.v * 5; } catch (int v) { undone -= v / 3; } catch (double d) { undone += d > kept; } catch (...) { undone = -1; }
    return undone * 8 + (kept == x * 2);
}
