"""The Android renderer's vka_spv_rawpage (dm/gfx/vk_android/vka_spv_rawpage.inc, DM_VK_RAWPAGE):
O(1) 2-level 4 KiB page table + 1-entry page cache behind GMEM_MAP.

Tests every lowered shape & edge case with ASan/UBSan + spirv-val (--target-env vulkan1.3) + full SPIR-V execution:
1. Compute shader with cache_raw_loads 1/2/4-word runs + rawload + rawgroup + rawpage + raw stores (STG) with bitmap GMEM_LOG.
2. Direct GlobalToStorage 1-word, uvec2, and uvec4 loads (with Private array split AND direct vector return) + STG stores without rawload/rawgroup.
3. Vertex shader (.vert) raw loads & stores (proving vertex stage is no longer excluded!).
4. Wide uvec4 helper through vka_spv_rawload -> vka_spv_rawpage (on VS and CS).
5. Page-boundary straddling loads/stores (4B off=4093..4095, 8B off=4089..4095, 16B off=4081..4095 across touching pools and into unmapped pages).
6. High 48-bit/64-bit guest VAs (>= 2^40), >44-bit BDAs (1<<46), >=2^50 BDAs (fallback), non-4KiB aligned pools (fallback), node-cap overflow (fallback),
   and pool unmap/remap invalidation (purging stale BDAs).
7. Compatibility with vka_spv_i64_ptr (both before and after vka_spv_rawpage)."""
from pathlib import Path
import array
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
VKA = HERE.parents[0] / 'vk_android'
sys.path.insert(0, str(HERE.parents[0] / 'tools'))
sys.path.insert(0, str(HERE))
import vk_android_spv as spv  # noqa: E402
import test_vk_gmem_cache as cache  # noqa: E402
from test_vk_gmem_helpers import ADDR, FIND_NEW, LOG, pool_table, word_at  # noqa: E402

M = 0xffffffff
ZERO = 0x6_0000_0000

