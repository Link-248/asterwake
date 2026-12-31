#!/usr/bin/env python3
"""Generate the calls from a 32-bit game's code into the host: arm32_thunks.py <out.h> | --list

Every host function (HLE*, NVN* in runtime) gets the name a 32-bit SDK gives it and a thunk that fetches the arguments from where the 32-bit calling convention
(AAPCS32, hard float) puts them and calls the function with its own C types. One thunk per combination of argument kinds. The names and most kinds come from nxnative's
arm32_types.py. A function this file cannot place stops it: it needs a hand-written call in runtime/guest/arm32_custom.c (CUSTOM) or a reason to be left to the SDK (LEFT).

Kinds: i / s 32-bit value; u / n 32-bit value the host takes as an unsigned / signed 64-bit one (size_t, ptrdiff_t); l 64-bit value; f d float, double; P pointer;
Z pointer to a size_t the host writes; Q pointer to a pointer or handle the host reads and writes; H X a file handle, X closes it; A<n> array of pointers the host reads, its length
is argument n; G<n> the same for NVNbufferRange; C a function of the game's that the host calls back. A pointer to something outside the game's window is a token for the game (arm32_out() in arm32_bridge.c), which every pointer argument takes back. Results: also v none, b h 8 and 16-bit unsigned, B W signed, S string,
R a 64-bit struct, which AAPCS32 returns in memory, M<n> a struct of n words, the same.
O<n> is an object that holds pointers or sizes, so that the host's 64-bit layout differs from the game's: the host gets a copy in its own layout that belongs to the game's address for
good (OBJECTS, arm32_object() in arm32_bridge.c)."""
import itertools, pathlib, re, sys

from arm32_types import classify_param, classify_ret, parse_mangled_params, split_mangled_head_tail

REPO = pathlib.Path(__file__).resolve().parents[2]
HOST_TYPE = dict(i='uint32_t', s='int32_t', u='uint64_t', n='int64_t', l='uint64_t', f='float', d='double', P='void *', Z='void *', Q='void *', A='void *', C='void *', O='void *', G='void *', H='uint64_t', X='uint64_t')
RET_TYPE = dict(v='void', i='uint32_t', l='uint64_t', f='float', d='double', P='void *', S='const char *', R='uint64_t', b='uint8_t', h='uint16_t', B='int8_t', W='int16_t')
WIDE = re.compile(r'\b(size_t|uintptr_t|uint64_t|unsigned long)\b')
WIDE_SIGNED = re.compile(r'\b(ssize_t|ptrdiff_t|intptr_t|int64_t|long)\b')
NARROW = re.compile(r'\b(bool|_Bool|char|short|u?int8_t|u?int16_t|NVNboolean)\b')
POINTER_TYPES = ('NVNnativeWindow', 'NVNsubroutineLinkageMapPtr', 'PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC')
VALUE = re.compile(r'^(const )?(unsigned|int|float|double|long|short|char|bool|_Bool|size_t|ssize_t|ptrdiff_t|u?intptr_t|u?int\d+_t|Result|NVN(?!nativeWindow|subroutineLinkageMapPtr)\w+)\b')
NARROW_RET = (('b', r'\b(bool|_Bool|uint8_t|unsigned char|NVNboolean)\b'), ('h', r'\b(uint16_t|unsigned short)\b'), ('B', r'\b(int8_t|char|signed char)\b'), ('W', r'\b(int16_t|short)\b'))

# Left to the game's own SDK, by host name (a pattern each), with the reason
LEFT = {}
# Pointers to pointers that the host does not read, or reads as an array: by host name, a kind for each parameter that needs one
KINDS = {}
# Objects: the host's type, and its fields (arm32_exceptions.py)
OBJECTS = {}
# Structs returned by value: the host's type, and its size in bytes
STRUCT_RESULTS = {}
# Bound to a function of the SDK's own, by host name
STANDS_IN = {}
# Names only 32-bit SDKs have, with the host function that serves them
NAMES = {}
# Hand-written in runtime/guest/arm32_custom.c as custom_<key>, by host name
CUSTOM = {}
exec((REPO / 'prepare/rewrite/arm32_exceptions.py').read_text())


