"""RE Engine archive jobs and SDF, OCIO and MT Framework programs."""
import collections, re, struct, sys
from archive_fields import field, red, span, unreadable_why
from bundle_members import MTSPK, mtarc_members
from kpka import kpka_blocks, kpka_data, kpka_entries
from romfs import open
from scan_errors import Lost
from scan_windows import whole, finditer
from shader_key import CTL_MAGIC, nvn2_ctl
from shader_program import GFX_MAGIC, check, nvn2_stage, sph_stage


#   · SDF (Capcom's RE Engine, Monster Hunter Rise): shader definitions inside the PAK archives (KPKA, entries zstd / deflate compressed), only the newest copy of each path, see kpka_jobs and sdf_shaders

#   · SPK (Capcom's MT Framework, The Great Ace Attorney Chronicles): the shader package inside an ARC archive (zlib entries), code area + control section per shader, see mtarc_members and mtspk_shaders

SDF_STAGES = ['vs', 'hs', 'ds', 'gs', 'ps', 'cs']   # an SDF entry's stage offsets, in BNSH order

def kpka_jobs(files, parts=64):
    """The game reads its PAKs as one view: a path in a later patch PAK (re_chunk_000.pak.patch_NNN.pak, in name order after re_chunk_000.pak) replaces the same path hash in earlier ones.
    Only the newest copy of each path is scanned, so shaders of replaced files do not enter the tables. A PAK whose index does not read is one unreadable part; the others are scanned.
    → ([(path, rel, entries), …] in about equal stored sizes, the PAK paths taken)"""
    view, jobs, taken = {}, [], set()
    for p, r in sorted((f for f in files if f[0].endswith('.pak')), key=lambda x: x[1]):
        try: ents = kpka_entries(p)
        except (Exception, SystemExit) as e:   # red() is a SystemExit
            jobs.append((p, r, ('unreadable', unreadable_why(e, p)))); taken.add(p); continue
        if ents is None: continue
        taken.add(p)
        for e in ents: view[e[0]] = (p, r, e)
    cur, size, step = collections.defaultdict(list), 0, sum(e[2] for _, _, e in view.values()) / parts
    for p, r, e in sorted(view.values(), key=lambda x: (x[1], x[2][1])):
        cur[(p, r)].append(e); size += e[2]
        if size >= step: jobs += [(p_, r_, tuple(es)) for (p_, r_), es in cur.items()]; cur, size = collections.defaultdict(list), 0
    jobs += [(p_, r_, tuple(es)) for (p_, r_), es in cur.items()]
    return jobs, taken

SDF_LAYOUTS = ((0x10, 0x108, 0, 8), (0x18, 0x110, 8, 0x58), (0x18, 0x110, 8, 0x60))   # (first entry, entry length, the stage record's lengths at, its control section at), sdf_shaders
def sdf_layout(d, n, label):
    """The one SDF_LAYOUTS entry under which every stage offset of every entry leads to a control section; every layout is SDF version 1"""
    def fits(lay):
        base, size, lens, at = lay
        if base + size * n > len(d): return False
        offs = [o for i in range(n) for o in struct.unpack_from('<6Q', d, base + size * i + 0x10) if o]
        return bool(offs) and all(o + at + 4 <= len(d) and d[o + at:o + at + 4] == CTL_MAGIC for o in offs)
    lay = [x for x in SDF_LAYOUTS if fits(x)]
    if len(lay) != 1: red(f'{label}: the SDF entries fit {len(lay)} of the {len(SDF_LAYOUTS)} known layouts')
    return lay[0]

def sdf_shaders(d, label):
    """RE Engine shader definition ('SDF\\0'): u16 version 1, u16 entry count, then one of three layouts (sdf_layout picks the one the file's offsets fit). Each entry has six u64 offsets at +0x10
    (vertex, hull, domain, geometry, pixel, compute; 0 = no stage), each to a stage record of {u32 control length, u32 code length} followed by the control section and the code area. Compute code has no header.
    · Monster Hunter Rise (2,685 SDF files in its PAKs, SDK 11) and Ghost Trick: a u64, then 0x108-byte entries from +0x10; the record is the two lengths, then the control section.
    · PRAGMATA (759 files, Switch 2, NVN2): two u64s, then 0x110-byte entries from +0x18 (entry +0: the offset of its name); the record is a 0x58-byte header, the lengths at +8 after a u64 hash,
      then the control section.
    · Resident Evil 4 (Switch 2, NVN2; 23 of its 821 SDF files hold entries, 20,311 stage records): PRAGMATA's entries, with a 0x60-byte record header (the control section at +0x60).
    The stages of one entry form a program, so its vertex / pixel stages are a pair"""
    ver, n = field(d, '<HH', 4, f'{label} SDF header'); out = []
    if not ver and not n: return out   # an empty definition: 16 bytes, version 0, no entries
    if ver != 1: red(f'{label}: SDF version {ver}')
    if not n: return out
    base, size, lens, at = sdf_layout(d, n, label)
    for i in range(n):
        offs = field(d, '<6Q', base + size * i + 0x10, f'{label} SDF entry {i}')
        for st, o in zip(SDF_STAGES, offs):
            if not o: continue
            nctl, ncode = field(d, '<II', o + lens, f'{label} SDF entry {i} {st}'); b = span(d, o + at, nctl + ncode, f'{label} SDF entry {i} {st}'); ctl, code = b[:nctl], b[nctl:]
            why = check(label, st, ctl, code)
            if not why and nvn2_ctl(ctl):   # NVN2: the stage from the control section or the SPH (nvn2_stage); PRAGMATA keeps its 1,407 mesh shaders in the hull slot
                got = nvn2_stage(ctl, code)
                if got == st or (st, got) == ('hs', 'ms'): st = got
                else: why = f'the stage ({got}) does not match the entry slot'
            elif not why and st != 'cs' and sph_stage(code) != st: why = 'the SPH stage does not match the entry slot'
            if why: red(f'{label} SDF entry {i} {st}: {why}')
            out.append((f'{label}#SDF#var{i}', st, ctl, code))
    return out

