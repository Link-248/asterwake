#pragma once
#include <stdint.h>
#include <stddef.h>
#include <time.h>

int plat_mem_read(uint64_t addr, void *out, size_t len);
int plat_mem_write(uint64_t addr, const void *src, size_t len);
uint64_t plat_clock_ns(clockid_t clock);
int64_t plat_footprint_bytes(void);
int plat_load64(uint64_t *out, const uint64_t *src, uint64_t n);
int plat_load_fault(void *addr, int write, void *context);

#ifdef __APPLE__
#define pthread_setname_np(thread, name) (pthread_setname_np)(name)
#endif

typedef struct plat_sem plat_sem_t;
plat_sem_t *plat_sem_create(long value);
void plat_sem_signal(plat_sem_t *s);
int plat_sem_wait_ns(plat_sem_t *s, int64_t ns);
void plat_sem_destroy(plat_sem_t *s);
void plat_sha256(const void *p, size_t n, uint8_t out[32]);

// The replay calls NVN entry points directly, without a linker slot table.
#define PLAT_TABLE(name)
int64_t plat_thread_self_system_ns(void);
typedef struct plat_ptrmap plat_ptrmap_t;
plat_ptrmap_t *plat_ptrmap_create(void);
void *plat_ptrmap_get(plat_ptrmap_t *m, const void *k);
void plat_ptrmap_set(plat_ptrmap_t *m, const void *k, void *v);
typedef struct { uint64_t ctx[16]; } plat_sha256_t;
void plat_sha256_init(plat_sha256_t *c);
void plat_sha256_update(plat_sha256_t *c, const void *p, size_t n);
void plat_sha256_final(uint8_t out[32], plat_sha256_t *c);
