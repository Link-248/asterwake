#!/usr/bin/env python3
"""Every kind of call from 32-bit code into the host, once: kinds.py <output folder>.

Writes kinds.c (the 32-bit caller), kinds_host.h (host functions with the same prototypes in the host's types) and arm32_thunks.h (the real table plus these functions).
Both sides are compiled by clang, so a wrong register, stack place or width in the generated thunks shows as a wrong value."""
import pathlib, sys

from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[3])); import prepare  # noqa: F401 (its folders)
import arm32_thunks as t

GUEST = dict(i='u32', s='int', u='u32', n='int', l='u64', f='float', d='double', P='void *', Z='u32 *', Q='u32 *', A='void *const *', C='void *', O='struct buf *', G='u64 *', H='void *', X='void *')
GUEST_RET = dict(v='void', i='u32', l='u64', f='float', d='double', P='void *', S='const char *', R='struct r2', b='unsigned char', h='unsigned short', B='signed char', W='short', O='struct buf *')
HOST_RET = {**t.RET_TYPE, 'O': 'void *'}
COUNT = 3


def value(k, i): return (0x9E3779B1 * (k * 17 + i + 1)) & 0xffffffff


def pair(k, sig):
    ret, kinds = sig.split('_'); kinds = t.split_kinds(kinds)
    counts = {int(x[1:]) for x in kinds if x[0] in 'AG'}
    pre, args, after, checks = [], [], [], []
    for i, x in enumerate(kinds):
        v, a = value(k, i), f'a{i}'
        if i in counts: v = COUNT
        if x in 'isun':
            args.append({'i': f'{v}u', 'u': f'{v}u', 's': f'(int){v}u', 'n': f'(int){v}u'}[x])
            checks.append(f'{a} == ' + {'i': f'{v}u', 'u': f'(uint64_t){v}u', 's': f'(int32_t){v}u', 'n': f'(int64_t)(int32_t){v}u'}[x])
        elif x == 'l': args.append(f'{v << 32 | v ^ 0xffffffff}ull'); checks.append(f'{a} == {v << 32 | v ^ 0xffffffff}ull')
        elif x in 'fd': args.append(f'{v % 4096}.5{"f" if x == "f" else ""}'); checks.append(f'{a} == {v % 4096}.5')
        elif x in 'PHX': pre.append(f'u32 w{i} = {v}u;'); args.append(f'&w{i}'); checks.append(f'*(uint32_t *){a} == {v}u')
        elif x in 'ZQ':
            pre.append(f'u32 w{i}[2] = {{{v if x == "Z" else 0}u, {v}u}};'); args.append(f'w{i}'); after.append(f'w{i}[1] == {v}u')
            if x == 'Z': checks.append(f'*(uint64_t *){a} == {v}u && (*(uint64_t *){a} = {v ^ 1}u)'); after.append(f'w{i}[0] == {v ^ 1}u')
            else: checks.append(f'!*(void **){a} && (*(void **){a} = &g_kind_object[{i}])'); after.append(f'TOKEN(w{i}[0])')
        elif x[0] == 'A':
            pre.append(f'u32 w{i}[{COUNT}] = {{{", ".join(f"{v ^ j}u" for j in range(COUNT))}}}; void *p{i}[{COUNT}] = {{{", ".join(f"&w{i}[{j}]" for j in range(COUNT))}}};'); args.append(f'p{i}')
            checks += [f'*((uint32_t **){a})[{j}] == {v ^ j}u' for j in range(COUNT)]
        elif x[0] == 'G':
            pre.append(f'u64 w{i}[{2 * COUNT}] = {{{", ".join(f"{v << 32 | j}ull, {(v ^ 1) << 32 | j + 7}ull" for j in range(COUNT))}}};'); args.append(f'w{i}')
            checks += [f'((uint64_t *){a})[{2 * j}] == {v << 32 | j}ull && ((uint64_t *){a})[{2 * j + 1}] == {j + 7}' for j in range(COUNT)]
        elif x == 'C': args.append('kind_callback'); checks.append(f'((uint32_t (*)(void *, uint32_t)){a})(arm32_ptr(arm32_thread_ctx()->r[13]), {v}u) == {(v + 7) & 0xffffffff}u')
        elif x[0] == 'O':
            pre.append(f'u32 w{i} = {v}u; struct buf b{i} = {{0, &w{i}, {v}u, 5, (void *)3}};'); args.append(f'&b{i}')
            checks.append(f'*(uint32_t *)((kind_buf *){a})->data == {v}u && ((kind_buf *){a})->cap == {v}u && ((kind_buf *){a})->size == 5 && (((kind_buf *){a})->size = 6)'); after.append(f'b{i}.size == 6 && b{i}.data == &w{i} && b{i}.cap == {v}u')
        else: raise SystemExit(f'kinds.py: no test for {x}')
    v, r = value(k, 99), ret[0]
    n = int(ret[1:]) if r == 'M' else 0
    guest_type = f'struct r{n}w' if n else GUEST_RET[r]; host_type = f'struct_{ret}' if n else HOST_RET[r]
    back, expect = {'v': ('', '1'), 'i': (f'{v}u', f'x == {v}u'), 'l': (f'{v << 32 | v ^ 0xffffffff}ull', f'x == {v << 32 | v ^ 0xffffffff}ull'), 'f': ('2.5f', 'x == 2.5f'), 'd': ('-3.5', 'x == -3.5'), 'P': ('&g_kind_object[1]', 'TOKEN((u32)x)'),
                    'S': ('"kind"', "x[0] == 'k' && x[3] == 'd' && !x[4]"), 'R': (f'{v << 32 | 9}ull', f'x.w[0] == 9 && x.w[1] == {v}u'), 'b': ('200', 'x == 200'), 'h': ('50000', 'x == 50000'), 'B': ('-100', 'x == -100'), 'W': ('-30000', 'x == -30000'),
                    'O': ('kind_object()', 'x->cap == 0x1234'), 'M': (f'(struct_{ret}){{{{{", ".join(f"{v ^ j}u" for j in range(n))}}}}}', ' && '.join(f'x.w[{j}] == {v ^ j}u' for j in range(n)))}[r]
    prototype = lambda types: ', '.join(types) or 'void'
    guest = (f'{guest_type} kind_{sig}({prototype(GUEST[x[0]] for x in kinds)});\nstatic int call_{sig}(void) {{ {" ".join(pre)} ' + (f'{guest_type} x = ' if r != 'v' else '') + f'kind_{sig}({", ".join(args)}); return {" && ".join([*after, expect])}; }}')
    host = (f'HLE("kind_{sig}", {host_type}, h_kind_{sig}' + ''.join(f', {t.HOST_TYPE[x[0]]} a{i}' for i, x in enumerate(kinds)) + (', void' if not kinds else '') + f') {{ g_kind_calls++; ' + ' '.join(f'KIND({k}, {i}, {c});' for i, c in enumerate(checks)) + f' return {back}; }}')
    return guest, host


