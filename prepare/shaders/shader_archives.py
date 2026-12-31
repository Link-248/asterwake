"""Range jobs for indexed archives containing nested shader files."""
import re, split_config, split_decoder, struct, unmarked
from archive_fields import field, red, span, unreadable_why
from bundle_members import bea_members
from decomp import zstd_mod
from game_archives import pkz_entries
from game_freak import ONEPACK, gfpak_members, trinity_entries, trpfs_packs
from mvgl import MVGL, mvgl_index, mvgl_wide
from romfs import open, os
from scan_errors import Lost
from scan_windows import finditer, whole
from shader_blob import scan_blob
from shader_generic import gen_index, gen_indexed, gen_why
from shader_glslc import glslc_shaders
from shader_key import CTL_MAGIC
from shader_mvgl import ranges as legacy_ranges
from shader_program import CS_MAGIC, GFX_MAGIC, check, sph_stage
from shader_unity import unity_shaders
from split_decoder import DecoderServiceError, ForParent, restart_decoder


#   · Trinity packs (Game Freak, Pokémon Legends: Z-A): BNSH inside the files of arc/data.trpfs (Oodle Mermaid, decoded by the game's own decoder in the host), see trpfs_jobs and trinity_shaders

#   · data.arc (Super Smash Bros. Ultimate, smash_arc.py): GLSLC outputs in its SSBH shader databases and BNSH in its effects and UI layouts, each of its current files (zstd) scanned, see smash_arc_jobs

#   · CRA (Camelot, Mario Tennis Fever): BNSH in the FSHA, VFXB and SARC members of the NARC containers in rom:/42, its files scrambled and listed only in the NRO the game decodes at run time, see cra.py and cra_jobs
#   · CPK (CRI's file system, Bayonetta 2): BNSH files ('.vso' / '.pso') in the PlatinumGames DAT archives of the CPK entries (CRILAYLA entries, cpk.py), see cpk_jobs
#       NieR:Automata's DAT members instead prefix length-delimited NVN code and control sections with a binding table (pg_sized_shader)

#   · GFPAK (Game Freak, Pokémon Sword, Pokémon Legends: Arceus): BNSH entries of the archives under bin/archive (Sword's LZ4; Arceus's Oodle Kraken, decoded by the game's own decoder in the host), see gfpak_members
#   · DRPF (New Pokémon Snap): the entries of its 1,034 .drp files, each decrypted in one XorShift stream under a seed the entry carries (drp.py), its Oodle payload decoded by the game's own
#       decoder (oodle) and checked against its seed, then scanned like a loose file (the shaders are GLSLC outputs in the SSBH shader databases of its .nushdb entries), see the DRPF branch of scan_file_in
#   · TT Games' DAT archives (LEGO CITY UNDERCOVER): BNSH files in the .nnx_shaders resources of its RFPK-compressed files, found by the archive's index (ttdat.py), see ttdat_jobs
#   · MVGL (Media.Vision, Digimon Story Time Stranger, The Hundred Line -Last Defense Academy-): NXVS / NXFS containers in the LZ4 'shad' entries of the 64-bit archives, see mvgl_jobs and
#       nxsh_shader; the same containers inside main, see nxsh_in. 32-bit archives with shader entries use the narrow index and Doboz (shader_mvgl)

def pkz_jobs(files, parts=64):
    """Every entry of every PKZ in ranges of about equal stored length (all of Bayonetta 3's shaders are in root_000.pkz, but no file name is relied on). → ([(path, rel, entries), …], the PKZ paths)"""
    pk = [(p, r, pkz_entries(p)) for p, r in files if p.endswith('.pkz')]
    pk = [x for x in pk if x[2] is not None]
    jobs, step = [], sum(e[3] for _, _, es in pk for e in es) / parts
    for p, r, es in pk:
        cur, size = [], 0
        for e in es:
            cur.append(e); size += e[3]
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
    return jobs, {p for p, _, _ in pk}

