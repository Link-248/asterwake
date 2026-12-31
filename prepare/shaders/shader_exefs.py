"""Shaders in executable images and runtime modules."""
import collections, glob, hashlib, re, split_config, struct
from romfs import open, os
from scan_windows import finditer
from shader_archives import nxsh_in
from shader_generic import GenState, gen_loose
from shader_glslc import glslc_layout
from shader_key import CTL_MAGIC, nvn2_ctl
from shader_program import CS_MAGIC, GFX_MAGIC, check, glslc_stage, key_ctl


#   · control sections loose in main, in no GLSLC output or BNSH file (Advance Wars 1+2: Re-Boot Camp's Bink 2 shaders): paired with their code areas by data records or adjacency, see raw_shaders

def runtime_nros(romfs, mainnso):
    """[(name, bytes)] the NROs the game runs that no RomFS file holds, read like main: DM_NRO_DIR's *.nro when it is set (the desktop packer's collection, the NSP script's
    capture), else the NROs a boot stub packs into main (prepare/formats/boot_nro.py) that the RomFS's NRRs register (Mario Tennis Fever's whole game code). The phone's Prepare
    runs the split without DM_NRO_DIR, so the split takes them from the version's own ExeFS itself; loose NROs in the RomFS are scanned as RomFS files anyway"""
    d = os.environ.get('DM_NRO_DIR')
    if d: return [(os.path.basename(n), open(n, 'rb').read()) for n in sorted(glob.glob(os.path.join(d, '*.nro')))]
    import nro_collect
    want = nro_collect.nrr_hashes(romfs)
    if not want: return []
    got = {}
    for _, body in nro_collect.boot_stub_nros(romfs, os.path.dirname(mainnso)):
        h = hashlib.sha256(body).digest()
        if h in want: got.setdefault(h, body)
    return [(f'nro{i}.nro', got[h]) for i, h in enumerate(sorted(got))]   # named as nro_collect.py names them (nro<i>, hash order): the map's source column is the desktop split's

def rel_targets(img):
    """A module image's relative relocations: {slot: target}, both module offsets. RELA's R_AARCH64_RELATIVE entries (type 0x403) carry the target as their addend; DT_RELR (SDK 20, tag 36,
    size tag 35) packs slots whose own 8 bytes are the target: an even entry is a slot (the next slot follows it), an odd one a bitmap of the 63 slots after the last (as loader.c relr_apply)"""
    m = struct.unpack_from('<I', img, 4)[0]; o = m + struct.unpack_from('<i', img, m + 4)[0]; t = {}
    while o + 16 <= len(img):
        tag, v = struct.unpack_from('<qQ', img, o); o += 16
        if tag == 0: break
        t.setdefault(tag, v)
    out = {}
    for i in range(0, t.get(8, 0) if 7 in t else 0, 24):
        off, info, add = struct.unpack_from('<QQq', img, t[7] + i)
        if info & 0xffffffff == 0x403: out[off] = add
    nxt = 0
    for i in range(0, t.get(35, 0) if 36 in t else 0, 8):
        e = struct.unpack_from('<Q', img, t[36] + i)[0]
        if not e & 1: out[e] = struct.unpack_from('<Q', img, e)[0]; nxt = e + 8; continue
        for b in range(63):
            if e >> (b + 1) & 1: s = nxt + 8 * b; out[s] = struct.unpack_from('<Q', img, s)[0]
        nxt += 8 * 63
    return out

def adrp_targets(d, lo, hi):
    """Addresses in [lo, hi) that the code builds with adrp + add on the same register (the add within the next 8 instructions) → the offsets of those adds, all module offsets. Every word of
    the image is tried (a data word that decodes so only adds a candidate)"""
    w, out = memoryview(d)[:len(d) & ~3].cast('I'), collections.defaultdict(list)
    for i, x in enumerate(w):
        if x & 0x9f000000 != 0x90000000: continue
        rd = x & 31; imm = (x >> 5 & 0x7ffff) << 2 | x >> 29 & 3   # 21 signed bits of pages (Python's integers do not sign-extend by shifting: a page before the adrp was never found)
        page = (i * 4 & ~0xfff) + ((imm - (1 << 21) if imm & 1 << 20 else imm) << 12)
        if not lo - 0x1000 <= page < hi: continue
        for j, y in enumerate(w[i + 1:i + 9]):
            if y & 0xffc00000 == 0x91000000 and y >> 5 & 31 == rd:
                t = page + (y >> 10 & 0xfff)
                if lo <= t < hi: out[t].append((i + 1 + j) * 4)
                break
    return out

