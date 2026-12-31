"""Archive discovery, job order and targeted profile selection."""
import collections, contextlib, re, split_config, time
from archive_fields import unreadable_why
from game_archives import VZIP, ZIP
from romfs import open, os, saved_heads
from scan_errors import no_format
from shader_archives import CRA, cpk_jobs, cra_jobs, mvgl_jobs, pkz_jobs, smash_arc_jobs, trpfs_jobs, ttdat_jobs
from shader_capcom import kpka_jobs
from shader_datnx import datnx_jobs
from shader_local_zip import local_jobs, store
from shader_monolith import arh_jobs
from shader_mt import mt_jobs
from shader_octane import OCTANE
from shader_resources import PDAT, bdt_jobs, frostbite_jobs, linkdata_jobs, pdat_jobs
from shader_tiger import tiger_jobs
from shader_unreal import ue_legacy_jobs
from shader_zip import zip_jobs
from split_decoder import DecoderServiceError


def posix_rel(path, root):   # a file's path in the RomFS, with '/' on every system (Windows' relpath gives '\\'): the readers match these, and the map's source column records them
    r = os.path.relpath(path, root)
    return r.replace(os.sep, '/') if os.sep != '/' else r

class Fallback(Exception): pass   # the targeted scan cannot give the full scan's outputs (split_tables)

def build_id(path):
    """An NSO's build ID as game.tsv's build rows write it: the first 16 of the 32 bytes at header +0x40, in hex; None when it is not an NSO"""
    with open(path, 'rb') as f: h = f.read(0x60)
    return h[0x40:0x50].hex() if len(h) >= 0x60 and h[:4] == b'NSO0' else None

NOT_ROMFS = ('/glslc_capture/', '/ue_shaders/', '/nvn_shdump')   # map sources that are no RomFS file (main's have no leading '/'): main() reads them on every run

def profile_files(files, main_v):
    """DM_SPLIT_TARGETED=1 (the phone's split, pack_android.py's): the RomFS files that hold the shaders of the profile's shader_map.tsv, when each main's build is one
    of the profile's build rows. A map row's source names where its key first appears: a RomFS file, or a member inside one ('/Lib/agl/agl_resource.sarc.zs/agl_technique_pfx.sharcb#BAHS@...'
    is in the RomFS file Lib/agl/agl_resource.sarc.zs), with the scan's version tags (v327680/..., aoc/...). Its file is the prefix of the source, ending at a '/', '#' or ':'
    or the end, that is a file of the dump (source_file). With them the files of the profile's shader_files.tsv, when it has one. → ({relative path}, None), or (None, why the
    targeted scan is not taken)"""
    m = split_config.GAME.table('shader_map.tsv')
    if not os.path.isfile(m): return None, 'the profile has no shader_map.tsv'
    builds = {b.get('main') for b in split_config.GAME.builds().values()} - {None}
    for p in main_v:
        b = build_id(p)
        if b not in builds: return None, f'main\'s build {b} is not one the profile was made from ({", ".join(sorted(builds)) or "it has no build rows"})'
    rels, want = {r for _, r in files}, set()
    for s in map_sources():
        r = source_file(s, rels)
        if r is None: return None, f'the profile\'s shader_map.tsv names /{s}, and the dump has no such file'
        want.add(r)
    # the files that hold only copies of shaders found earlier name no row's source, but their variations can pair them anew (Donkey Kong Bananza: 42 of its 15,576
    # pairs): the profile's shader_files.tsv (a full split's, DM_SPLIT_FILES) lists every file a shader was found in. One it names that the dump lacks is passed over:
    # the comparison with the profile's tables decides
    fl = split_config.GAME.table('shader_files.tsv')
    if os.path.isfile(fl):
        with open(fl, encoding='utf-8') as f: want |= {r for ln in f if not ln.startswith('#') and (r := ln.rstrip('\n')) in rels}
    return want, None

def map_sources():
    """The RomFS sources of the profile's shader_map.tsv, without their leading '/' (main's and the captures' are not RomFS files: NOT_ROMFS)"""
    srcs = set()
    with open(split_config.GAME.table('shader_map.tsv'), encoding='utf-8') as f:
        for ln in f:
            c = ln.rstrip('\n').split('\t')
            if len(c) > 4 and c[0].endswith('.bin') and c[4].startswith('/') and not c[4].startswith(NOT_ROMFS): srcs.add(c[4][1:])
    return srcs