def kpka_shaders(path, rel, ents, out):
    """→ extra for scan_file's result, as ue_packages: an entry that does not read costs that entry"""
    from romfs import byte_ranges
    lost = Lost()
    with open(path, 'rb') as f, byte_ranges(f) as d:
        blocks = kpka_blocks(path)
        for e in ents:
            label = f'/{rel}#{e[0]:016x}'
            with lost.part(label):
                if e[3] < 0: red(f'{label}: invalid PAK entry size')
                if e[3] < 0x10: continue
                head = kpka_data(d, e, 4, blocks)
                if head == b'SDF\0': out.extend(sdf_shaders(kpka_data(d, e, blocks=blocks), label))
                elif head == OCIO: out.extend(ocio_shaders(kpka_data(d, e, blocks=blocks), label))
    return lost.extra()

OCIO = b'OCIO'
def ocio_shaders(d, label):
    """RE Engine's OpenColorIO pipelines ('OCIO'): the colour transforms the frame's last passes draw with (PRAGMATA: its tonemap and display transform; the frame's final composite had no shaders
    without them, so the picture came out cyan-saturated with each new subtitle drawn over the old ones). Their shaders are stage records as in the game's SDF files (SDF_LAYOUTS): a header with the
    control section's and the code area's lengths at +8 (0x58 bytes in PRAGMATA, 0x60 in Resident Evil 4), the control section, the code area. Found by scanning for NVN2 control sections whose
    record header names their length and whose +0x44 names the code area's after them, since the file's own tables are not known. The records are packed: to 4 bytes in PRAGMATA's larger files
    (8ae6c7ee83bc0563: 63 of its 65 records; compute 2ceb3ec288321a37 at 0x3a9f3c), to 1 in Resident Evil 4's (3472b3eda9a8c309: control sections at 0x3712f3, 0x37173b, ...), so any offset is
    tried. Single stages: the program a pipeline pairs them into is in those tables"""
    out, other = [], 0
    for m in finditer(re.escape(CTL_MAGIC), d):
        c = m.start()
        for hl in (0x58, 0x60):   # the record header's length: its lengths are at c - hl + 8
            if c < hl: continue
            nctl, ncode = struct.unpack_from('<II', d, c - hl + 8)
            ctl, code = d[c:c + nctl], d[c + nctl:c + nctl + ncode]
            if len(code) == ncode and nctl and (not nvn2_ctl(ctl) or struct.unpack_from('<I', ctl, 0x44)[0] == ncode): break
        else: continue
        if not nvn2_ctl(ctl): other += 1; continue
        st = nvn2_stage(ctl, code)
        if (why := check(label, st, ctl, code)): red(f'{label} OCIO record @{c - hl:#x} {st}: {why}'); continue
        out.append((f'{label}#OCIO@{c - hl:x}', st, ctl, code))
    if other: print(f'[RED] {label}: {other} control sections of a GPU other than NVN2 in an OCIO file are left out (no such file has been read yet)', file=sys.stderr)
    return out

def mtspk_shaders(d, label):
    """MT Framework's shader package ('SPK\\0'; The Great Ace Attorney Chronicles keeps its only one, sc\\NX_64\\root, in sa/NX_64/root.arc): after the package's tables every shader is a
    code area followed directly by its control section, back to back to the end of the file (230 vertex shaders, then 230 pixel shaders). Each control section names its code length (+0x704),
    so the code area is the bytes right before it, and every block must start where the previous one ended. The tables that say which vertex and pixel shaders the engine combines are not
    read, so the shaders are paired as single-stage programs (separable_pairs)"""
    out, end, c = [], None, d.find(CTL_MAGIC)
    while c >= 0:
        nctl, ncode = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        a = c - ncode
        if a < 0 or d[a:a + 4] != GFX_MAGIC or end is not None and a != end: red(f'{label} SPK control section @{c:#x}: its code area does not end right before it')
        ctl, code = d[c:c + nctl], d[a:c]
        st = sph_stage(code)
        why = check(label, st, ctl, code) if st else 'no stage in the SPH'
        if why: red(f'{label} SPK @{a:#x}: {why}')
        out.append((f'{label}#MTSPK@{a:#x}', st, ctl, code))
        end = c + nctl; c = d.find(CTL_MAGIC, end)
    if end != len(d): red(f'{label} SPK: the last shader ends at {end}, not at the end of the package ({len(d):#x})')
    return out

def mtarc_shaders(d, label, out):
    for path, m in mtarc_members(d, label):
        if m[:4] == MTSPK: out.extend(mtspk_shaders(m, f'{label}#{path}'))


def mtarc_file(path, rel, found):   # an MT Framework archive (mtarc_members): its shader package
    mtarc_shaders(whole(path), '/' + rel, found)
