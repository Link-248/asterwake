"""Compiler output, captures and saved NVN programs."""
import collections, struct
from archive_fields import red
from romfs import open, os
from scan_windows import find_magic, finditer
from shader_key import CTL_MAGIC, nvn2_ctl
from shader_program import check, glslc_stage, matches_key


def nvn_dumps(d, label='/nvn_shdump'):
    """Shaders the host saved because the shader map did not have them (DM_NVN_SHDUMP=<dir>, nvn_mtl.m): <key>.ctl (the control section) + <key>.code (the code area), in folder d.
    For a shader whose parts no reader here pairs: a game may assemble one at run time (switch2mac, MIT, azmasm/switch2mac: Mario Kart World's 321 "run-time" shaders, which turned out to be
    agl BAHS programs bahs_shaders reads; runtime_shaders.py reports the NVN2 control sections no reader pairs, none on Mario Kart World 1.8.0). A saved shader whose bytes do not hash to its
    file name was changed after the game bound it, and an NVN2 control section shorter than 0xd8 bytes (a host from before it saved the whole section) has no stage byte or thread group: both
    are left out with a red line. The stage is the one the game files' copies get (nvn2_stage, sph_stage)"""
    names = sorted(f[:-5] for f in os.listdir(d) if f.endswith('.code') and os.path.isfile(os.path.join(d, f[:-5] + '.ctl'))) if os.path.isdir(d) else []
    out, bad = [], collections.Counter()
    for k in names:
        try:
            with open(os.path.join(d, k + '.ctl'), 'rb') as f: ctl = f.read()
            with open(os.path.join(d, k + '.code'), 'rb') as f: code = f.read()
        except OSError: bad['a file that could not be read'] += 1; continue
        nvn2 = nvn2_ctl(ctl)
        if nvn2: ctl = ctl[:0xd8]
        st = glslc_stage(ctl, code) if len(ctl) >= 0x24 else None   # NVN2's stage byte, or Maxwell's SPH, the compute magic or a headerless compute's thread group
        why = ('an NVN2 control section of less than 0xd8 bytes' if nvn2 and len(ctl) < 0xd8 else 'no stage' if not st else check(label, st, ctl, code)
               or ('bytes that do not hash to the file name' if not matches_key(k, ctl, code) else None))
        if why: bad[why] += 1; continue
        out.append((f'{label}/{k}', st, ctl, code))
    if names: print(f'{label}: {len(out)} of {len(names)} saved shaders taken' + ''.join(f'\n[RED] {label}: {n} with {w}, left out' for w, n in bad.items()), flush=True)
    return out

def saved_program(d, label):
    """A program the host saved in an unseen start (hle_glslc.c dm_glslc_save_program): the stages with the control bytes the host keeps, as nvn_dumps reads them. None: d is a GLSLC output"""
    if d[:8] != b'\x91\x68\x86\x19NVNP': return None
    n, = struct.unpack_from('<I', d, 8); at, out = 0x48, []
    if not 1 <= n <= 6: red(f'{label}: a saved program of {n} stages')
    for i in range(n):
        nctl, ncode = struct.unpack_from('<2I', d, 0xc + 8 * i)
        ctl, code = d[at:at + nctl], d[at + nctl:at + nctl + ncode]; at += nctl + ncode
        st = glslc_stage(ctl, code) if len(ctl) >= 0x24 else None
        why = 'cut short' if at > len(d) else 'no stage' if not st else check(label, st, ctl, code)
        if why: print(f'[RED] {label}: stage {i} left out: {why}', flush=True); continue
        out.append((f'{label}#GLSLC@{"0x0" if n == 1 else "0x0#var"}', st, ctl, code))
    return out

def glslc_layout(d, h):
    """The header of the GLSLC output at h → (the whole output's length, section count, first section header, distance between section headers), all relative to the output.
    An NVN2 output (Pokemon Pokopia's G2S containers and main: GPU code version 0xc9 at +0x30, +0x44 zero) has the same section header fields as an NVN output, further along"""
    w = lambda o: struct.unpack_from('<I', d, h + o)[0]
    if h + 0x68 <= len(d) and w(0x30) == 0xc9 and not w(0x44): return w(0x5c), w(0x64), 0xa8, 0x98
    return (w(0x44), w(0x4c), 0x90, 0x90) if h + 0x50 <= len(d) else (0, 0, 0x90, 0x90)

def glslc_section(d, h, size):
    """The GPU code sections of the GLSLC output at h, from its section headers (glslc_layout): output +0x4c = section count, section i's header at +0x90 + 0x90 i = {u32 size, u32 data offset (from the
    output), u32 type (0 = GPU code)}; a GPU code header adds +0x30 control offset, +0x34 code offset (both from the section's data), +0x38 code length, +0x3c control length.
    → [(control, code)] of each GPU code section, or None"""
    _, n, first, stride = glslc_layout(d, h); secs = []
    if not 0 < n <= 16 or h + first + stride * n > len(d): return None
    d = memoryview(d)   # only an output that passes the stage and length checks is copied
    for i in range(n):
        s = h + first + stride * i
        ssz, soff, typ = struct.unpack_from('<3I', d, s)
        if typ: continue
        co, ko, kn, cn = struct.unpack_from('<4I', d, s + 0x30)
        if soff + ssz > size or co + cn > ssz or ko + kn > ssz: return None
        secs.append((d[h + soff + co:h + soff + co + cn], d[h + soff + ko:h + soff + ko + kn]))
    return secs

