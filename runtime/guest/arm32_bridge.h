// 32-bit games: calls into the host. What the generated thunks (prepare/rewrite/arm32_thunks.py) and the hand-written ones (arm32_custom.c) are made of
#pragma once
#include "hle.h"
#include "arm32.h"

typedef void (*arm32_thunk)(arm32_ctx_t *c, void *fn);
typedef struct { const char *name, *host; arm32_thunk call; int force; } arm32_bridge;   // host: the host function's name where it differs. force 1: taken over although the SDK has it, 2: bound to the SDK's function `host`
typedef struct { const char *fields; } arm32_layout;   // see OBJECTS in prepare/rewrite/arm32_exceptions.py

#define ARM32_TOKEN_START 0x09000000u   // pointers and handles outside the window, as the game sees them: free addresses between the host functions' and the thread-local regions'
#define ARM32_TOKEN_END   0x0A000000u
#define ARM32_ARRAY       64            // the longest array of pointers a call may pass

uint64_t arm32_handle(uint32_t v);        // arm32_out() and back; any other value is an address in the window, 0 stays 0
void arm32_handle_free(uint32_t v);
static inline void *arm32_in(uint32_t v) { return v - ARM32_TOKEN_START < ARM32_TOKEN_END - ARM32_TOKEN_START ? (void *)(uintptr_t)arm32_handle(v) : arm32_ptr(v); }
static inline float arm32_f(const void *p) { float v; memcpy(&v, p, 4); return v; }
static inline double arm32_d(const void *p) { double v; memcpy(&v, p, 8); return v; }
void **arm32_array(void **to, uint32_t from, uint32_t n);
void *arm32_ranges(uint64_t (*to)[2], uint32_t from, uint32_t n);   // NVNbufferRange: 16 bytes in both, but the upper half of a 32-bit game's size is padding
void *arm32_callback(uint32_t fn);        // a function of the game's as the host can call it: up to four arguments, pointers or 32-bit values
// arm32_mirror(), arm32_text(), arm32_host_entry(): arm32.h
void *arm32_object(uint32_t at, const arm32_layout *l); // the host's copy of the object at this address, with the game's present fields
void arm32_object_back(uint32_t at, const arm32_layout *l);
uint64_t *arm32_words(uint32_t at);       // 16 words of the host's for this address, kept
uint32_t arm32_object_address(const void *object);
void *arm32_host_function(const char *name, int *force);