def pkz_shaders(path, rel, ents, out):
    """A range of PKZ entries (pkz_jobs), each decoded and scanned like a loose file: Oodle Kraken through the game's own decoder in the Mac host (oodle)"""
    with open(path, 'rb') as f:
        for name, comp, off, csz, usz in ents:
            f.seek(off); c = f.read(csz)
            if comp == 'None': d = c
            elif comp == 'OodleKraken': d = split_decoder.oodle(c, usz)
            elif comp == 'ZStandard': d = zstd_mod().decompress(c)
            else: red(f'/{rel}/{name}: compression {comp!r} is not known')
            if len(d) != usz: red(f'/{rel}/{name}: {len(d)} bytes decoded, the entry says {usz}')
            scan_blob(d, f'/{rel}/{name}', out)

CPK = b'CPK '
def cpk_jobs(files, parts=64, names=None):
    """Every entry of every CRI CPK archive in ranges of about equal length (Bayonetta 2: six in the RomFS root, 9.5 GB, 6,091 files, 12 GB of them CRILAYLA-compressed; its shaders are BNSH
    files in shader.dat, shader2.dat and shadereff.dat, but no file name is relied on). → ([(path, rel, entries), …], the CPK paths)
    names ({rel: entry names}, the targeted scan's, cpk_map_entries): only those entries of that CPK, when it has every one of them (Persona 5 Royal: its 30,646 shaders are in 10
    GSC files of ALL_USEU.CPK, which the scan otherwise reads whole in 63 ranges, about 30 min of the phone's split); else every entry. The targeted scan's tables are compared with
    the profile's afterwards (profile_differs), and a difference falls back to the full scan, so a shader outside these entries is never lost"""
    import cpk
    with_head = []
    for p, r in files:
        if p.lower().endswith('.cpk'):
            with open(p, 'rb') as f: h = f.read(4)
            if h != CPK: continue
            try:
                es = cpk.files(p)
                if names and names.get(r):
                    # a name is an entry, or a member path inside one ('<entry>/<member>': an archive in the CPK)
                    ent = {e[0] for e in es}
                    hit = {n: next((n[:i] for i in [len(n)] + [i for i in range(len(n) - 1, 0, -1) if n[i] == '/'] if n[:i] in ent), None) for n in names[r]}
                    if all(hit.values()):
                        want_e = set(hit.values()); keep = [e for e in es if e[0] in want_e]
                        print(f'targeted CPK: /{r}: {len(keep):,} of {len(es):,} entries hold the shaders of the profile\'s shader_map.tsv; only these are read', flush=True); es = keep
                    else: print(f'[RED] /{r}: {sum(1 for v in hit.values() if not v):,} of the map\'s entries are not in the CPK; every entry is read', flush=True)
                with_head.append((p, r, es))
            except (ValueError, struct.error, KeyError, UnicodeDecodeError) as e:   # a layout cpk.py does not read: scanned as a loose file, as before CPKs were read (13 Sentinels and Catherine: Full Body were not checked)
                print(f'[RED] /{r}: the CPK cannot be read ({e}); scanned as one file', flush=True)
    jobs, step = [], sum(e[3] for _, _, es in with_head for e in es) / parts
    for p, r, es in with_head:
        cur, size = [], 0
        for e in es:
            cur.append(e); size += e[3]
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
    return jobs, {p for p, _, _ in with_head}

def is_cpk_job(job):
    """Whether a job from scan_jobs() is a CRI CPK entry range (cpk_jobs): self-contained, no shared archive handle or game decoder session."""
    return (len(job) == 3 and isinstance(job[0], str) and job[0].lower().endswith('.cpk')
            and isinstance(job[2], tuple) and bool(job[2])
            and isinstance(job[2][0], tuple) and len(job[2][0]) == 4)