TOOL = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vka_spvpatch.h"
#include "vka_gmem.h"
int main(int c, char **v) {
    static uint64_t r[3][8192]; static uint32_t w[1 << 21];
    if (c >= 2 && !strcmp(v[1], "selftest")) {
        uint64_t plo[6] = {
            0x00100000ull,          // pool 1: aligned 4 KiB..64 KiB, >44-bit BDA (1<<46)
            0x00201000ull,          // pool 2: ends unaligned (+0x2500) -> last page partial fallback
            0x00400000ull,          // pool 3: BDA >= 2^50 -> fallback
            0x00600000ull,          // pool 4: overlaps pool 5 -> fallback
            0x00602000ull,          // pool 5: overlaps pool 4 -> fallback
            (1ull << 40) - 0x1000   // pool 6: crosses 2^40 boundary
        };
        uint64_t phi[6] = { 0x00110000ull, 0x00203500ull, 0x00404000ull, 0x00604000ull, 0x00606000ull, (1ull << 40) + 0x2000 };
        uint64_t pbda[6] = { (1ull << 46) + 0x50000ull, 0x70001000ull, (1ull << 50) + 0x1000ull, 0x80000000ull, 0x90000000ull, 0xa0000000ull };
        uint64_t zero = 0x50000000ull, left = 0;
        size_t need = vka_gmem_pages(NULL, NULL, plo, phi, pbda, 6, zero, VKA_GMEM_MAX_NODES, &left);
        if (need != 5 || !left) { printf("need=%zu left=%llu\n", need, (unsigned long long)left); return 1; }
        uint32_t *pt = calloc(VKA_GMEM_DIR + need * VKA_GMEM_NODE, 4);
        if (!pt || vka_gmem_pages(pt, pt + VKA_GMEM_DIR, plo, phi, pbda, 6, zero, (uint32_t)need, &left) != need) return puts("build"), 1;
        #define PT_AT(addr, W0, W1) do { uint32_t c_ = (uint32_t)((addr) >> VKA_GMEM_CHUNK_BITS), p_ = (uint32_t)(((addr) >> 12) & (VKA_GMEM_NODE_PAGES - 1u)); \
            uint32_t nd_ = pt[c_]; (W0) = pt[VKA_GMEM_DIR + nd_ + p_ * 2u]; (W1) = pt[VKA_GMEM_DIR + nd_ + p_ * 2u + 1u]; } while (0)
        uint32_t w0, w1;
        PT_AT(0x00105000ull, w0, w1);
        if ((w1 & VKA_GMEM_PT_FALLBACK) || ((w1 >> VKA_GMEM_PT_ENTRY_SHIFT) & VKA_GMEM_PT_ENTRY_MASK) != 1 || ((((uint64_t)(w1 & VKA_GMEM_PT_HI_MASK) << 32) | w0) != pbda[0] + 0x5000ull)) return puts("pool1"), 1;
        PT_AT(0x00120000ull, w0, w1);
        if ((w1 & VKA_GMEM_PT_FALLBACK) || ((w1 >> VKA_GMEM_PT_ENTRY_SHIFT) & VKA_GMEM_PT_ENTRY_MASK) != 0 || ((((uint64_t)(w1 & VKA_GMEM_PT_HI_MASK) << 32) | w0) != zero)) return puts("unmapped"), 1;
        PT_AT(0x00202000ull, w0, w1);
        if ((w1 & VKA_GMEM_PT_FALLBACK) || ((w1 >> VKA_GMEM_PT_ENTRY_SHIFT) & VKA_GMEM_PT_ENTRY_MASK) != 2) return puts("pool2 full"), 1;
        PT_AT(0x00203000ull, w0, w1);
        if (!(w1 & VKA_GMEM_PT_FALLBACK)) return puts("pool2 partial"), 1;
        PT_AT(0x00400000ull, w0, w1);
        if (!(w1 & VKA_GMEM_PT_FALLBACK)) return puts("pool3 bda50"), 1;
        PT_AT(0x00602000ull, w0, w1);
        if (!(w1 & VKA_GMEM_PT_FALLBACK)) return puts("overlap"), 1;
        PT_AT((1ull << 40) - 0x1000ull, w0, w1);
        if ((w1 & VKA_GMEM_PT_FALLBACK) || ((w1 >> VKA_GMEM_PT_ENTRY_SHIFT) & VKA_GMEM_PT_ENTRY_MASK) != 6) return puts("pool6"), 1;
        size_t cap_n = vka_gmem_pages(NULL, NULL, plo, phi, pbda, 6, zero, 3, &left);
        if (cap_n != 3) return puts("cap"), 1;
        uint32_t *pt3 = calloc(VKA_GMEM_DIR + cap_n * VKA_GMEM_NODE, 4);
        if (!pt3 || vka_gmem_pages(pt3, pt3 + VKA_GMEM_DIR, plo, phi, pbda, 6, zero, 3, &left) != 3) return puts("cap build"), 1;
        if (pt3[(uint32_t)(((1ull << 40) - 0x1000ull) >> VKA_GMEM_CHUNK_BITS)] != VKA_GMEM_FALLBACK_NODE) return puts("cap route"), 1;
        // Unsorted pools -> entire table safely falls back to 2 nodes
        uint64_t ulo[2] = { 0x00200000ull, 0x00100000ull }, uhi[2] = { 0x00204000ull, 0x00104000ull }, ubda[2] = { 0x70000000ull, 0x80000000ull };
        if (vka_gmem_pages(NULL, NULL, ulo, uhi, ubda, 2, zero, 16, &left) != 2) return puts("unsorted"), 1;
        free(pt3); free(pt); return 0;
        #undef PT_AT
    }
    if (c >= 2 && !strcmp(v[1], "table")) {
        // table <pools.bin> <out.bin> <zero_hex> [max_nodes]
        FILE *f = fopen(v[2], "rb"); uint64_t p[3], left = 0; int k = 0;
        while (fread(p, 8, 3, f) == 3) { for (int j = 0; j < 3; j++) r[j][k] = p[j]; k++; }
        fclose(f);
        size_t max_n = c >= 6 ? (size_t)strtoull(v[5], 0, 0) : VKA_GMEM_MAX_NODES;
        uint64_t zero = strtoull(v[4], 0, 0);
        size_t n = vka_gmem_pages(NULL, NULL, r[0], r[1], r[2], k, zero, max_n, &left);
        uint32_t *t = calloc(VKA_GMEM_DIR + n * VKA_GMEM_NODE, 4);
        if (!t || vka_gmem_pages(t, t + VKA_GMEM_DIR, r[0], r[1], r[2], k, zero, n, &left) != n) return puts("pages"), 1;
        f = fopen(v[3], "wb"); fwrite(t, 4, VKA_GMEM_DIR + n * VKA_GMEM_NODE, f); fclose(f); free(t);
        printf("%zu %llu", n, (unsigned long long)left); return 0;
    }
    // <mode> <in.spv> <out.spv>: mode = full (rl+rg+rp) | direct (rp only) | rl_rp (rl+rp) | rp_i64 (rp then i64_ptr) | i64_rp (i64_ptr then rp)
    FILE *f = fopen(v[2], "rb"); size_t n = fread(w, 4, 1 << 21, f); fclose(f);
    char e[200] = ""; int k = 0, g = 0, pc = 0, s64 = 0; size_t on = 0, gn = 0, pn = 0, in = 0;
    uint32_t *cur = w; size_t cn = n;
    uint32_t *o = NULL, *z = NULL, *p = NULL, *i64 = NULL;
    if (!strcmp(v[1], "full") || !strcmp(v[1], "rl_rp")) {
        o = vka_spv_rawload(cur, cn, 1, &on, &k, e, sizeof e);
        if (o) { cur = o; cn = on; }
    }
    if (!strcmp(v[1], "full")) {
        z = vka_spv_rawgroup(cur, cn, 1, &gn, &g, &k);
        if (z) { cur = z; cn = gn; }
    }
    if (!strcmp(v[1], "i64_rp")) {
        i64 = vka_spv_i64_ptr(cur, cn, &in, &s64, e, sizeof e);
        if (!i64) { printf("i64 fail: %s\n", e); return 1; }
        cur = i64; cn = in;
    }
    p = vka_spv_rawpage(cur, cn, &pn, &pc);
    if (!p) { puts("nothing rewritten"); return 1; }
    cur = p; cn = pn;
    if (!strcmp(v[1], "rp_i64")) {
        i64 = vka_spv_i64_ptr(cur, cn, &in, &s64, e, sizeof e);
        if (!i64) { printf("i64 fail: %s\n", e); return 1; }
        cur = i64; cn = in;
    }
    f = fopen(v[3], "wb"); fwrite(cur, 4, cn, f); fclose(f);
    free(o); free(z); free(p); free(i64);
    printf("%d", pc); return 0;
}
'''

# 1) Compute shader extending cache.SHADER with single loads + multiple STG stores (cache miss, cache hit, unmapped, fallback)
COMPUTE_RUN_AND_STORE = cache.SHADER.replace(
    'io.w[15] = gload(lo, hi) ^ plus1(blo, bhi);\n    gstore(io.w[4], io.w[5], 7u);',
    '''uint c0 = gload(blo + 64u, bhi); io.w[16] = c0;
    uint c1 = gload(c0 & 1u, 0u); io.w[17] = c1;
    io.w[15] = gload(lo, hi) ^ plus1(blo, bhi);
    gstore(io.w[4], io.w[5], 7u);
    gstore(io.w[4] + 4u, io.w[5], 9u);   // same-page store cache hit!
    gstore(io.w[6], io.w[7], 13u);       // second store target (unmapped or fallback or other pool)'''
)