def balanced(text, start):
    """The text between the bracket at start and its partner."""
    depth, i, quote = 0, start, None
    while i < len(text):
        c = text[i]
        if quote:
            if c == '\\': i += 1
            elif c == quote: quote = None
        elif c in '"\'': quote = c
        elif c == '(': depth += 1
        elif c == ')':
            depth -= 1
            if not depth: return text[start + 1:i]
        i += 1
    raise SystemExit(f'arm32_thunks: no closing bracket after {text[start - 40:start + 40]!r}')


def split_args(text):
    out, cur, depth, quote, i = [], '', 0, None, 0
    text = re.sub(r'//[^\n]*|/\*.*?\*/', '', text, flags=re.S) if '"' not in text else text
    while i < len(text):
        c = text[i]
        if quote:
            if c == '\\': cur += c; i += 1; c = text[i]
            elif c == quote: quote = None
        elif c == '"': quote = c
        elif c in '([{': depth += 1
        elif c in ')]}': depth -= 1
        if c == ',' and not depth and not quote: out.append(cur.strip()); cur = ''
        else: cur += c
        i += 1
    return [*out, cur.strip()]


def declarations():
    """(kind, host name, result type, parameters, file) of every host function; for an alias the result type is its target."""
    head = re.compile(r'(?m)^[ \t]*(HLE_FORCE_ALIAS|HLE_FORCE_BIG|HLE_FORCE|HLE|NVN_NOPROTO|NVN)\(')
    naked = set()
    for f in sorted((REPO / 'runtime').rglob('*.c')):
        if 'tests' in f.parts or 'gen' in f.parts: continue
        text = f.read_text(errors='replace')
        source, text = text, re.sub(r'(?m)^#define(?:[^\n]*\\\n)*[^\n]*$', '', text) + '\n'.join(macro_uses(text))
        naked.update(re.findall(r'(\w+)\([^()\n]*\)\s*__attribute__\(\(naked', source))
        for m in head.finditer(text):
            a = split_args(balanced(text, m.end() - 1))
            kind = m[1]
            if kind.startswith('NVN'): yield kind, a[0], a[1], a[2:], f.name
            else:
                name = ''.join(re.findall(r'"([^"]*)"', a[0]))
                if kind == 'HLE_FORCE_ALIAS': yield kind, name, a[1].strip('"'), [], f.name
                elif kind == 'HLE': yield kind, name, a[1], a[3:], f.name
                else:
                    if a[3] in naked and name not in CUSTOM: raise SystemExit(f'arm32_thunks: {name} ({f.name}) is written in assembly for 64-bit callers: it needs a CUSTOM')
                    yield kind, name, a[2], a[4:], f.name
        if f.name == 'hle_nvn.c':
            nops = re.search(r'static const char \*const g_nops\[\]\s*=\s*\{([^}]+)\}', source)
            for n in re.findall(r'"(nvn\w+)"', nops[1]) if nops else []: yield 'NVN', n, 'void', [], f.name


def result_kind(ret, name):
    if ret in POINTER_TYPES: return 'P'
    if ret in STRUCT_RESULTS: return f'M{STRUCT_RESULTS[ret] // 4}'
    if ret.rstrip('* ') in OBJECTS and '*' in ret: return f'O{list(OBJECTS).index(ret.rstrip("* "))}'
    k = classify_ret(ret, name)
    if k == 'i':
        for narrow, pattern in NARROW_RET:
            if re.search(pattern, ret): return narrow
    return k