def source_file(s, rels):
    """The RomFS file of a map source (without its leading '/'): the shortest prefix ending at a '/', '#' or ':' or the end that is a file of the dump (rels), or None.
    ':' ends a Unity bundle's file before its member ('/Data/data.unity3d:Resources/...'): without it Fire Emblem Engage, Castlevania: Belmont's Curse and Pokémon
    Brilliant Diamond found no file for such a source, and the targeted scan was not taken"""
    return next((s[:i] for i in [i for i, ch in enumerate(s) if ch in '/#:'] + [len(s)] if s[:i] in rels), None)

def cpk_map_entries(files):
    """The targeted scan's CPK entries (cpk_jobs' names): {rel of a .cpk of files: {entry names}} from the map's sources '/<cpk>/<entry>#…' (cpk_shaders labels each
    shader '/<rel>/<entry name>' and its container), the entry being the source between the CPK's path and its first '#'"""
    cpks = {r for _, r in files if r.lower().endswith('.cpk')}
    if not cpks: return {}
    out = {}
    for s in map_sources():
        r = source_file(s, cpks)
        if r and len(s) > len(r) + 1 and s[len(r)] == '/': out.setdefault(r, set()).add(s[len(r) + 1:].split('#', 1)[0])
    return out

def ue_map_entries(files):
    """Map pak paths to member labels from shader_map.tsv."""
    paks = {r for _, r in files if r.endswith('.pak')}
    if not paks: return {}
    out = {}
    for source in map_sources():
        rel = source_file(source, paks)
        if rel and source[len(rel):].startswith('#'):
            member, _, record = source[len(rel) + 1:].rpartition('#')
            if member and re.fullmatch(r'UE[0-9a-f]+', record): out.setdefault(rel, set()).add(member)
    return out

def profile_differs(t, pairsout, psopairsout):
    """None when each table the targeted scan made is the profile's byte for byte (the profile's tables are a full scan's of the same build), else which is not.
    A file that holds only shaders found earlier is named in no row's source, but its variations can still pair them (var_pairs, mesh_facts): unless the profile's
    shader_files.tsv lists it, the targeted scan leaves it out, and this comparison sends such a dump to the full scan. A table the profile does not have is not compared.
    A registered build may lack keys of the map (shader_optional.tsv: Mario Kart World 1.8.0 as update 917504 lacks one agl compute program). The targeted scan reads the
    file each such key's row names, so a key it did not find is not in the dump: the profile's tables less those keys (absent_tables) are what a full scan of it makes"""
    have = {r[3] for r in t['rows']}
    absent = optional_keys() & (map_keys(split_config.GAME.table('shader_map.tsv')) - have)
    for name, text in (('shader_map.tsv', t['map']), ('shader_facts.tsv', t['facts']), ('shader_pairs.tsv', t['pairs'] if pairsout else None), ('pso_pairs.tsv', t['pso'] if psopairsout else None)):
        p = split_config.GAME.table(name)
        if text is None or not os.path.isfile(p): continue
        with open(p, encoding='utf-8', newline='') as f: want = absent_tables(name, f.read(), absent)
        # the comment lines are left out: they name the game and the split's wording at the time, which a newer split or a renamed profile changes
        # (Orbitals Deluxe Edition: its map's first line named the title ID, the split now writes the game's name, and every file was scanned in full)
        if tables_data(want) != tables_data(text): return f'made a {name} that differs from the profile\'s'
    if absent: print(f'targeted split: compared with the profile\'s tables less the {len(absent)} shader(s) of shader_optional.tsv this dump does not have ({", ".join(sorted(absent)[:3])})', flush=True)
    return None

def tables_data(text):   # a table's lines less its comment lines ('#')
    return [ln for ln in text.splitlines() if not ln.startswith('#')]

def optional_keys():
    """The keys of the profile's shader_map.tsv that only some of its registered builds have (shader_optional.tsv; prepare/pack/pack_android.py optional_keys)"""
    p = split_config.GAME.table('shader_optional.tsv')
    if not os.path.isfile(p): return set()
    with open(p, encoding='utf-8') as f: return {ln.split('\t')[0] for ln in f.read().splitlines() if ln and not ln.startswith('#')}

