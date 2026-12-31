#!/usr/bin/env python3
"""Compare the SDK surface of two Switch games: dynamic symbols of NSO modules + this repo's HLE hook names.
Usage: nso_syms.py <repo runtime dir> <gameA ExeFS | -> <gameB ExeFS>   (A = the game the host already supports, B = the new one; - = no reference game, compare with the host hooks only)
prepare/survey/profile_guess.py imports it (dynsyms, host_hooks) to guess a provisional profile."""
import collections, os, re, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)

def load(path):   # the module's image without bss (its dynamic tables lie in ro and data); nso.Error (a ValueError) on a damaged file
    import nso
    return bytes(nso.read(path).image)

def dynsyms32(img, dyn):   # the same of a 32-bit module
    tags = {}
    for i in range(4096):
        t, v = struct.unpack_from('<iI', img, dyn + i * 8)
        if t == 0: break
        tags.setdefault(t, v)
    symtab, strtab = tags[6], tags[5]
    out = []
    for i in range(1, struct.unpack_from('<I', img, tags[4] + 4)[0]):
        name, value, size, info, other, shndx = struct.unpack_from('<IIIBBH', img, symtab + i * 16)
        s = img[strtab + name:img.index(b'\0', strtab + name)].decode('latin1')
        if s: out.append((s, shndx != 0, info >> 4))
    return out

def dynsyms(img):
    mod0 = struct.unpack_from('<I', img, 4)[0]
    assert img[mod0:mod0 + 4] == b'MOD0', 'no MOD0'
    dyn = mod0 + struct.unpack_from('<i', img, mod0 + 4)[0]
    tags = {}
    for i in range(4096):
        t, v = struct.unpack_from('<qQ', img, dyn + i * 16)
        if t == 0: break
        if not 0 < t < 1 << 32: return dynsyms32(img, dyn)   # a tag and its value: 32-bit entries
        tags.setdefault(t, v)
    symtab, strtab = tags[6], tags[5]
    n = struct.unpack_from('<I', img, tags[4] + 4)[0] if 4 in tags else (strtab - symtab) // 24
    out = []
    for i in range(1, n):
        name, info, other, shndx, value, size = struct.unpack_from('<IBBHQQ', img, symtab + i * 24)
        s = img[strtab + name:img.index(b'\0', strtab + name)].decode('latin1')
        if s: out.append((s, shndx != 0, info >> 4))
    return out

def defined(img):   # {name: (offset, size)} of the module's defined dynamic symbols; {} without a symbol table it can read (New Super Mario Bros. U Deluxe's sdk: a 32-bit module, whose dynamic table has 8-byte entries)
    try:
        mod0 = struct.unpack_from('<I', img, 4)[0]
        if img[mod0:mod0 + 4] != b'MOD0': return {}
        dyn = mod0 + struct.unpack_from('<i', img, mod0 + 4)[0]
        tags = {}
        for i in range(4096):
            t, v = struct.unpack_from('<qQ', img, dyn + i * 16)
            if t == 0: break
            tags.setdefault(t, v)
        symtab, strtab = tags[6], tags[5]
        n = struct.unpack_from('<I', img, tags[4] + 4)[0] if 4 in tags else (strtab - symtab) // 24
        out = {}
        for i in range(1, n):
            name, info, other, shndx, value, size = struct.unpack_from('<IBBHQQ', img, symtab + i * 24)
            if shndx: out[bytes(img[strtab + name:img.index(b'\0', strtab + name)]).decode('latin1')] = (value, size)
        return out
    except (KeyError, ValueError, IndexError, struct.error): return {}

def imports(exefs, mod='main'): return {s for s, defined, _ in dynsyms(load(os.path.join(exefs, mod))) if not defined}
def exports(exefs, mod='sdk'): return {s for s, defined, bind in dynsyms(load(os.path.join(exefs, mod))) if defined and bind in (1, 2)}

def area(s):
    m = re.match(r'_ZN(?:K)?2nn(\d+)(\w+)', s)
    if m: n = int(m.group(1)); return 'nn::' + m.group(2)[:n]
    if s.startswith('nvn'): return 'nvn'
    if s.startswith('_Z'): return 'other C++'
    return 'C / libc'

def host_hooks(runtime, forced=True):
    """The names the host resolves imports to: HLE / HLE_FORCE hooks in the modules of runtime/ and the libc passthrough table (hle_table.c L). A Vulkan game's calls go to the
    phone's driver whatever their name (vka_guestvk.c), so they are not listed.
    forced=False leaves out the HLE_FORCE hooks: some wrap the module's own function (glslcCompile), so the module that defines it is still needed"""
    hooks = set()
    for f in sorted(Path(runtime).glob('*/*.c')):
        if f.parent.name == 'tests': continue
        t = f.read_text(encoding='utf-8', errors='replace')
        hooks |= set(re.findall(r'\bHLE\(\s*"([^"]+)"', t))
        if forced: hooks |= set(re.findall(r'\bHLE_FORCE(?:_DIRECT|_ALIAS)?\(\s*"([^"]+)"', t))
        if f.name == 'hle_table.c': hooks |= set(re.findall(r'\bL\((\w+)\)', t))
    return hooks

if __name__ == '__main__':
    host, A, B = sys.argv[1:4]
    hooks = host_hooks(host)
    import nso
    try: ia, ib, eb = (set() if A == '-' else imports(A)), imports(B), exports(B)   # A = -: no reference game, compare with the host hooks only
    except nso.Error as e: sys.exit(f'[RED] {e}')
    print('HLE hooks in host:', len(hooks), '| present in new game sdk exports:', len(hooks & eb))
    print('main imports: old game %d, new game %d, shared %d, new-only %d' % (len(ia), len(ib), len(ia & ib), len(ib - ia)))
    new = ib - ia
    by = collections.Counter(area(s) for s in new); allb = collections.Counter(area(s) for s in ib)
    print('\nnew game main imports by area (total / not imported by old game):')
    for k, v in allb.most_common(40): print('  %-22s %5d / %4d' % (k, v, by.get(k, 0)))
    print('\nexamples of new-only imports per area:')
    for k, _ in by.most_common(14):
        ex = sorted(s for s in new if area(s) == k)[:4]; print('  ' + k + ': ' + ', '.join(ex))