def host_kinds(kinds, params, name):
    """The generator's 32-bit value kinds, widened where the host's own parameter has 64 bits."""
    out = []
    for i, (k, p) in enumerate(zip(kinds, params)):
        if k in 'is' and '*' not in p: k = 'u' if WIDE.search(p) else 'n' if WIDE_SIGNED.search(p) else k
        elif re.fullmatch(r'void \*\*\s*\w+|uintptr_t \*\s*\w+', p): k = 'Q'
        elif re.fullmatch(r'ptrdiff_t \*\s*\w+', p): k = 'Z'
        if p.replace('const ', '').split(' ')[0] in POINTER_TYPES or re.fullmatch(r'uintptr_t \w+', p): k = 'P'
        o = re.fullmatch(r'(?:const )?(\w+) \*\s*\w+', p)
        if o and o[1] in OBJECTS: k = f'O{list(OBJECTS).index(o[1])}'
        out.append(KINDS.get(name, {}).get(i, k))
    return ''.join(out)


def split_kinds(kinds): return re.findall(r'[A-Za-z]\d*', kinds)


def long_letters(name):
    """Where a mangled name says unsigned long or long (m, l). On the console's 64-bit side size_t and uint64_t are both m, int64_t is l."""
    i, out = 2 if name.startswith('_Z') else len(name), []
    while i < len(name):
        c, rest = name[i], name[i:]
        special = re.match(r'S(?:[0-9A-Z]*_|[tabsiod])|T\d*_|[CD]\d|D[snipaTtu]', rest)
        if c.isdigit(): n = re.match(r'\d+', rest)[0]; i += len(n) + int(n)
        elif special: i += len(special[0])
        elif c == 'L' and rest[1].islower():   # a template's value: its type, the digits, E
            if rest[1] in 'ml': out.append(i + 1)
            i = name.index('E', i) + 1
        else:
            if c in 'ml': out.append(i)
            i += 1
    return out


def variants(name, params, kinds):
    """The names a 32-bit SDK can give this function, with the kinds that go with each: size_t is unsigned int there (j), uint64_t unsigned long long (y), int64_t long long (x).
    Which of the first two an m stands for is not in the name, so every combination is made."""
    letters = long_letters(name); wide = [i for i in letters if name[i] == 'm']
    if not letters: return []
    if len(wide) > 6: raise SystemExit(f'arm32_thunks: too many combinations for {name}')
    head, tail = split_mangled_head_tail(name)
    types = parse_mangled_params(tail) if tail else []
    if ''.join(types) != tail: raise SystemExit(f'arm32_thunks: cannot read the parameters of {name}: {types}')
    types = [] if types == ['v'] else types; result = head.endswith('EE')   # a template: its result type comes first
    # A method can omit unused trailing arguments in the host. Its explicit self still precedes every type in the name.
    if result: first = -1
    elif params and re.fullmatch(r'(?:const )?void \*\s*self', params[0]): first = 1
    else: first = max(0, len(params) - len(types))   # more parameters than types: the object
    starts = [len(head) + sum(map(len, types[:i])) for i in range(len(types))]
    out = []
    for choice in itertools.product('jy', repeat=len(wide)):
        to = {**dict(zip(wide, choice)), **{i: 'x' for i in letters if name[i] == 'l'}}
        ks, pointer = list(kinds), None
        for i, (t, at) in enumerate(zip(types, starts)):
            if not 0 <= i + first < len(params) or i + first in KINDS.get(name, {}): continue   # the host may leave the last ones out
            p = params[i + first]
            if ks[i + first] in ('P', 'Q') and (t == 'm' or 'uintptr_t' in p): continue   # an address
            if t == 'm': ks[i + first] = 'u' if to[at] == 'j' else 'l'
            elif t == 'l': ks[i + first] = 'l'
            elif t in ('Pm', 'Rm'): pointer = to[at + 1]
            if (t in ('Pm', 'Rm') or t[0] == 'S' and pointer and re.match(r'(size_t|uint64_t|unsigned long) \*', p)): ks[i + first] = 'Z' if pointer == 'j' else 'P'
        out.append((''.join(to.get(i, c) for i, c in enumerate(name)), ks))
    return out