def cpk_shaders(path, rel, ents, out):
    """A range of CPK entries (cpk_jobs), each decoded (CRILAYLA or stored) and scanned like a loose file → (the Unity bundles' pass pairs, Lost.extra)"""
    import cpk, unityfs
    if split_config.IN_WORKER and any(len(e) >= 4 and e[3] >= split_config.WORKER_FILE for e in ents): raise ForParent
    pairs, lost = set(), Lost()
    with cpk.held(path):
        for e in ents:
            label = f'/{rel}/{e[0]}'
            with lost.part(label):   # one that is damaged or packed in a way cpk.py does not decode costs itself, not the others of its range, and counts as not read
                d = cpk.read(path, e)
                asset = unityfs.bundle_payload(d) if split_config.COMMON is not None else None
                if asset is None:
                    before = len(out)
                    scan_blob(d, label, out)
                    if split_config.GENERIC and len(out) == before and d[:4] == b'HBH1' and os.environ.get('DM_SPLIT_NVN') != '2':
                        ranges = gen_index(d)
                        if not ranges: red(f'{label}: invalid HBH1 table')
                        budget = unmarked.current()
                        if budget.short: continue
                        try: part = gen_indexed(d, ranges, label, budget)
                        except unmarked.Limit as e:
                            budget.short = f'{label}: shader budget exhausted ({e})'
                            red(budget.short)
                        if not part: red(f'{label}: invalid HBH1 program')
                        if why := gen_why(*part[0][1:]): red(f'{label}: {why}')
                        if budget.parts is not None: budget.parts.extend(part)
                        else: out.extend(part)
                    continue
                member = []   # a Unity bundle (Ace Angler: Fishing Spirits, by nxnative's notes); one without type trees takes unityfs.py's layouts at once
                try: pairs |= unity_shaders(asset, label, member, {**{k: unityfs.known_tree(*k) for k in unityfs.KNOWN_TREES}, **(split_config.TREES or {})})
                finally: out.extend(member)
    return pairs, lost.extra()

def mvgl_jobs(files, parts=64):
    """Ranges of 32-bit archives with shader entries and every 'shad' entry of a 64-bit MVGL archive. → ([(path, rel, (MVGL, ((entry name, offset, length, stored length), …))), …], the archive
    paths): each range carries its entries' places, so a job does not read the tables again (Digimon Story Time Stranger's are 28 MB). An archive whose tables do not read is left out
    with a red line, as ue_legacy_jobs leaves out a pak, and is not scanned as a loose file either (a 6.2 GB read fails)"""
    arcs, jobs, taken = [], [], set()
    for p, r in files:
        if not p.lower().endswith('.mvgl'): continue
        with open(p, 'rb') as f:
            head = f.read(0x20)
            try:
                if not mvgl_wide(head):
                    if split_config.GENERIC and (ranges := legacy_ranges(f, head, p, r)):
                        taken.add(p)
                        jobs.extend(ranges)
                    continue
                es = mvgl_index(f)
            except (OSError, ValueError, struct.error) as e:
                print(f'[RED] /{r}: the MVGL archive cannot be read ({e}); its shaders are left out', flush=True); taken.add(p); continue
        arcs.append((p, r, [(n, *es[n]) for n in sorted(es) if n.endswith('.shad')]))
    step = max(1, sum(e[3] for _, _, es in arcs for e in es) / parts)
    for p, r, es in arcs:
        cur, size = [], 0
        for e in es:
            cur.append(e); size += e[3]
            if size >= step: jobs.append((p, r, (MVGL, tuple(cur)))); cur, size = [], 0
        if cur: jobs.append((p, r, (MVGL, tuple(cur))))
    return jobs, {p for p, _, _ in arcs} | taken

def nxsh_shader(d, label):
    """One NX?S container (NXVS vertex, NXFS pixel): +0x04 its length, +0x0c / +0x10 the control section's offset and length, +0x14 / +0x18 the code area's"""
    n, _, co, cn, ko, kn = field(d, '<IIIIII', 4, f'{label} NX?S header')
    if n != len(d): red(f'{label}: the NX?S header says {n:#x} bytes, the entry has {len(d):#x}')
    ctl, code = span(d, co, cn, f'{label} control section'), span(d, ko, kn, f'{label} code area')
    st = 'cs' if code[:4] == CS_MAGIC else sph_stage(code) if code[:4] == GFX_MAGIC else None
    why = check(label, st, ctl, code) if st else 'unknown shader stage'
    if why: red(f'{label}: {why}')
    return (label, st, ctl, code)