# 2) Direct GlobalToStorage helpers: scalar load, uvec2 Private-split load, uvec4 Private-split load, direct uvec4-return load, and STG store
DIRECT_WIDE_SHADER = '''#version 450
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) readonly buffer Map { uint w[]; } map;
layout(set = 0, binding = 1, std430) buffer Log { uint w[]; } glog;
layout(set = 0, binding = 2, std430) buffer Io { uint w[]; } io;
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Word { uint v; };
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Vec2 { uvec2 v; };
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Vec4 { uvec4 v; };
uint g_last = 0u;
uint gvec[3];

void gstore(uint lo, uint hi, uint v)
{
@STORE@
@LOG@
@ADDR@
    Word(packUint2x32(uvec2(hl, hh))).v = v;
}

uint gload1(uint lo, uint hi)
{
@LOAD@
@ADDR@
    return Word(packUint2x32(uvec2(hl, hh))).v;
}

uint gload2(uint lo, uint hi)
{
@LOAD2@
@ADDR@
    uvec2 q = Vec2(packUint2x32(uvec2(hl, hh))).v;
    gvec[0] = q.y;
    return q.x;
}

uint gload4(uint lo, uint hi)
{
@LOAD4@
@ADDR@
    uvec4 q = Vec4(packUint2x32(uvec2(hl, hh))).v;
    gvec[0] = q.y; gvec[1] = q.z; gvec[2] = q.w;
    return q.x;
}

uvec4 gload4_ret(uint lo, uint hi)
{
@LOAD4R@
@ADDR@
    return Vec4(packUint2x32(uvec2(hl, hh))).v;
}

void main()
{
    uint lo = io.w[0], hi = io.w[1];
    uint blo = io.w[2], bhi = io.w[3];
    io.w[8] = gload1(lo, hi);
    io.w[9] = gload2(lo, hi); io.w[10] = gvec[0];
    io.w[11] = gload4(lo, hi); io.w[12] = gvec[0]; io.w[13] = gvec[1]; io.w[14] = gvec[2];
    uvec4 r = gload4_ret(blo, bhi);
    io.w[15] = r.x; io.w[16] = r.y; io.w[17] = r.z; io.w[18] = r.w;
    gstore(io.w[4], io.w[5], 0x12345678u);
    gstore(io.w[4] + 8u, io.w[5], 0x9abcdef0u);
    gstore(io.w[6], io.w[7], 0x55aa55aau);
}
'''.replace('@STORE@', FIND_NEW.replace('@RET@', '')
   ).replace('@LOAD@', FIND_NEW.replace('@RET@', ' 0u')
   ).replace('@LOAD2@', FIND_NEW.replace('return@RET@;', '{ gvec[0] = 0u; return 0u; }')
   ).replace('@LOAD4@', FIND_NEW.replace('return@RET@;', '{ gvec[0] = 0u; gvec[1] = 0u; gvec[2] = 0u; return 0u; }')
   ).replace('@LOAD4R@', FIND_NEW.replace('return@RET@;', 'return uvec4(0u);')
   ).replace('@LOG@', LOG).replace('@ADDR@', ADDR)