def raw_shaders(d, label, known=()):
    """Control sections in main that are in no GLSLC output and no BNSH file: a shader compiled offline whose control section and code area the code hands to nvnShaderData itself (Advance Wars 1+2:
    Re-Boot Camp, Unity 2020.2 with Bink 2: the movie player's 32: 2 vertex, 22 pixel and 8 compute shaders; without them its movies drew white). Most are 0x20-byte records in data {code area
    pointer, control section pointer, u32 code length, u32 control length} (two tables, main+0x49eae50 and +0x49fb5c0), found as two relocated slots, the second pointing at the control section and
    the first at a code area of the length its control +0x704 gives. The rest the code uses by address (main+0x1546b4c, +0x1547efc): adrp + add to the control section and to a code area it copies
    from, which lies right after the control section's own length (control +0x20, at 16-byte alignment) or right before it. Only a code area the code builds the address of is taken: both neighbours
    can look right, so the one whose address the code builds nearest to the control section's (within 1 KB) is taken: main+0x4a2c670 is a compute shader whose code is the 0x100 bytes before it (adds 0x20 apart,
    main+0x1548014 / +0x1548034); after it lies another vertex shader's code area, whose first 0x100 bytes pass the header and length checks, and that area is the vertex shader main+0x4a2d290 takes from
    before itself (main+0x1548358 / +0x1548374, 0x324 bytes from the first). Compute code areas have no header (SDK 10), so the stage is glslc_stage's, and a headerless one is checked by its length only, never
    across a control section. known: the control sections the other readers took from this main (Celeste's MonoGame effect in main holds some outside any GLSLC output or BNSH file), left out.
    Of 25 mains on hand only that one has such control sections, so the tables of every other game stay as they were.
    Where neither a data record nor a built address names a code area at all (FINAL FANTASY XII THE ZODIAC AGE, 0100EB100AB42000: 7 control sections from main+0xfc4dec to +0xfd5e08, each
    with its code area right before it, 0x100 to 0x300 bytes, no relocation slot pointing at either and no adrp + add near them; the game asked the host for exactly those programs and drew
    black screens), the neighbour that passes the checks is taken (adjacent_code), and only when exactly one of the two does: two that both look right stay ambiguous and are left out with
    the [RED] line as before. That game's other offline programs sit at offsets that are not 4-byte aligned (main+0xfca50d and +0xfd1699, their code areas 0x200 and 0x100 bytes before
    them), which the scan of aligned control sections never looks at: such a match is taken by the same neighbour rule alone (no data record points at it and no code builds its address),
    never inside a program already taken, and left out in silence when no neighbour passes, a control magic at an odd offset being very often just bytes. On that main: 23 programs, 7 aligned
    and 16 unaligned, two of them the runtime's captured keys 6db47b250e545e02 and 3933ce26c4dbd8eb byte for byte. A control section the old rules paired keeps its pairing (the rule is
    asked only where they had no candidate), and the aligned [RED] lines stay as they were. Switch 2 control sections (NVN2, version 0xc9) hold their lengths at other places, so the
    rules above never paired one: the generic finder's layout rule reads them (gen_loose; Red Dead Redemption: 170 in main, most at odd offsets, each right behind its code area; without them its
    films and first menus waited for shaders made while playing). NX?S containers (Media.Vision, nxsh_in) are read first by their headers and their spans skipped"""
    skip = []
    for m in finditer(b'\x91\x68\x86\x19', d):
        size, _, first, _ = glslc_layout(d, m.start())
        if (0 if first == 0xa8 else 0x760) < size <= len(d) - m.start(): skip.append((m.start(), m.start() + size))
    for m in finditer(b'BNSH\0\0\0\0', d): skip.append((m.start(), m.start() + struct.unpack_from('<I', d, m.start() + 0x1c)[0]))
    state = GenState(len(d), False)
    two = gen_loose(d, label, {key_ctl(k) for k in known if nvn2_ctl(k)}, state, only_nvn2=True)
    if left := state.finish(label): print(f'[RED] {left}; left out', flush=True)
    old = lambda c: d[c + 4:c + 8] != b'\xc9\0\0\0'
    nx = nxsh_in(d, label, skip)   # Media.Vision's NX?S containers, read by their headers (Digimon Story Time Stranger: 202 in main); their spans join skip
    ctls = [c for m in finditer(re.escape(CTL_MAGIC), d) if not (c := m.start()) & 3 and old(c) and not any(a <= c < b for a, b in skip) and d[c:c + struct.unpack_from('<I', d, c + 0x20)[0]] not in known]
    # control sections at offsets that are not 4-byte aligned, with the same skip ranges and known filter: taken only by adjacent_code below (the table lookup and the built-address
    # evidence stay with the aligned records)
    raws = [c for m in finditer(re.escape(CTL_MAGIC), d) if (c := m.start()) & 3 and old(c) and c + 0x708 <= len(d) and not any(a <= c < b for a, b in skip) and d[c:c + struct.unpack_from('<I', d, c + 0x20)[0]] not in known]
    if not ctls and not raws: return nx + two
    rel, code_of, cset = rel_targets(d) if ctls else {}, {}, set(ctls)   # the relocations only for aligned control sections, as before: a main with unaligned matches alone is not parsed
    for s, c in rel.items():
        if c in cset and s - 8 in rel and c not in code_of and struct.unpack_from('<I', d, s + 8)[0] == struct.unpack_from('<I', d, c + 0x704)[0]: code_of[c] = rel[s - 8]
    built = adrp_targets(d, min(ctls) - 0x100000, max(ctls) + 0x100000) if any(c not in code_of for c in ctls) else {}
    out, taken = [], []   # taken: the control sections and code areas of the programs taken, so an unaligned match inside one is not taken a second time
    for c in ctls:
        nctl, n = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        ctl, why = d[c:c + nctl], 'no code area: no data record points at one, and the code builds the address of none right after or right before it'
        near = lambda k: min(abs(a - b) for a in built[k] for b in built[c])   # how close the code builds this code area's address to the control section's
        cand = [code_of[c]] if c in code_of else sorted((k for k in ((c + nctl + 15) & ~15, c - n) if k in built and c in built and near(k) < 0x400), key=near)
        for k in cand:
            code = d[k:k + n]; st = glslc_stage(ctl, code) if k >= 0 and CTL_MAGIC not in code else None
            if st and not check(label, st, ctl, code): out.append((f'{label}#RAW@{c:#x}', st, ctl, code)); taken += [(c, c + nctl), (k, k + n)]; why = None; break
        if not cand and (one := adjacent_code(d, label, c, ctl, nctl, n)):   # the code names no code area at all: the one neighbour that passes the checks, if only one does
            st, code, k = one; out.append((f'{label}#RAW@{c:#x}', st, ctl, code)); taken += [(c, c + nctl), (k, k + n)]; why = None
        if why: print(f'[RED] {label} control section @{c:#x}: {why}; left out', flush=True)
    for c in raws:
        nctl, n = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        if any(a <= c < b for a, b in taken) or not 0x760 <= nctl <= len(d) - c or not 0x80 <= n <= len(d) - c: continue   # inside a program already taken, or lengths no control section has
        ctl = d[c:c + nctl]
        if one := adjacent_code(d, label, c, ctl, nctl, n):
            st, code, k = one; out.append((f'{label}#RAW@{c:#x}', st, ctl, code)); taken += [(c, c + nctl), (k, k + n)]
    return nx + two + out