NXSH = re.compile(rb'NX[VFCGHD]S')
def nxsh_in(d, label, skip):
    """Every NX?S container inside d whose header holds (control section at +0x40, the code area after it, both inside its length) and whose shader passes the checks: the shaders,
    and each container's span added to skip. Digimon Story Time Stranger keeps its engine's own shaders in main as such containers (172 pixel, 28 vertex, 2 compute), the first scene's
    among them; raw_shaders' control-section rules paired none of them (the code area lies after the control section's assembly text, not at its own length) and the game drew black"""
    out = []
    for m in finditer(NXSH, d):
        a = m.start()
        if a & 3 or a + 0x1c > len(d): continue
        n, _, co, cn, ko, kn = struct.unpack_from('<IIIIII', d, a + 4)
        if co != 0x40 or not (0x40 <= ko and ko + kn <= n) or a + n > len(d) or d[a + co:a + co + 4] != CTL_MAGIC or co + cn > ko: continue
        ctl, code = d[a + co:a + co + cn], d[a + ko:a + ko + kn]
        st = 'cs' if code[:4] == CS_MAGIC else sph_stage(code) if code[:4] == GFX_MAGIC else None
        if not st or check(label, st, ctl, code): continue
        out.append((f'{label}#NXSH@{a:#x}', st, ctl, code)); skip.append((a, a + n))
    return out

def mvgl_shaders(path, rel, ents, out):
    """A range of a 64-bit MVGL archive's 'shad' entries (mvgl_jobs), labelled /<archive>/<entry path>: an entry whose stored length is below its length is one LZ4 block; an NX?S
    container is read by its header, anything else scanned like a loose file"""
    with open(path, 'rb') as f:
        for nm, off, n, cn in ents:
            label = f'/{rel}/' + nm.replace('\\', '/')
            f.seek(off); d = f.read(cn)
            if len(d) != cn: red(f'{label}: {len(d)} of its {cn} stored bytes are in the archive')
            if cn > n: red(f'{label}: {cn} bytes stored for {n}, more than an LZ4 block or a stored entry takes')
            if cn < n:
                import lz4.block
                try: d = lz4.block.decompress(d, uncompressed_size=n)
                except lz4.block.LZ4BlockError as e: red(f'{label}: invalid LZ4 block: {e}')
                if len(d) != n: red(f'{label}: its LZ4 block holds {len(d)} of {n} bytes')
            if d[:2] == b'NX' and d[3:4] == b'S': out.append(nxsh_shader(d, label))
            else: scan_blob(d, label, out)

# TT Games' DAT archives (ttdat.py), LEGO CITY UNDERCOVER (010085500130A000): read whole, its archives gave only main's 331 shaders; read file by file, 24,393
TTDAT = 'TT Games DAT'   # job tag of a range of a DAT archive's files (ttdat_jobs)
def ttdat_jobs(files, parts=64):
    """Every file of every TT Games DAT archive (found by its index, not its name) in ranges of about equal length: LEGO CITY UNDERCOVER's five, 14.7 GB of files, 61,000 of them RFPK-
    compressed; its shaders are BNSH files in the .nnx_shaders resources, but no file name is relied on. → ([(path, rel, (TTDAT, files)), …], the DAT paths). An archive whose index does
    not read (another index version) is scanned as one file, as before"""
    import ttdat
    dats = []
    for p, r in files:
        if not ttdat.is_ttdat(p): continue
        try: dats.append((p, r, ttdat.files(p)))
        except (ValueError, struct.error) as e: print(f'[RED] /{r}: the DAT index cannot be read ({e}); scanned as one file', flush=True)
    jobs, step = [], max(sum(e[3] for _, _, es in dats for e in es) / parts, 1)
    for p, r, es in dats:
        cur, size = [], 0
        for e in es:
            cur.append(e); size += e[3]
            if size >= step: jobs.append((p, r, (TTDAT, tuple(cur)))); cur, size = [], 0
        if cur: jobs.append((p, r, (TTDAT, tuple(cur))))
    return jobs, {p for p, _, _ in dats}