def macro_uses(text):
    """The file's function-like macros that produce takeovers, including wrappers of other macros."""
    if 'HLE_FORCE' not in text or '#define' not in text: return
    flat = text.replace('\\\n', ' ')
    quoted = r'"(?:\\.|[^"\\\n])*"'
    flat = re.sub(quoted + r'|//[^\n]*|/\*.*?\*/', lambda m: m[0] if m[0].startswith('"') else ' ', flat, flags=re.S)
    define = re.compile(r'(?m)^#define (\w+)\(([^)]*)\)(.*)$')
    defs = {m[1]: ([n.strip() for n in m[2].split(',')], m[3]) for m in define.finditer(flat)}
    calls = {'HLE_FORCE', 'HLE_FORCE_BIG'}
    while more := {n for n, (_, body) in defs.items() if n not in calls and calls.intersection(re.findall(r'\b(\w+)\(', body))}:
        calls.update(more)
    names = calls.intersection(defs)
    if not names: return
    use = re.compile(quoted + r'|\b(' + '|'.join(sorted(names)) + r')\(')

    def expand(source, active):
        for m in use.finditer(source):
            if not m[1] or m[1] in active: continue
            args, template = defs[m[1]]
            given = split_args(balanced(source, m.end() - 1))
            fixed = len(args) - 1 if args[-1] == '...' else len(args)
            values = {**dict(zip(args[:fixed], given)), '__VA_ARGS__': ', '.join(given[fixed:])}
            body = re.sub(r'(?<!#)#\s*(\w+)', lambda w, v=values: f'"{v.get(w[1], w[1])}"', template)
            body = re.sub(quoted + r'|\b\w+\b', lambda w, v=values: v.get(w[0], w[0]), body)
            body = re.sub(r'\s*##\s*', '', body)
            yield re.sub(r'\bHLE_FORCE', '\nHLE_FORCE', body)
            yield from expand(body, active | {m[1]})

    yield from expand(define.sub('', flat), set())


def problem(name, params, kinds):
    if any('...' in p for p in params): return 'a variable argument list'
    for i, (p, k) in enumerate(zip(params, kinds)):
        if i in KINDS.get(name, {}): continue
        if '(*' in p or re.search(r'\bPFNNVN\w+PROC\b|\w+_cb\d?\b', p): return f'a function pointer: {p}'
        if (p.count('*') >= 2 or '[' in p or k == 'Q' and 'Handle' not in name) and not re.fullmatch(r'(void \*|uintptr_t )\*\s*\w+', p): return f'a pointer to pointers: {p}'
        if '*' not in p and p.split(' ')[0] not in POINTER_TYPES and not VALUE.search(p): return f'a type this file does not know: {p}'
    ints = [p for p, k in zip(params, kinds) if k not in 'fd']
    if len(ints) > 8 and any('*' not in p and NARROW.search(p) for p in ints[8:]): return 'a narrow argument on the stack'
    return None


def collect():
    entries, unknown, used = {}, [], set()
    for kind, name, ret, params, where in declarations():
        if not name.isidentifier(): unknown.append(f'{where}: a name this file cannot read: {name!r}'); continue
        if name in KINDS: used.add(name)
        left = next((p for p in LEFT if re.fullmatch(p, name)), None)
        if left: used.add(left); continue
        if name in STANDS_IN: used.add(name); kind, ret = 'HLE_FORCE_ALIAS', STANDS_IN[name]
        params = [' '.join(p.split()) for p in params if p and p != 'void']
        force = int(kind.startswith('HLE_FORCE'))
        if kind == 'HLE_FORCE_ALIAS':
            targets, names = ([n, *(v for v, _ in variants(n, [], []))] for n in (ret, name))
            if len(names) != len(targets): raise SystemExit(f'arm32_thunks: {name} and {ret} differ in their 64-bit parameters')
            for n, t in zip(names, targets): entries.setdefault(n, (t, None, 2))
            continue
        kinds = [classify_param(p, name, i) for i, p in enumerate(params)]
        custom = CUSTOM.get(name)
        why = None if custom else problem(name, params, kinds)
        if why: unknown.append(f'{where}: {name}: {why}'); continue
        if custom: used.add(name)
        if not custom and '*' not in ret and ret not in POINTER_TYPES and ret not in STRUCT_RESULTS and not re.search(r'^void$', ret) and not VALUE.search(ret): unknown.append(f'{where}: {name}: a result type this file does not know: {ret}'); continue
        rk = result_kind(ret, name)
        ks = split_kinds(host_kinds([k or 'i' for k in kinds], params, name))
        for n, k in variants(name, params, ks) or [(name, ks)]: entries.setdefault(n, (name, custom or f"{rk}_{''.join(k)}", force))
    for n, host in NAMES.items():
        if host in entries: entries.setdefault(n, entries[host])
        else: unknown.append(f'NAMES: no {host}')
    stale = [k for k in (*LEFT, *CUSTOM, *KINDS, *STANDS_IN) if k not in used]
    return entries, unknown, stale