def adjacent_code(d, label, c, ctl, nctl, n):
    """The code area of the control section ctl at c in d by adjacency alone (raw_shaders, where no data record and no built address names one): of its two neighbours, the n bytes right after
    its own length nctl (at 16-byte alignment) and the n bytes right before it, the one that starts with a code area header and passes the stage and length checks, when exactly one does:
    (stage, code, its offset), else None. A headerless compute code area (SDK 10) is checked by its length only, which any n bytes pass, so with nothing else to tell the neighbours apart it
    is not taken this way; nor an NVN2 one (no code header: its length is at control +0x44, not +0x704)"""
    found = []
    for k in ((c + nctl + 15) & ~15, c - n):
        if k < 0 or k + n > len(d): continue
        code = d[k:k + n]
        if code[:4] not in (GFX_MAGIC, CS_MAGIC) or CTL_MAGIC in code: continue
        st = glslc_stage(ctl, code)
        if st and not check(label, st, ctl, code): found.append((st, code, k))
    return found[0] if len(found) == 1 else None

def sdk_nvn(mainnso):
    """'2' when the ExeFS's sdk module is built for the Switch 2 (its 'spec: Ounce' marker, as loader.c dm_sdk_ounce and profile_guess.py read it), '1' when not, '' without one"""
    try: return '2' if b'spec: Ounce' in nso_image(os.path.join(os.path.dirname(os.path.abspath(mainnso)), 'sdk')) else '1'
    except (OSError, ValueError, ImportError): return ''   # ImportError: a compressed segment and no lz4 module

def main_imports(img):   # the names main imports (its dynamic symbols)
    import nso_syms
    return {s for s, defined, _ in nso_syms.dynsyms(img) if not defined}

def glslc_module(exefs):   # a module of the profile's that defines glslcCompile, beside main in its ExeFS (profile_guess.py build_sources); None: main's import is never bound
    import nso_syms
    for m in split_config.GAME.words('modules', 'main'):
        p = os.path.join(exefs, m)
        if m != 'main' and os.path.exists(p) and any(s == 'glslcCompile' and defined for s, defined, _ in nso_syms.dynsyms(nso_image(p))): return m
    return None

def nso_image(path):   # an NSO's image (prepare/formats/nso.py); nso.Error (a ValueError) on a damaged file
    import nso
    with open(path, 'rb') as f: return bytes(nso.load(f.read(), path).image)