def ttdat_shaders(path, rel, ents, out):
    """A range of a DAT archive's files (ttdat_jobs), each decoded (RFPK / ZIPX chunks, or stored) and scanned like a loose file; labels /<DAT>/<path in the archive>"""
    import ttdat
    with open(path, 'rb') as f:
        for e in ents:
            try: d = ttdat.read(path, e, f)
            except ValueError as x: print(f'[RED] /{rel}/{e[0]}: {x}; not scanned', flush=True); continue
            scan_blob(d, f'/{rel}/{e[0]}', out)

CRA = b'CRA.'
def cra_jobs(candidates, parts=64, nros=()):
    """Every file of Camelot's archive in ranges of about equal length (Mario Tennis Fever: the whole game in rom:/42, 8,671 files, 7.6 GB; cra.py). Its index is in the NRO the game decodes at run time,
    one of nros (runtime_nros). → ([(path, rel, entries), …], the archive paths)"""
    jobs, arcs = [], set()
    for p, r in candidates:
        import cra
        idx = None
        for _, body in nros:
            try: idx = cra.index(body); break
            except cra.Error: continue
        if idx is None: red(f'/{r}: a CRA archive, and none of the game\'s {len(nros)} NROs (DM_NRO_DIR {os.environ.get("DM_NRO_DIR")}, else those a boot stub packs into main) holds its file table')
        es = idx.files()
        step = sum(e[2] for e in es) / parts
        cur, size = [], 0
        for e in es:
            cur.append(e); size += e[2]
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
        arcs.add(p)
    return jobs, arcs

def cra_shaders(path, rel, ents, out):
    """A range of a CRA archive's files, unscrambled and scanned like loose files; sound and movies (their magics: FSTM, EBML) are left out by their first block, as unscrambling is the slow part"""
    import cra
    with open(path, 'rb') as f:
        for e in ents:
            if cra.head(f, e)[:4] in (b'FSTM', b'\x1aE\xdf\xa3'): continue
            scan_blob(cra.undo(cra.read(f, e)), f'/{rel}/{e[1]}', out)

def trpfs_jobs(files, parts=64):
    """Game Freak's Trinity engine (Pokémon Legends: Z-A): almost everything is in arc/data.trpfs, packs of files, with arc/data.trpfd as their index, both FlatBuffers. The descriptor's root table:
    0 file hashes [u64], 1 pack names [string], 2 file infos [{0 pack index u64}] (in file hash order), 3 pack infos [{0 pack size u64, 1 file count u64}]. The file system: 'ONEPACK\\0', u64 offset of its
    root table {0 pack name hashes [u64], 1 pack offsets [u64]}, each pack a table of its own at its offset. A pack is named through its first file's hash (its own name hash is not a plain FNV-1a of the
    descriptor's name). → ([(path, rel, ((pack offset, pack name, size), …)), …] in about equal sizes, the paths taken)"""
    jobs, taken = [], set()
    for p, r in files:
        if not p.endswith('.trpfs') or not os.path.exists(p[:-1] + 'd'): continue
        with open(p, 'rb') as f:
            if f.read(8) != ONEPACK: continue
        try: packs = trpfs_packs(p, r, jobs)
        except (struct.error, IndexError, ValueError, OverflowError) as e:
            jobs.append((p, r, ('unreadable', unreadable_why(e, r))))
            packs = []
        cur, size, step = [], 0, sum(s for _, _, s in packs) / parts
        for off, name, s in sorted(packs):
            cur.append((off, name, s)); size += s
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
        taken |= {p, p[:-1] + 'd'}
    return jobs, taken

def smash_arc_jobs(files, parts=128):
    """Super Smash Bros. Ultimate's data.arc (17.6 GB, smash_arc.py): the game's current files, in ranges of about equal stored size. → ([(path, rel, entries), …], the paths taken)"""
    import smash_arc
    jobs, taken = [], set()
    for p, r in files:
        if not p.endswith('.arc'): continue   # only .arc files are opened (MT Framework's ARC archives share the extension, not the magic)
        with open(p, 'rb') as f:
            if f.read(8) != smash_arc.MAGIC: continue
        ents = smash_arc.files(p, regions=True)   # every region's files: some effects exist only in other regions'
        if ents is None: continue
        taken.add(p)
        cur, size, step = [], 0, sum(e[2] for e in ents) / parts
        for e in ents:
            cur.append(e); size += e[2]
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
    return jobs, taken

