"""Monolith programs and archive jobs."""
import struct
from archive_fields import red
from monolith import arh_entries, monolith_cmp_data, xbc_data
from romfs import open, os
from scan_windows import finditer
from shader_glslc import glslc_shaders
from shader_key import NVN2_KEY_CTL, nvn2_ctl
from shader_nintendo import ndsr_shaders
from shader_program import check, glslc_stage, nvn2_stage


def arh_jobs(files, parts=64):
    jobs, used = [], set()
    for path, rel in files:
        if not path.endswith('.arh'): continue
        with open(path, 'rb') as f: d = f.read()
        if d[:4] not in (b'arh1', b'arh2'): continue
        ard = path[:-4] + '.ard'
        if not os.path.isfile(ard): red(f'{rel}: ARH index has no ARD data file')
        entries = arh_entries(d); length = os.path.getsize(ard)
        if any(o > length or n > length - o for _, o, n in entries): red(f'{rel}: ARD entry out of bounds')
        step = max(1, (len(entries) + parts - 1) // parts)
        jobs += [(ard, rel[:-4] + '.ard', (b'ARH', entries[i:i + step])) for i in range(0, len(entries), step)]
        used.update((path, ard))
    return jobs, used

def hcps_shaders(d, base, label):
    """HCPS shader programs (Monolith's wishp, also embedded in models/map
    streams). SLCT gives the control/code ranges and variant descriptors; each
    NVSD's final stage record gives their sizes. Pair stages within each variant.
    Layout cross-checked against xc3_lib/src/spch.rs and the game's own bytes."""
    def span(off, n):
        if off < base or off > len(d) or n > len(d) - off: red(f'{label} HCPS @{base:#x}: section out of bounds')
        return d[off:off + n]
    span(base, 72)
    table, count = struct.unpack_from('<2I', d, base + 8)
    slct_off, slct_size, code_off, code_size, ctl_off, ctl_size = struct.unpack_from('<6I', d, base + 24)
    span(base + table, count * 8)
    slcts, codes, ctls = (span(base + o, n) for o, n in ((slct_off, slct_size), (code_off, code_size), (ctl_off, ctl_size)))
    if not code_size and not ctl_size: return []   # source-only GLSL programs (DLC model streams), no NVN binaries to extract
    out = []
    for i in range(count):
        s = struct.unpack_from('<I', d, base + table + 8 * i)[0]
        if s + 72 > len(slcts) or slcts[s:s + 4] != b'SLCT': red(f'{label} HCPS: invalid SLCT {i}')
        num, ptr = struct.unpack_from('<2I', slcts, s + 16)
        c, cn, k, kn = struct.unpack_from('<4I', slcts, s + 40)
        ce, ke = c + cn, k + kn
        if s + ptr + num * 8 > len(slcts) or ce > len(ctls) or ke > len(codes): red(f'{label} HCPS SLCT {i}: variant range out of bounds')
        for j in range(num):
            po, pn = struct.unpack_from('<2I', slcts, s + ptr + j * 8); p = s + po
            if pn < 32 or p + pn > len(slcts): red(f'{label} HCPS: invalid NVSD')
            vo, vn = struct.unpack_from('<2I', slcts, p + 24)
            if not vn or vo + vn * 20 > pn: red(f'{label} HCPS: invalid NVSD stage records')
            _, vs, ps, vc, pc = struct.unpack_from('<5I', slcts, p + vo + (vn - 1) * 20)
            pend, kend = c + vc + pc, k + vs + ps
            if pend > ce or kend > ke: red(f'{label} HCPS: program exceeds SLCT range')
            # A vertex bundle can include a geometry stage (shd_lgt.wishp:
            # 768-byte vertex + 256-byte geometry, two 0x880 controls). NVSD's
            # vertex size covers both; each NVN control gives its own code size.
            while c < pend:
                # One asset can contain both Maxwell and NVN2 HCPS programs
                # (Xenoblade X DE). Read each control's own version and lengths.
                if c + NVN2_KEY_CTL > pend: red(f'{label} HCPS: truncated control')
                nvn2 = nvn2_ctl(ctls[c:c + NVN2_KEY_CTL])
                if not nvn2 and c + 0x708 > pend: red(f'{label} HCPS: truncated control')
                nc = struct.unpack_from('<I', ctls, c + (0x30 if nvn2 else 0x20))[0]
                nk = struct.unpack_from('<I', ctls, c + (0x44 if nvn2 else 0x704))[0]
                if nc < (NVN2_KEY_CTL if nvn2 else 0x760) or c + nc > pend or not nk or k + nk > kend: red(f'{label} HCPS: shader exceeds program range')
                ctl, code = ctls[c:c + nc], codes[k:k + nk]; c += (nc + 7) & ~7; k += nk
                st = nvn2_stage(ctl, code) if nvn2 else glslc_stage(ctl, code)
                why = check(label, st, ctl, code) if st else 'unknown stage'
                if why: red(f'{label} HCPS SLCT {i} variant {j}: {why}')
                out.append((f'{label}#HCPS@{base:#x}#var{i}.{j}', st, ctl, code))
            if k != kend: red(f'{label} HCPS: unused program code bytes')
        if c != ce or k != ke: red(f'{label} HCPS SLCT {i}: unused control/code bytes')
    return out


def slct_shaders(d, base, label):
    """A standalone SLCT has its control/code offsets relative to itself.
    Monolith embeds this form in main, without an HCPS header. Present those
    same relative sections to the HCPS reader; no code or control bytes change.
    Its text-bearing control sections are individually aligned to eight bytes."""
    if base + 72 > len(d): return []
    c, cn, k, kn = struct.unpack_from('<4I', d, base + 40)
    size = max(c + cn, k + kn)
    if min(c, k) < 72 or size > len(d) - base: return []
    header = bytearray(80); header[:4] = b'HCPS'
    struct.pack_into('<2I', header, 8, 72, 1)
    struct.pack_into('<6I', header, 24, 80, size, 80, size, 80, size)
    return hcps_shaders(bytes(header) + d[base:base + size], 0, f'{label}#SLCT@{base:#x}')


def monolith_shaders(d, label, out):
    """Scan decoded archive entries and their XBC1 streams without relying on
    extensions: model streams and map data embed HCPS alongside other assets."""
    # An NDSR pack (the upscaler's networks) as an XBC1 member of an archive comes back here decoded: ndsr.pck in bf2.ard (Xenoblade Chronicles 2's Switch 2 Edition) and in
    # stso.ard (Xenoblade Chronicles X's). The scans below see none of its shaders (from upstream seedds/nxnative d9a70339a); they still run on a member that gives none here
    if d[:4] == b'NDSR' and (shaders := ndsr_shaders(d, label)): out.extend(shaders); return
    pos = 0; compressed = []
    # Separate literal scans use Python's fast substring search. Alternation's
    # character-set search is costly across the archive's decoded texture data.
    markers = sorted((m.start(), magic == b'xbc1', len(magic)) for magic in (b'xbc1', b'cmp\0zlib') for m in finditer(magic, d))
    for off, xbc, size in markers:
        if off < pos: continue
        result = xbc_data(d, off) if xbc else monolith_cmp_data(d, off)
        pos = off + size if result is None else result[1]
        if result is not None:
            compressed.append((off, pos))
            monolith_shaders(result[0], f'{label}#{"XBC1" if xbc else "cmp-zlib"}@{off:#x}', out)
    ci = 0
    for m in finditer(b'HCPS', d):
        base = m.start()
        while ci < len(compressed) and compressed[ci][1] <= base: ci += 1
        if ci < len(compressed) and compressed[ci][0] <= base: continue   # a zstd literal is not a decoded container
        if base + 8 <= len(d) and struct.unpack_from('<I', d, base + 4)[0] in (1000, 1010): out.extend(hcps_shaders(d, base, label))
    # Effect asset packs keep complete GLSLC outputs alongside HCPS programs.
    # As above, compressed literals are visited only after decoding their stream.
    out.extend(glslc_shaders(d, label, need=False, skip=compressed))


def arh_shaders(path, rel, entries, out):
    with open(path, 'rb') as f:
        for name, off, size in entries:
            f.seek(off); data = f.read(size)
            monolith_shaders(data, f'/{rel}{name}', out)