def places(kinds, ret):
    """Where AAPCS32 with hard float puts each argument: ('r', n), ('s', n) or ('m', stack offset)."""
    core, stack, free, out = 1 if ret[0] in 'RM' else 0, 0, list(range(16)), []
    for k in kinds:
        if k in 'fd':
            n = next((s for s in free if k == 'f' or (s % 2 == 0 and s + 1 in free)), None)
            if n is not None:
                free = [s for s in free if s != n and not (k == 'd' and s == n + 1)]
                out.append(('s', n)); continue
            free = []
            size = 8 if k == 'd' else 4
        else:
            size = 8 if k == 'l' else 4
            if size == 8: core += core & 1
            if core * 4 + size <= 16: out.append(('r', core)); core += size // 4; continue
            core = 4
        stack = (stack + size - 1) & -size
        out.append(('m', stack)); stack += size
    return out


def fetch(kind, place):
    where, n = place
    if kind in 'fd': return f'arm32_{kind}(' + (f'c->v + {n * 4})' if where == 's' else f'STACK({n}))')
    if kind == 'l': return f'(c->r[{n}] | (uint64_t)c->r[{n + 1}] << 32)' if where == 'r' else f'*(const uint64_t *)STACK({n})'
    v = f'c->r[{n}]' if where == 'r' else f'*(const uint32_t *)STACK({n})'
    return {'i': v, 'u': v, 's': f'(int32_t){v}', 'n': f'(int32_t){v}', 'P': f'arm32_in({v})', 'Z': v, 'Q': v, 'H': f'arm32_handle({v})', 'X': v, 'A': v, 'G': v, 'C': f'arm32_callback({v})', 'O': f'arm32_object({v}, &g_objects[{kind[1:]}])'}[kind[0]]