def map_keys(path):
    """The keys of a shader_map.tsv's package rows (column 4)"""
    with open(path, encoding='utf-8') as f: return {c[3] for c in (ln.rstrip('\n').split('\t') for ln in f) if len(c) > 4 and c[0].endswith('.bin')}

def absent_tables(name, text, absent):
    """A profile table as the split of a dump without the keys absent writes it: their rows left out, and in shader_map.tsv the later rows of each package
    renumbered (split_tables counts a package's rows as it writes them). The comment and header lines stay"""
    if not absent: return text
    out, idx = [], collections.Counter()
    for ln in text.splitlines(keepends=True):
        c = ln.rstrip('\n').split('\t')
        if ln.startswith('#') or len(c) < 2: out.append(ln); continue
        if name == 'shader_map.tsv':
            if len(c) <= 4 or not c[0].endswith('.bin'): out.append(ln); continue   # the column header
            if c[3] in absent: continue
            c[1] = str(idx[c[0]]); idx[c[0]] += 1; out.append('\t'.join(c) + '\n')
        elif not absent.intersection(c): out.append(ln)
    return ''.join(out)

def archive_candidates(files):
    """Classify CRA, ZIP (including VZIP), PDAT and TT DAT in one pass. Keep each reader's input order and only retain matches."""
    import ttdat
    cra, zips, pdat, dat = [], [], [], set()
    shown = time.monotonic()
    root, heads = saved_heads() or ('', {})   # what the survey read of the package (Prepare)
    top = len(root) + 1
    for i, (p, r) in enumerate(files):
        # the full scan gives every RomFS file (186,583 in Ocarina of Time): a 'progress' line at most twice a second, so the phone's card counts them instead of
        # standing still (the scan's own lines start again from 0 after it)
        if len(files) >= 1000 and time.monotonic() - shown >= 0.5: print(f'progress: {i}/{len(files)}', flush=True); shown = time.monotonic()
        # Default read-ahead can inflate an entire small NUP member just to identify it.
        known = heads.get(p[top:]) if heads and p.startswith(root) else None
        with contextlib.nullcontext() if known else open(p, 'rb', buffering=8) as f:
            head = bytes.fromhex(known[1][:16]) if known else f.read(8)
            h = head[:4]
            if h == CRA: cra.append((p, r)); continue
            if h == PDAT: pdat.append((p, r)); continue
            if h in (ZIP, VZIP) or split_config.GENERIC and h == OCTANE: zips.append((p, r))
            # A failed ZIP can still fall through to TT DAT. Rule out impossible spans here and leave signature reads to ttdat_jobs on unclaimed files.
            at = ttdat.index_at(head)
            if at and at[1]:
                try:
                    if sum(at) > (known[0] if known else f.seek(0, 2)): continue
                except (OSError, ValueError):
                    pass  # let the DAT reader handle a failed size check
                dat.add(p)
    return cra, zips, pdat, dat

def indexed(reader, files, bad, **options):
    """An archive kind's (jobs, paths taken). A failed index costs only its reader: its files go to the ordinary scan, and bad gets a job that names the reason, so the split
    counts as incomplete and the app goes on without the part (shaders made during play cover it)"""
    try: return reader(files, **options)
    except (Exception, SystemExit) as e:
        if no_format(e) or isinstance(e, DecoderServiceError): raise
        path, rel = files[0]
        bad.append((path, rel, ('unreadable', unreadable_why(e, reader.__name__))))
        return [], set()