def glslc_program(d, h, size, label):
    """A GLSLC output of several stages, compiled together as one program (Baba Is You: each of the 120 outputs in Assets.dat holds a pixel and a vertex shader, then a reflection section): every
    GPU code section by the section headers. Its stages pair with each other (var_pairs), not as single-stage programs (separable_pairs). [] when a section fails the triple check or two share a stage"""
    secs = glslc_section(d, h, size) or []
    sts = [glslc_stage(ctl, code) for ctl, code in secs]
    if len(secs) < 2 or len(set(sts)) < len(sts) or any(not st or check(label, st, ctl, code) for st, (ctl, code) in zip(sts, secs)): return []
    return [(f'{label}#GLSLC@{h:#x}#var', st, bytes(ctl), bytes(code)) for st, (ctl, code) in zip(sts, secs)]

def glslc_shaders(d, label, need=True, skip=(), sink=None):
    """GLSLC compiler outputs (838 in 13 Sentinels' main read-only segment, one stage each): from the magic 0x19866891, +0x44 = the whole output's length; an output of one stage holds exactly one control section with the code area right after it (control +0x20 = control length),
    one of several stages is read by its section headers (glslc_program).
    The magic is only 4 bytes, so only outputs that pass the triple check are kept. Every game's main is searched: Unity's player has 11 of its own (Fire Emblem Engage, Ace Attorney Investigations
    Collection) beside the game's shaders in its bundles, KTGL and Vanillaware's engine compile theirs into main (13 Sentinels: 838), the others have none.
    need: stop when there is none (a capture file); a Koei Tecmo G2S container (idrk_shaders) or a main may hold none.
    SDK 6's GLSLC (output version 0x1d.2, Fire Emblem: Three Houses) writes 0x848- and 0x850-byte control sections (ctl_len's lower range) and compute code with no 0x12345679 header: the instructions
    start at code +0 (the first word is a scheduling word), and the stage then comes from the control's thread group (+0x748), which only compute sections fill. Its few version-0x1d.0 outputs keep
    something else at control +0x20 (odd values such as 0x136b), so a length that is not a multiple of 4 is not a control length.
    sink: append to it (a Shaders) instead of a new list, which is returned"""
    out = [] if sink is None else sink
    for m in finditer(b'\x91\x68\x86\x19', d):
        if any(a <= m.start() < b for a, b in skip): continue
        if m.start() + 0x48 > len(d): continue
        h = m.start(); size, _, first, _ = glslc_layout(d, h)
        if first == 0xa8:   # NVN2: its section headers say everything; its control sections are too short for the rule below
            if not 0 < size <= len(d) - h: continue
            secs = glslc_section(d, h, size) or []
            if len(secs) > 1: out += glslc_program(d, h, size, label)
            elif secs and (st := glslc_stage(*secs[0])) and not check(label, st, *secs[0]): out.append((f'{label}#GLSLC@{h:#x}', st, *map(bytes, secs[0])))
            continue
        c = find_magic(d, CTL_MAGIC, h, h + size) if 0x760 < size <= len(d) - h else -1
        if c < 0: continue
        if find_magic(d, CTL_MAGIC, c + 4, h + size) >= 0:
            out += glslc_program(d, h, size, label); continue
        nctl, ncode = (struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]) if c + 0x708 <= h + size else (0, 0)   # 0: a control section the output does not hold
        st = None
        if nctl >= 0x760 and not nctl & 3 and c + nctl + ncode <= h + size:
            view = memoryview(d)
            ctl, code = view[c:c + nctl], view[c + nctl:c + nctl + ncode]
            st = glslc_stage(ctl, code)
        if not st or check(label, st, ctl, code):
            # SDK 4's GLSLC (output version 0x20.4, Dark Souls Remastered: 44 of main's 72 outputs and the pixel shaders in its archives) writes control sections whose +0x20 is
            # 12 bytes short of their length, so the code area is not right after it; the output's own section header says where both are (glslc_section). Only outputs the rule
            # above rejects are read this way: on every output it keeps (1,073 in 13 Sentinels, Three Houses, FINAL FANTASY TACTICS, Engage and Age of Calamity) both give the same key
            sec = glslc_section(d, h, size)
            if not sec or len(sec) != 1: continue
            (ctl, code), = sec; st = glslc_stage(ctl, code)
            if not st or check(label, st, ctl, code): continue
        out.append((f'{label}#GLSLC@{h:#x}', st, bytes(ctl), bytes(code)))
    if not out and need: red(f'{label}: no GLSLC output')
    return out