def thunk(sig):
    ret, kinds = sig.split('_')
    pre, post, args, at_all = [], [], [], places(split_kinds(kinds), ret)
    for i, (k, at) in enumerate(zip(split_kinds(kinds), places(split_kinds(kinds), ret))):
        v = fetch(k, at)
        if k in 'ZQ':
            read = f'*(uint32_t *)arm32_ptr(g{i})'
            pre.append(f'uint32_t g{i} = {v}; uint64_t b{i} = g{i} ? ' + (f'arm32_handle({read})' if k == 'Q' else read) + f' : 0, o{i} = b{i};')
            args.append(f'g{i} ? &o{i} : NULL')
            post.append(f'if (g{i} && o{i} != b{i}) {read} = ' + (f'arm32_out(o{i});' if k == 'Q' else f'(uint32_t)o{i};'))
        elif k[0] == 'A':
            n = fetch('i', at_all[int(k[1:])])
            pre.append(f'void *a{i}[ARM32_ARRAY]; void **p{i} = arm32_array(a{i}, {v}, {n});'); args.append(f'p{i}')
        elif k[0] == 'G':
            pre.append(f'uint64_t a{i}[ARM32_ARRAY][2]; void *p{i} = arm32_ranges(a{i}, {v}, {fetch("i", at_all[int(k[1:])])});'); args.append(f'p{i}')
        elif k == 'X':
            pre.append(f'uint32_t h{i} = {v};'); args.append(f'arm32_handle(h{i})'); post.append(f'arm32_handle_free(h{i});')
        elif k[0] == 'O': pre.append(f'uint32_t g{i} = {v.split("(", 1)[1].rsplit(", &", 1)[0]};'); args.append(f'arm32_object(g{i}, &g_objects[{k[1:]}])'); post.append(f'arm32_object_back(g{i}, &g_objects[{k[1:]}]);')
        else: args.append(v)
    result = f'struct_{ret}' if ret[0] == 'M' else 'void *' if ret[0] == 'O' else RET_TYPE[ret]
    if ret[0] in 'RM': pre.append('uint32_t to = c->r[0];')
    call = f'(({result} (*)({", ".join(HOST_TYPE[k[0]] for k in split_kinds(kinds)) or "void"}))fn)({", ".join(args)});'
    if ret != 'v': call = f'{result} x = {call}'.replace('* x', '*x')
    end = {'v': '', 'l': 'c->r[0] = (uint32_t)x; c->r[1] = (uint32_t)(x >> 32);', 'f': 'memcpy(c->v, &x, 4);', 'd': 'memcpy(c->v, &x, 8);', 'P': 'c->r[0] = arm32_out((uint64_t)(uintptr_t)x);', 'S': 'c->r[0] = arm32_dup_str(x);',
           'R': 'memcpy(arm32_ptr(to), &x, 8); c->r[0] = to;', 'M': 'memcpy(arm32_ptr(to), &x, sizeof x); c->r[0] = to;', 'O': 'c->r[0] = arm32_object_address(x);'}.get(ret[0], 'c->r[0] = (uint32_t)x;')
    return f'static void t_{sig}(arm32_ctx_t *c, void *fn) {{ ' + ' '.join(filter(None, [*pre, call, *post, end])) + ' }'


def header(entries):
    sigs = sorted({s for _, s, _ in entries.values() if s and '_' in s and not s.startswith('custom_')})
    lines = ['// Generated by prepare/rewrite/arm32_thunks.py', '#define STACK(n) (g_guest32_base + c->r[13] + (n))',
             'static const arm32_layout g_objects[] = {' + ', '.join(f'{{"{f}"}}' for f in OBJECTS.values()) + '};',
             *(f'typedef struct {{ uint32_t w[{n[1:]}]; }} struct_{n};' for n in sorted({s.split('_')[0] for s in sigs if s[0] == 'M'})), *map(thunk, sigs), '#undef STACK', 'static const arm32_bridge g_bridges[] = {']
    for n, (host, sig, force) in sorted(entries.items()):
        fn = 'NULL' if sig is None else sig if sig.startswith('custom_') else f't_{sig}'
        lines.append(f'    {{"{n}", {"NULL" if host == n else chr(34) + host + chr(34)}, {fn}, {force}}},')
    return '\n'.join([*lines, '};', '']), sigs


def main():
    entries, unknown, stale = collect()
    if sys.argv[1:] == ['--list']:
        print('\n'.join(f'{n}\t{h}\t{s}\t{f}' for n, (h, s, f) in sorted(entries.items()))); return
    if unknown or stale:
        sys.exit('arm32_thunks: no 32-bit call for these (prepare/rewrite/arm32_exceptions.py):\n  ' + '\n  '.join([*unknown, *(f'nothing has this name any more: {s}' for s in stale)]))
    out = pathlib.Path(sys.argv[1]); text, sigs = header(entries)
    if not out.exists() or out.read_text() != text: out.parent.mkdir(parents=True, exist_ok=True); out.write_text(text)
    print(f'arm32_thunks: {len(entries)} names, {len(sigs)} kinds of call -> {out}')


if __name__ == '__main__': main()