def scan_jobs(files, want=None, mains=(), nros=(), archive_sizes=None):
    """The scan's jobs: (archive ranges, the other files). Each archive kind's index sees every file (a PAK's newest copy of a path, an index beside its data); with
    want, only the jobs of those files are kept, in the full scan's order. nros: the game's runtime NROs (runtime_nros), where Camelot's archive keeps its file table"""
    big = [j for p, r in files for j in (linkdata_jobs(p, r) or [])]   # Three Houses' 6.9 GB DATA1.bin: one job per range of entries, not one read of the whole file
    linkdata, bad = {j[0] for j in big}, []
    pak_jobs, paks = indexed(kpka_jobs, files, bad)   # Monster Hunter Rise's PAKs: the newest copy of each path, in ranges of entries
    tr_jobs, trp = indexed(trpfs_jobs, files, bad)   # Pokémon Legends: Z-A's Trinity packs (data.trpfs and its index data.trpfd), decoded by the game's own Oodle in the host
    ue_jobs, uep = indexed(ue_legacy_jobs, files, bad, mains=mains, sizes=archive_sizes,
                          names=ue_map_entries(files) if want is not None else None)
    bd_jobs, bdts = indexed(bdt_jobs, files, bad)   # Dark Souls Remastered's dvdbnd archives: the entries of each .bdt by its .bhd5 index, in ranges
    arc_jobs, arcs = indexed(smash_arc_jobs, files, bad)   # Super Smash Bros. Ultimate's data.arc: its current files, in ranges
    pz_jobs, pkzs = indexed(pkz_jobs, files, bad)   # Bayonetta 3's PKZ archives, Oodle Kraken decoded by the game's own decoder in the host
    ck_jobs, cpks = indexed(cpk_jobs, files, bad, names=cpk_map_entries(files) if want is not None else None)   # Bayonetta 2's CRI CPK archives (CRILAYLA entries); targeted, the map's entries only
    # Portal's game.zip (Deflate members), Mario Tennis Fever's CRA archive, and Kirby Air Riders' PDAT archives. Each is found by its first bytes, so this opens each
    # file it is given: only the wanted ones, since none of them needs another file (Mario Kart World's 206,326 RomFS files took 29 s here on a Mac and minutes on a
    # Windows PC before the targeted scan had printed anything)
    by_head = files if want is None else [f for f in files if f[1] in want]
    cra_files, zip_files, pdat_files, dat_paths = archive_candidates(by_head)
    cr_jobs, cras = indexed(cra_jobs, cra_files, bad, nros=nros)
    zp_jobs, zips = indexed(zip_jobs, zip_files, bad)
    ah_jobs, arhs = indexed(arh_jobs, files, bad)   # Monolith's ARH1/ARD archives and embedded XBC1/HCPS programs
    fb_jobs, fbs = indexed(frostbite_jobs, files, bad)   # EA SPORTS FC 27's Frostbite bundles, Oodle Leviathan decoded by the game's own decoder in the host
    pd_jobs, pdats = indexed(pdat_jobs, pdat_files, bad)
    big += pak_jobs + tr_jobs + ue_jobs + bd_jobs + arc_jobs + pz_jobs + ck_jobs + cr_jobs + zp_jobs + ah_jobs + fb_jobs + pd_jobs
    files = [(p, r) for p, r in files if p not in linkdata and p not in paks and p not in trp and p not in uep and p not in bdts and p not in arcs and p not in pkzs and p not in cpks and p not in cras and p not in zips and p not in arhs and p not in fbs and p not in pdats]
    # Digimon Story Time Stranger's 64-bit MVGL archives and LEGO CITY UNDERCOVER's TT Games DAT archives, among the files no reader above took (so none of theirs changes hands), and
    # only the wanted ones, as by_head. Only seek to a possible DAT signature here, after earlier readers have taken their files. Their jobs come after the others', which keep their places
    rest = files if want is None else [f for f in files if f[1] in want]
    mv_jobs, mvgls = indexed(mvgl_jobs, rest, bad)
    tt_jobs, tts = indexed(ttdat_jobs, [(p, r) for p, r in rest if p in dat_paths], bad)
    tg_jobs, tigers = indexed(tiger_jobs, [(p, r) for p, r in files if r.lower().endswith('.tiger')], bad) if split_config.GENERIC else ([], set())
    mt, parts = indexed(mt_jobs, [(p, r) for p, r in files if r.endswith(('.mt', '.mt.index'))], bad) if split_config.GENERIC else ([], set())
    nx, datnx = indexed(datnx_jobs, [(p, r) for p, r in rest if r.lower().endswith('.datnx') and p not in tts], bad) if split_config.GENERIC else ([], set())
    taken = mvgls | tts | tigers | parts | datnx
    local, stores = indexed(local_jobs, [(p, r) for p, r in files if store(r) and p not in taken], bad, want=want) if split_config.GENERIC else ([], set())
    big += mv_jobs + tt_jobs + tg_jobs + mt + nx + local + bad
    taken.update(stores)
    files = [(p, r) for p, r in files if p not in taken]
    if want is not None: big, files = [j for j in big if j[1] in want], [f for f in files if f[1] in want]
    return big, files