def smash_arc_shaders(path, rel, ents, out):
    """Each file of a range scanned as a file of its own: GLSLC outputs in the SSBH shader databases ('HBSS' … 'RDHS', the .nushdb files: 41 in 13.0.5), BNSH in the effects ('EFFN') and the UI
    layout archives (SARC). Labels name the file by its format (an SSBH resource by its type, 'SHDR') and its path's hash40: /data.arc/SHDR#<hash40>"""
    from romfs import mmap
    import smash_arc
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for e in ents:
            if not e[3]: continue
            b = smash_arc.read(d, e)
            kind = b[0x13:0x0f:-1] if b[:4] == b'HBSS' else b[:4]
            label = f'/{rel}/{kind.decode("latin1") if kind.isalnum() else "data"}#{e[0]:010x}'
            n = len(out); scan_blob(b, label, out)
            if len(out) == n and b'\x91\x68\x86\x19' in b: out.extend(glslc_shaders(b, label, need=False))

def trinity_shaders(path, rel, packs, out):
    """A range of Trinity packs (trpfs_jobs). Pack table: 0 file hashes [u64], 1 files [{1 compression i8 (3 = Oodle; stored otherwise), 2 level u8, 3 length u64, 4 data [u8]}]; each file is scanned like a loose one"""
    from romfs import mmap
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        first, lost = '', 0
        for off, name, size in packs:
            try:
                with memoryview(d)[off:off + size] as pack:
                    entries = trinity_entries(pack)
            except (struct.error, IndexError, ValueError) as e:
                why = unreadable_why(e, f'{rel}: pack at {off:#x}'); first = first or why; lost += 1
                print(f'[RED] {why} (its shaders are left out)', flush=True)
                continue
            for h, comp, n, st, sz in entries:
                label = f'/{rel}#{name}#{h:016x}'
                try:
                    data = d[off + st:off + st + sz]
                    if comp == 3: data = split_decoder.oodle(data, n)
                    elif sz != n: red(f'/{rel}#{name}: file {h:016x} has compression {comp} ({sz} → {n} bytes), which is not known')
                    scan_blob(data, label, out)
                except DecoderServiceError as e:
                    restart_decoder(e)
                    why = unreadable_why(e, label); first = first or why; lost += 1
                    print(f'[RED] {why} (its shaders are left out)', flush=True)
    return ('unreadable', first, lost) if lost else None

SMASH_ARC = struct.pack('<Q', 0xABCDEF9876543210)   # smash_arc.MAGIC (scan_file reads only the first bytes, without importing the reader)

DRP = struct.pack('<I', 0x7F0E5359)   # drp.MAGIC, Crc32("DRPF") (scan_file reads only the first bytes, without importing the reader)


def drp_shaders(path, rel, found):   # a DRPF archive (New Pokémon Snap, drp.py): each entry decrypted and decoded (its Oodle payload by the game's own decoder, oodle), then scanned as a file of its own
    from romfs import mmap
    import drp
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for nm, m in drp.entries(d, '/' + rel, split_decoder.oodle):
            n = len(found)
            scan_blob(m, f'/{rel}#{nm}', found)
            if len(found) == n and b'\x91\x68\x86\x19' in m: found += glslc_shaders(m, f'/{rel}#{nm}', need=False)   # a .nushdb holds GLSLC outputs, as Smash's data.arc's do


def bea_shaders(path, rel, found):   # a Bezel Engine archive (bea_members): each entry scanned as a file of its own (the shaders are BNSH in its .bfsha entries)
    for nm, m in bea_members(whole(path), '/' + rel): scan_blob(m, f'/{rel}/{nm}', found)


def gfpak_shaders(path, rel, found):   # a Game Freak archive (gfpak_members): each entry scanned as a file of its own (the shaders are BNSH entries)
    for nm, m in gfpak_members(whole(path), '/' + rel, split_decoder.oodle): scan_blob(m, f'/{rel}{nm}', found)
