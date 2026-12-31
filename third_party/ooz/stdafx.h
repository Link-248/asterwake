// stdafx.h : includefile for standard system include files,
// or project specific include files that are used frequently, but
// are changed infrequently
//

#pragma once

#ifdef _MSC_VER
#include "targetver.h"
#endif

#define _CRT_SECURE_NO_WARNINGS 1

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#ifdef _MSC_VER
#include <tchar.h>
#include <intrin.h>
#include <Windows.h>

#pragma warning (disable: 4244)
#else
// Intrinsics used by the decoder. GPL-3.0-or-later (COPYING).
#include <stdint.h>
#include <stddef.h>
#if defined(__aarch64__)
#include "ooz_neon.h"
#else
#include <x86intrin.h>
#endif
#define __int64 long long
#define __forceinline inline __attribute__((always_inline))
static inline unsigned char _BitScanReverse(unsigned long *index, unsigned int x) { *index = 31 - __builtin_clz(x); return x != 0; }
static inline unsigned char _BitScanForward(unsigned long *index, unsigned int x) { *index = __builtin_ctz(x); return x != 0; }
#define _byteswap_ushort __builtin_bswap16
#define _byteswap_ulong __builtin_bswap32
#define _byteswap_uint64 __builtin_bswap64
#ifndef _rotl
#define _rotl(x, n) __rold((x), (n))
#endif
#endif

// TODO: reference additional headers your program requires here
typedef unsigned char byte;
typedef unsigned char uint8;
typedef unsigned int uint32;
typedef unsigned __int64 uint64;
typedef signed __int64 int64;
typedef signed int int32;
typedef unsigned short uint16;
typedef signed short int16;
typedef unsigned int uint;