def main():
    out = pathlib.Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
    entries, unknown, stale = t.collect()
    assert not unknown and not stale, (unknown, stale)
    _, sigs = t.header(entries)
    entries.update({f'kind_{s}': (f'kind_{s}', s, 0) for s in sigs})
    (out / 'arm32_thunks.h').write_text(t.header(entries)[0])
    pairs = [pair(k, s) for k, s in enumerate(sigs)]
    sizes = sorted({int(s.split('_')[0][1:]) for s in sigs if s[0] == 'M'})
    (out / 'kinds.c').write_text('\n'.join([
        'typedef unsigned long long u64; typedef unsigned u32;', 'struct buf { void *next, *data; u32 cap, size; void *tag; }; struct r2 { u32 w[2]; };', *(f'struct r{n}w {{ u32 w[{n}]; }};' for n in sizes),
        '#define TOKEN(v) ((v) >= 0x09000000u && (v) < 0x0A000000u)', 'static u32 kind_callback(void *p, u32 v) { return p ? v + 7 : 0; }', *(g for g, _ in pairs),
        'static int (*const calls[])(void) = {' + ', '.join(f'call_{s}' for s in sigs) + '};',
        'int kinds(void) { for (int i = 0; i < (int)(sizeof calls / sizeof *calls); i++) if (!calls[i]()) return i + 1; return 0; }', '']))
    (out / 'kinds_host.h').write_text('\n'.join([
        '#include "guest/arm32_bridge.h"', f'enum {{ KINDS = {len(sigs)} }};', 'static int g_kind_calls, g_kind_wrong; static uint64_t g_kind_object[64];', 'typedef struct { void *next, *data; uint64_t cap, size; void *tag; } kind_buf;',
        'static const char *const g_kind_name[] = {' + ', '.join(f'"{s}"' for s in sigs) + '};', *(f'typedef struct {{ uint32_t w[{n}]; }} struct_M{n};' for n in sizes),
        '#define KIND(k, i, ok) do { if (!(ok)) { g_kind_wrong++; fprintf(stderr, "kind %s: check %d is wrong\\n", g_kind_name[k], i); } } while (0)',
        'static void *kind_object(void) { static uint32_t at; static const arm32_layout l = {"ppzzp"}; if (!at) { at = arm32_alloc_aux(20, 8); ((uint32_t *)arm32_ptr(at))[2] = 0x1234; } return arm32_object(at, &l); }',
        *(h for _, h in pairs), '']))


if __name__ == '__main__': main()