# 3) Vertex shader (.vert) with wide raw load + scalar raw load (rawgroup skips VS; rawpage must rewrite ALL!)
VERTEX_SHADER = '''#version 450
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
layout(set = 0, binding = 0, std430) readonly buffer Map { uint w[]; } map;
layout(set = 0, binding = 2, std430) buffer Io { uint w[]; } io;
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Word { uint v; };
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Vec4 { uvec4 v; };
uint g_last = 0u;
uint gvec[3];

uint gload1(uint lo, uint hi)
{
@LOAD@
@ADDR@
    return Word(packUint2x32(uvec2(hl, hh))).v;
}

uint gload4(uint lo, uint hi)
{
@LOAD4@
@ADDR@
    uvec4 q = Vec4(packUint2x32(uvec2(hl, hh))).v;
    gvec[0] = q.y; gvec[1] = q.z; gvec[2] = q.w;
    return q.x;
}

void main()
{
    uint lo = io.w[0], hi = io.w[1], blo = io.w[2], bhi = io.w[3];
    uint a0 = gload1(lo, hi);
    uint b0 = gload4(blo, bhi);
    io.w[8] = a0; io.w[9] = b0; io.w[10] = gvec[0]; io.w[11] = gvec[1]; io.w[12] = gvec[2];
    gl_Position = vec4(uintBitsToFloat(a0), uintBitsToFloat(b0), 0.0, 1.0);
}
'''.replace('@LOAD@', FIND_NEW.replace('@RET@', ' 0u')
   ).replace('@LOAD4@', FIND_NEW.replace('return@RET@;', '{ gvec[0] = 0u; gvec[1] = 0u; gvec[2] = 0u; return 0u; }')
   ).replace('@ADDR@', ADDR)


