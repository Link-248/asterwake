#pragma once
#include <stdint.h>
#include <stddef.h>
// 1 the first time a shader key is seen. set: n zeroed words, n a power of two; key 0 and a full set count as seen.
// ponytail: no lock, the replay records draws and dispatches on one thread
static inline int vka_first_use(uint64_t *set, size_t n, uint64_t key) {
    if (!key) return 0;
    size_t i = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (n - 1);
    for (size_t k = 0; k < n; k++, i = (i + 1) & (n - 1)) {
        if (set[i] == key) return 0;
        if (!set[i]) { set[i] = key; return 1; }
    }
    return 0;
}