def do(*a):
    r = subprocess.run([str(x) for x in a], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    return r.stdout


def sim(m, table, io, mem_word_at, reads=None):
    """Full SPIR-V interpreter tracking io, physical stores, AND exact GMEM_LOG bitmap writes (glog dict)."""
    res = {v['binding']: v['id'] for v in m.resources()}
    mapvar, logvar, iovar = res[0], res.get(1), res[2]
    io, phys_stores, glog = dict(io), {}, {}
    glob = {i: (v[0] if len(v) == 1 else v) for i, (_, v) in m.consts.items()}
    for x in m.ins:
        op = x[0] & 0xffff
        if op in (41, 42): glob[x[2]] = op == 41
        elif op == spv.OP_CONSTANT_NULL:
            glob[x[2]] = (0,) * m.types[x[1]][3] if m.op(x[1]) == spv.OP_TYPE_VECTOR else 0
        elif op == spv.OP_CONSTANT_COMPOSITE: glob[x[2]] = tuple(glob[c] for c in x[3:])
    mem = {}
    for x in m.ins:
        if x[0] & 0xffff == spv.OP_VARIABLE and x[3] in (spv.SC_PRIVATE, spv.SC_OUTPUT):
            glob[x[2]] = ('v', x[2]); mem[('v', x[2])] = glob[x[4]] if len(x) > 4 else 0
        if x[0] & 0xffff == spv.OP_FUNCTION: break
    steps = [0]

    def call(f, args):
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        val = dict(glob)
        labels = {x[1]: k for k, x in enumerate(body) if x[0] & 0xffff == spv.OP_LABEL}
        for x, v in zip([x for x in body if x[0] & 0xffff == spv.OP_FUNCTION_PARAMETER], args):
            val[x[2]] = v
        k = next(i for i, x in enumerate(body) if x[0] & 0xffff == spv.OP_LABEL)
        blk = prev = None
        while True:
            steps[0] += 1
            assert steps[0] < 2_000_000, 'interpreter: too many steps'
            x = body[k]; op = x[0] & 0xffff; k += 1
            if op == spv.OP_LABEL: prev, blk = blk, x[1]; continue
            if op in (spv.OP_SELECTION_MERGE, spv.OP_LOOP_MERGE, 8, 317): continue
            if op == spv.OP_PHI: val[x[2]] = next(val[v] for v, p in zip(x[3::2], x[4::2]) if p == prev); continue
            if op == spv.OP_VARIABLE: val[x[2]] = ('v', (x[2], steps[0])); mem[val[x[2]]] = val.get(x[4]) if len(x) > 4 else 0; continue
            if op == spv.OP_BRANCH: k = labels[x[1]]; continue
            if op == spv.OP_BRANCH_CONDITIONAL: k = labels[x[2] if val[x[1]] else x[3]]; continue
            if op == spv.OP_RETURN_VALUE: return val[x[1]]
            if op == spv.OP_RETURN: return None
            if op == spv.OP_STORE:
                p = val[x[1]]
                if p[0] == 'io': io[p[1]] = val[x[2]]
                elif p[0] == 'phys': phys_stores[p[1]] = val[x[2]]
                elif p[0] == 'log': glog[p[1]] = val[x[2]]
                else: mem[p] = val[x[2]]
                continue
            r = x[2]
            if op == spv.OP_LOAD:
                p = val[x[3]]
                if p[0] == 'phys':
                    if m.op(x[1]) == spv.OP_TYPE_VECTOR:
                        vc = m.types[x[1]][3]
                        if reads is not None: reads.append((p[1], vc * 4))
                        val[r] = tuple(mem_word_at(p[1] + 4 * j) for j in range(vc))
                    else:
                        if reads is not None: reads.append((p[1], 4))
                        val[r] = mem_word_at(p[1])
                elif p[0] == 'map': val[r] = table[p[1]]
                elif p[0] == 'io': val[r] = io.get(p[1], 0)
                elif p[0] == 'log': val[r] = glog.get(p[1], 0)
                else:
                    if p in mem: val[r] = mem[p]
                    elif isinstance(p[1], tuple) and ('v', p[1][0]) in mem and isinstance(mem[('v', p[1][0])], tuple):
                        val[r] = mem[('v', p[1][0])][p[1][1]]
                    else: val[r] = 0
            elif op == spv.OP_ACCESS_CHAIN:
                b = val.get(x[3])
                if isinstance(b, tuple) and b[0] == 'phys': val[r] = b
                elif x[3] == mapvar: val[r] = ('map', val[x[5]])
                elif x[3] == iovar: val[r] = ('io', val[x[5]])
                elif x[3] == logvar: val[r] = ('log', val[x[5]])
                elif isinstance(b, tuple) and b[0] == 'v': val[r] = ('v', (b[1], val[x[4]]))
                else: raise AssertionError(f'access chain into {x[3]}')
            elif op == spv.OP_FUNCTION_CALL: val[r] = call(x[3], [val[i] for i in x[4:]])
            elif op in (spv.OP_BITCAST, spv.OP_COPY_OBJECT):
                v = val[x[3]]
                if isinstance(v, tuple) and m.op(x[1]) == spv.OP_TYPE_INT: val[r] = v[0] | (v[1] << 32)
                elif isinstance(v, tuple) and m.op(x[1]) == spv.OP_TYPE_POINTER: val[r] = ('phys', v[0] | (v[1] << 32))
                else: val[r] = v
            elif op == spv.OP_CONVERT_U_TO_PTR: val[r] = ('phys', val[x[3]])
            elif op == spv.OP_COMPOSITE_CONSTRUCT: val[r] = tuple(val[i] for i in x[3:])
            elif op == spv.OP_COMPOSITE_EXTRACT:
                v = val[x[3]]
                for i in x[4:]: v = v[i]
                val[r] = v
            elif op == 78:
                v = list(val[x[3]]); v[val[x[5]]] = val[x[4]]; val[r] = tuple(v)
            elif op == 154: val[r] = any(val[x[3]])
            elif op == 155: val[r] = all(val[x[3]])
            elif op == 168: val[r] = not val[x[3]]
            elif op == 200: val[r] = ~val[x[3]] & M
            elif op == spv.OP_SELECT:
                c, a1, a0 = (val[i] for i in x[3:6])
                if isinstance(c, tuple): a1, a0 = (v if isinstance(v, tuple) else (v,) * len(c) for v in (a1, a0))
                val[r] = tuple(p if q else z for q, p, z in zip(c, a1, a0)) if isinstance(c, tuple) else (a1 if c else a0)
            elif op == 241:   # OpAtomicOr on glog
                p = val[x[3]]; assert p[0] == 'log'
                old = glog.get(p[1], 0); glog[p[1]] = (old | val[x[6]]) & M; val[r] = old
            elif op == 227:   # OpAtomicLoad
                p = val[x[3]]; val[r] = glog.get(p[1], 0) if p[0] == 'log' else 0
            elif op == 151: val[r] = (val[x[3]] * val[x[4]] & M, val[x[3]] * val[x[4]] >> 32)
            elif op in cache.BIN: val[r] = cache.BIN[op](val[x[3]], val[x[4]])
            else: raise AssertionError(f'interpreter: opcode {op}')
    call(m.entry_function(), [])
    return io, phys_stores, {k: v for k, v in glog.items() if v}


def build_table_and_pools(tool, d, extra_pools=None, max_nodes=None):
    table, pools, sink = pool_table(300)
    # Two pools that touch on a 4 KiB boundary (pool 151 ends where pool 152 starts)
    s151, _, d151 = pools[150]; e2 = pools[151][0]
    table[151 * 8 + 2:151 * 8 + 4] = [e2 & M, e2 >> 32]
    pools[150] = (s151, e2, d151)
    # Inject special edge-case pools (sorted after pool 300)
    if extra_pools:
        base_idx = len(pools) + 1
        for k, (lo, hi, bda) in enumerate(extra_pools):
            delta = (bda - lo) & ((1 << 64) - 1)
            idx = base_idx + k
            table[idx * 8:idx * 8 + 6] = [lo & M, lo >> 32, hi & M, hi >> 32, delta & M, delta >> 32]
            pools.append((lo, hi, delta))
    (d / 'p').write_bytes(array.array('Q', [x for s, e, dl in pools for x in (s, e, (s + dl) & ((1 << 64) - 1))]).tobytes())
    args = [tool, 'table', d / 'p', d / 'q', hex(ZERO)]
    if max_nodes is not None: args.append(str(max_nodes))
    do(*args)
    paged = table + array.array('I', (d / 'q').read_bytes()).tolist()
    return table, paged, pools, sink


def check_reads_safe(tc, reads, pools, sink, before_reads=None):
    allowed_fb = set(before_reads) if before_reads is not None else set()
    for x, n in reads:
        if (x, n) in allowed_fb: continue
        ok = (ZERO <= x and x + n <= ZERO + 4096) or (sink <= x and x + n <= sink + 8192) or any(
            ((s + dl) & ((1 << 64) - 1)) <= x and x + n <= ((e + dl) & ((1 << 64) - 1)) for s, e, dl in pools)
        tc.assertTrue(ok, f'out-of-bounds physical read at {x:#x} (+{n})')


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val') and shutil.which('cc'), 'needs glslang, SPIRV-Tools and a C compiler')
class GmemPage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.td = tempfile.TemporaryDirectory()
        d = cls.d = Path(cls.td.name)
        (d / 't.c').write_text(TOOL)
        cls.tool = d / 't'
        do('cc', '-g', '-w', '-fsanitize=address,undefined', f'-I{VKA}', f'-I{VKA.parent}', f'-I{VKA.parent}/nvn',
           '-o', cls.tool, d / 't.c', *(VKA / f for f in ('vka_spvpatch.c', 'vka_spv_bcast.c')))
        # Edge-case pools appended after pool 300 (which ends well under 0x20_0000_0000):
        # 301: high >44-bit BDA (1<<46), proving 50-bit BDA works in page table (fixed from fdcbaad1's 44-bit limit)
        # 302: BDA >= 2^50 (must fall back cleanly to GMEM_MAP)
        # 303: non-4KiB aligned end (+0x2500 -> last page partial fallback)
        # 304: guest VA >= 2^40 (must fall back cleanly to GMEM_MAP)
        cls.extra = [
            (0x30_0000_0000, 0x30_0001_0000, (1 << 46) + 0x40000),
            (0x31_0000_0000, 0x31_0001_0000, (1 << 50) + 0x20000),
            (0x32_0000_1000, 0x32_0000_3500, 0x4_1000_1000),
            ((1 << 40) + 0x10000, (1 << 40) + 0x20000, 0x4_2000_0000),
        ]
        cls.table, cls.paged, cls.pools, cls.sink = build_table_and_pools(cls.tool, d, cls.extra)
        cls.mem_word = staticmethod(lambda a: 0 if ZERO <= a < ZERO + 4096 else word_at(a))

    @classmethod
    def tearDownClass(cls):
        cls.td.cleanup()

    def compile_glsl(self, name, src, run_cache=False, env='vulkan1.2'):
        p = self.d / name
        p.write_text(src)
        spv_path = p.with_suffix('.spv')
        do('glslangValidator', '-V', '--target-env', env, p, '-o', spv_path)
        m = spv.Module(spv_path.read_bytes())
        spv.promote_locals(m)
        spv.loop_pool_search(m)
        if run_cache:
            spv.cache_raw_loads(m, {next(v['id'] for v in m.resources() if v['binding'] == 0)})
        raw = m.data()
        spv_path.write_bytes(raw)
        do('spirv-val', '--target-env', 'vulkan1.3', spv_path)
        return spv.Module(raw), spv_path

    def patch_and_val(self, mode, in_spv, tag):
        out_spv = self.d / f'{tag}.spv'
        calls = int(do(self.tool, mode, in_spv, out_spv))
        do('spirv-val', '--target-env', 'vulkan1.3', out_spv)
        return spv.Module(out_spv.read_bytes()), calls

    def test_runs_and_stores_full_pipeline(self):
        """cache_raw_loads (1/2/4-word runs) + rawload + rawgroup + rawpage + STG with exact glog verification."""
        before, in_spv = self.compile_glsl('cs_run.comp', COMPUTE_RUN_AND_STORE, run_cache=True)
        after, calls = self.patch_and_val('full', in_spv, 'cs_run_after')
        self.assertGreaterEqual(calls, 5)   # single loads + 4-word/2-word ungrouped runs + STG store!
        cases = []
        for p in (1, 64, 151, 152, 300, 301, 302, 303, 304):
            s, e, _ = self.pools[p - 1]
            mid = ((s + e) // 2) & ~3
            far = self.pools[(p * 7) % 300][0] + 64
            # Include exact 4 KiB boundary straddlers (4092, 4093, 4094, 4095) and pool boundaries!
            page_edge = (s + 4096) if s + 4096 < e else e
            cases += [
                (s, mid, s + 16, far),
                (page_edge - 16, page_edge - 4, page_edge - 8, 0),
                (page_edge - 3, mid, page_edge - 2, s - 16),   # straddling 4 KiB boundary on loads & stores!
                (e - 16, e - 12, e - 4, (1 << 40) + 0x10020),  # touching pool 151->152 + partial pool 303 + >=2^40 store
                (e - 4, e - 8, e - 12, 0x31_0000_0040),        # >=2^50 BDA fallback store
                (0, self.sink, 0, (M << 32) | 0xffffff00),
            ]
        for a, b, st1, st2 in cases:
            io = {0: a & M, 1: a >> 32, 2: b & M, 3: b >> 32, 4: st1 & M, 5: st1 >> 32, 6: st2 & M, 7: st2 >> 32}
            reads = []
            w_io, w_st, w_log = sim(before, self.table, io, self.mem_word)
            g_io, g_st, g_log = sim(after, self.paged, io, self.mem_word, reads=reads)
            self.assertEqual(g_io, w_io, f'io mismatch a={a:#x} b={b:#x}')
            self.assertEqual(g_st, w_st, f'store mismatch st1={st1:#x} st2={st2:#x}')
            self.assertEqual(g_log, w_log, f'glog bitmap mismatch st1={st1:#x} st2={st2:#x}')
            check_reads_safe(self, reads, self.pools, self.sink)

    def test_direct_wide_uvec2_uvec4_and_stg(self):
        """Direct GlobalToStorage 1-word, uvec2, uvec4 (Private-split + vector-return) and STG without rawload/rawgroup."""
        before, in_spv = self.compile_glsl('cs_wide.comp', DIRECT_WIDE_SHADER, run_cache=False)
        after, calls = self.patch_and_val('direct', in_spv, 'cs_wide_after')
        self.assertEqual(calls, 7)   # gload1 + gload2 + gload4 + gload4_ret + 3 gstore calls!
        # Also test with vka_spv_rawload -> vka_spv_rawpage
        after_rl, calls_rl = self.patch_and_val('rl_rp', in_spv, 'cs_wide_rl_rp')
        self.assertGreaterEqual(calls_rl, 6)
        # Test exact 4B, 8B, and 16B page-boundary straddling offsets (4080..4095) across touching pools & unmapped edges!
        s151, e151, _ = self.pools[150]
        s301, _, _ = self.pools[300]   # >44-bit BDA
        s302, _, _ = self.pools[301]   # >=2^50 BDA (fallback)
        s303, e303, _ = self.pools[302]   # partial tail page
        s304, _, _ = self.pools[303]   # >=2^40 guest VA
        edge = s151 + 4096
        cases = [
            (s151, s301 + 32, s301 + 16, s302 + 16),
            (edge - 16, edge - 12, edge - 12, s303 + 0x2000),   # 16B exact fit vs straddling!
            (edge - 12, edge - 8, s303 + 0x24f0, s304 + 0x100), # 16B straddles, 8B straddles/fits, partial & high VA
            (edge - 8, edge - 4, edge - 4, 0),
            (edge - 4, e151 - 12, e151 - 4, s151 - 64),         # crosses pool 151 -> pool 152!
            (e151 - 8, e151 - 4, 0, s301 + 4092),
            (edge - 3, edge - 1, edge - 2, s302 + 4092),        # unaligned straddling 4 KiB page!
            (0, self.sink, s304 + 0x200, 0x7fff_ffff_f000),     # unmapped + 48-bit VA
        ]
        for mod in (after, after_rl):
            for a, b, st1, st2 in cases:
                io = {0: a & M, 1: a >> 32, 2: b & M, 3: b >> 32, 4: st1 & M, 5: st1 >> 32, 6: st2 & M, 7: st2 >> 32}
                w_reads, reads = [], []
                w_io, w_st, w_log = sim(before, self.table, io, self.mem_word, reads=w_reads)
                g_io, g_st, g_log = sim(mod, self.paged, io, self.mem_word, reads=reads)
                self.assertEqual(g_io, w_io, f'wide io mismatch a={a:#x} b={b:#x}')
                self.assertEqual(g_st, w_st, f'wide store mismatch st1={st1:#x} st2={st2:#x}')
                self.assertEqual(g_log, w_log, f'wide glog mismatch st1={st1:#x} st2={st2:#x}')
                check_reads_safe(self, reads, self.pools, self.sink, before_reads=w_reads)

    def test_vertex_shader_supported(self):
        """Vertex shaders (ExecutionModel 0) must be rewritten by vka_spv_rawpage (both scalar and wide uvec4)."""
        before, in_spv = self.compile_glsl('vs_raw.vert', VERTEX_SHADER, run_cache=False)
        after, calls = self.patch_and_val('full', in_spv, 'vs_raw_after')
        self.assertEqual(calls, 2)
        s1, e1, _ = self.pools[0]; s301 = self.pools[300][0]; s304 = self.pools[303][0]
        for a, b in [(s1, s301 + 4080), (s1 + 4092, s301 + 4084), (0, s304 + 16), (e1 - 4, s1 + 4088)]:
            io = {0: a & M, 1: a >> 32, 2: b & M, 3: b >> 32}
            reads = []
            w_io, _, _ = sim(before, self.table, io, self.mem_word)
            g_io, _, _ = sim(after, self.paged, io, self.mem_word, reads=reads)
            self.assertEqual(g_io, w_io, f'VS mismatch a={a:#x} b={b:#x}')
            check_reads_safe(self, reads, self.pools, self.sink)

    def test_node_cap_and_pool_unmap_remap_invalidation(self):
        """Node-cap overflow falls back safely, and rebuilding the table after unmap/remap purges stale BDAs."""
        before, in_spv = self.compile_glsl('cs_cap.comp', DIRECT_WIDE_SHADER, run_cache=False)
        after, _ = self.patch_and_val('direct', in_spv, 'cs_cap_after')
        # 1) Severe node cap (max_nodes=4: only 2 mapped chunks, rest fall back to GMEM_MAP)
        t_cap, p_cap, pools_cap, sink_cap = build_table_and_pools(self.tool, self.d, self.extra, max_nodes=4)
        for p in (1, 151, 300, 301, 302):
            s = pools_cap[p - 1][0] + 32
            io = {0: s & M, 1: s >> 32, 2: (s + 16) & M, 3: (s + 16) >> 32, 4: s & M, 5: s >> 32, 6: 0, 7: 0}
            w_io, w_st, w_log = sim(before, t_cap, io, self.mem_word)
            g_io, g_st, g_log = sim(after, p_cap, io, self.mem_word)
            self.assertEqual((g_io, g_st, g_log), (w_io, w_st, w_log), f'capped pool {p}')
        # 2) Unmap pool 10 and remap pool 20 to a brand-new physical BDA -> stale BDA must NEVER be read
        table2, pools2, sink2 = pool_table(40)
        remapped_addr = pools2[19][0] + 64
        unmapped_addr = pools2[9][0] + 64
        # Remove pool 10 and shift pool 20's BDA by +0x10_0000
        del pools2[9]
        s20, e20, d20 = pools2[18]
        pools2[18] = (s20, e20, d20 + 0x10_0000)
        table2 = [M] * (8192 * 8)
        table2[0:8] = [0, 0, 0, 0, 0, 0, sink2 & M, sink2 >> 32]
        for k, (lo, hi, dl) in enumerate(pools2, 1):
            table2[k * 8:k * 8 + 6] = [lo & M, lo >> 32, hi & M, hi >> 32, dl & M, dl >> 32]
        (self.d / 'p2').write_bytes(array.array('Q', [x for s, e, dl in pools2 for x in (s, e, (s + dl) & ((1 << 64) - 1))]).tobytes())
        do(self.tool, 'table', self.d / 'p2', self.d / 'q2', hex(ZERO))
        paged2 = table2 + array.array('I', (self.d / 'q2').read_bytes()).tolist()
        io = {0: unmapped_addr & M, 1: unmapped_addr >> 32, 2: remapped_addr & M, 3: remapped_addr >> 32,
              4: remapped_addr & M, 5: remapped_addr >> 32, 6: unmapped_addr & M, 7: unmapped_addr >> 32}
        reads = []
        w_io, w_st, w_log = sim(before, table2, io, self.mem_word)
        g_io, g_st, g_log = sim(after, paged2, io, self.mem_word, reads=reads)
        self.assertEqual((g_io, g_st, g_log), (w_io, w_st, w_log))
        check_reads_safe(self, reads, pools2, sink2)

    def test_page_table_c_invariants(self):
        """vka_gmem_pages C invariants: 50-bit BDA, 13-bit entry index, partial pages, overlap isolation, unsorted & node cap."""
        do(self.tool, 'selftest')

    def test_i64_ptr_compatibility(self):
        """vka_spv_rawpage works cleanly both before and after vka_spv_i64_ptr (devices without shaderInt64)."""
        before, in_spv = self.compile_glsl('cs_i64.comp', DIRECT_WIDE_SHADER, run_cache=False)
        for mode in ('rp_i64', 'i64_rp'):
            after, calls = self.patch_and_val(mode, in_spv, f'cs_{mode}')
            self.assertEqual(calls, 7)
            s = self.pools[10][0] + 64
            io = {0: s & M, 1: s >> 32, 2: (s + 16) & M, 3: (s + 16) >> 32, 4: s & M, 5: s >> 32, 6: 0, 7: 0}
            w_io, w_st, w_log = sim(before, self.table, io, self.mem_word)
            g_io, g_st, g_log = sim(after, self.paged, io, self.mem_word)
            self.assertEqual((g_io, g_st, g_log), (w_io, w_st, w_log), mode)


if __name__ == '__main__':
    unittest.main()
