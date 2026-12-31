"""Unreal pak and IoStore jobs, inline shaders and shader code archives."""
import collections, contextlib, itertools, nup, posixpath, re, split_config, split_decoder, split_progress, struct, sys, uepak
from archive_fields import red
from decomp import ZLIB_HEAD, zlib_block
from romfs import os
from scan_errors import Lost
from scan_windows import whole, finditer
from shader_key import CTL_MAGIC, NVN2_KEY_CTL, nvn2_ctl
from shader_program import CS_MAGIC, GFX_MAGIC, check, nvn2_stage, sph_stage
from split_decoder import DecoderServiceError, ForParent
from ue3 import UE3_TAG, ue3_body


#   · Unreal Engine 3 (Batman: Arkham Knight): shader records in its global shader cache (BMSG) and in the packages (the combined shader cache), whose compressed chunks are Oodle blocks decoded by the game's own decoder in the host, see ue3_body and ue3_shaders

def ue3_shaders(d, label):
    """Shader records of an Unreal Engine 3 game's shader caches (Batman: Arkham Knight: GlobalShaderCache-Switch.bin, 'BMSG', 1,847 shaders; CombinedShaderCache-Switch.xxx, a package holding
    22,874 once its chunks are decoded, ue3_body; none of 68 other packages sampled holds any): u32 record length, u32 code area length, u32 control length (0x880), on the global cache one more u32,
    then the code area, right followed by its control section. Found by the control section's magic, its code area length (+0x704) back to the code area's magic, and the two lengths in front.
    The engine combines vertex and pixel shaders per draw, so they are paired as single-stage programs (separable_pairs)"""
    out = []
    for m in finditer(re.escape(CTL_MAGIC), d):
        c = m.start()
        if c + 0x708 > len(d): continue
        n = struct.unpack_from('<I', d, c + 0x704)[0]; a = c - n
        if a < 12 or d[a:a + 4] not in (GFX_MAGIC, CS_MAGIC): continue
        nctl = next((lc for k in (4, 8) if a - k - 4 >= 0 for ln, lc in [struct.unpack_from('<II', d, a - k - 4)] if ln == n and 0x760 <= lc <= 0x1000), None)
        if nctl is None or c + nctl > len(d): continue
        ctl, code = d[c:c + nctl], d[a:c]
        st = 'cs' if code[:4] == CS_MAGIC else sph_stage(code)
        why = check(label, st, ctl, code) if st else 'no stage in the code area header'
        if why: red(f'{label}: shader record at {c:#x} ({st}): {why}')
        out.append((f'{label}#UE3@{c:x}', st, ctl, code))
    return out

UE_LEGACY, UE_IO = 'UE legacy pak', 'UE IoStore'
# Non-package sidecars in an inline Unreal pak. Their outer blocks can be encrypted and compressed.
UE_SIDECARS = ('.ini', '.uplugin', '.locmeta', '.locres', '.ufont', '.ttf', '.otf',
               '.awb', '.acb', '.bnk', '.wem', '.wav', '.ogg', '.usm', '.mp4', '.bk2')
def ue_member_kind(mounted):
    path = '/' + mounted.lower().strip('/')
    if path.endswith('.ushaderbytecode'): return 'shared'
    if path.endswith(UE_SIDECARS) or '/config/' in path and path.endswith('.json'): return 'sidecar'
    if posixpath.basename(path).startswith('globalshadercache-') and path.endswith('.bin'): return 'global'
    if path.endswith('.uexp'): return 'export'
    if path.endswith(('.uasset', '.umap')): return 'package'
    if '/shaders/' in path: return 'shader'
    return 'other'

UE_V6_ASSETS = frozenset('''
    .wem .bnk .ubulk .bk2 .png .ttf .otf .ufont .res .locres .locmeta .ini .txt
    .json .csv .xml .pem .dict .brk .icu .nrm .cfu .cnv .ace .tps .uplugin
    .uproject .upluginmanifest .dat
'''.split())

def ue_legacy_jobs(files, parts=64, mains=(), sizes=None, names=None):
    """Winning inline pak members and IoStore export bundles. A shared library in the same mount
    has its own reader. Opaque members also retain the ordinary scan at physical file offsets.
    A pak whose index is encrypted (Little Nightmares II: Helios-Switch.pak, version 8, every entry encrypted too) is opened with the AES key from mains, the ExeFS main of every version
    (uepak.Keys), and its jobs carry the key: (UE_LEGACY, names, key). An encrypted container (DRAGON BALL Sparking! ZERO: every pakchunk*-Switch.utoc, the index of the pak beside each
    encrypted too) is read with the key that opens that pak, else the first key found, and its jobs carry it: (UE_IO, chunks, key).
    → ([(pak path, rel, (UE_LEGACY, names[, key])) or (TOC path, rel, (UE_IO, chunk indices[, key])), …] in about equal raw sizes, the pak and container paths taken)"""
    key_of = uepak.Keys(mains)
    strict = sys.platform == 'android'
    def key(p):
        try: return key_of(p)
        except (uepak.NotContainer, OSError, ValueError, struct.error): return None   # an unreadable pak is reported below, for itself
    jobs = []
    def broken(p, r, why):
        print(f'[RED] /{r}: {why}; its shaders are left out', flush=True)
        if strict: jobs.append((p, r, ('unreadable', f'/{r}: {why}'))); taken.add(p)
    paks = [(p, r) for p, r in files if p.endswith('.pak')]
    view, keys, taken = {}, {}, set()
    for p, r in sorted(paks, key=lambda x: uepak.mount_order(x[1])):
        try:
            keys[p] = key_of(p)
            pk = uepak.Pak(p, keys[p])
            members, physical = {}, False
            folder = os.path.dirname(p)
            with pk.f:
                for name in pk.files:
                    mounted = pak_path(pk.mount, name)
                    if pk.version == 6 and posixpath.splitext(mounted)[1].lower() in UE_V6_ASSETS: continue
                    kind = ue_member_kind(mounted)
                    if kind in ('shared', 'other', 'shader'): physical = True
                    if kind in ('shared', 'sidecar'): continue
                    members[folder, mounted] = (p, r, name, pk.entry(name)['raw'])
            view.update(members)
            for name in pk.deleted:
                view.pop((folder, pak_path(pk.mount, name)), None)
            if not physical: taken.add(p)
        except uepak.NotContainer: continue
        except (OSError, ValueError) as e:
            broken(p, r, f'the pak cannot be read ({e})')
    if names:
        keep, found = {}, set()
        for slot, member in view.items():
            rel, label = member[1], pak_label(slot[1])
            if label in names.get(rel, ()):
                keep[slot] = member
                found.add((rel, label))
        missing = {(rel, label) for rel, labels in names.items() for label in labels} - found
        if missing:
            print(f'[RED] targeted UE pak: {len(missing):,} members from shader_map.tsv are missing; scanning all members', flush=True)
        else:
            print(f'targeted UE pak: scanning {len(keep):,} of {len(view):,} members from shader_map.tsv', flush=True)
            view = keep
    chunks = {}
    for p, r in sorted(((p, r) for p, r in files if p.endswith('.utoc')), key=lambda x: uepak.mount_order(x[0])):
        try: t = uepak.Toc(p)
        except (OSError, ValueError, struct.error) as e:
            if isinstance(e, uepak.NotContainer): continue
            broken(p, r, f'the container cannot be read ({e})'); continue
        bundles = t.export_bundles()
        if not bundles: continue
        if t.encrypted:
            beside = p[:-len('.utoc')] + '.pak'
            beside_key = key(beside) if os.path.exists(beside) else None
            if strict:
                candidates = key_of.by_guid.get(t.guid, set())
                keys[p] = beside_key if beside_key in candidates else None
                if not keys[p] and len(candidates) == 1: keys[p] = next(iter(candidates))
            else: keys[p] = beside_key or next(iter(key_of.found), None)
            if not keys[p]:
                broken(p, r, 'the container is encrypted and no key of the game opens the pak beside it'); continue
        taken.add(p)
        if len(bundles) + len(t.of_type(uepak.IO_SHADER_LIBRARY)) + len(t.of_type(uepak.IO_SHADER_CODE)) == len(t.ids):
            taken.update(t.ucas_paths())
        chunks.update({(os.path.dirname(p), t.ids[i]): (p, r, i, t.ranges[i][1]) for i in bundles})
    def add_jobs(tag, entries):
        for (p, r), members in entries.items():
            names = tuple(name for name, _ in members)
            job = (p, r, (tag, names, keys[p]) if keys.get(p) else (tag, names))
            jobs.append(job)
            if sizes is not None: sizes[id(job)] = sum(raw for _, raw in members)
    for tag, items in ((UE_LEGACY, view.values()), (UE_IO, chunks.values())):
        cur, size, step = collections.defaultdict(list), 0, sum(v[3] for v in items) / parts
        for p, r, name, raw in sorted(items, key=lambda x: (x[1], x[2])):
            cur[(p, r)].append((name, raw)); size += raw
            if size >= step:
                add_jobs(tag, cur); cur, size = collections.defaultdict(list), 0
        add_jobs(tag, cur)
    return jobs, taken

_PAKS = {}

def close_paks():
    for item in _PAKS.values():
        if isinstance(item, uepak.Pak): item.f.close()
        else:
            for f in item[0].files.values(): f.close()
    _PAKS.clear()

def ue_packages(items, out, shown=8, *, oodle_inline=False):
    """Cooked packages [(label, read() → (package offset, payload) pairs, kind)] of one job, each scanned on its own: one that does not read costs that package, not the rest of its job (a job is about 1/64 of a pak's bytes, up to
    thousands of files), and only the first few of a job get a line.
    → extra for scan_file's result (Lost)"""
    lost = Lost(shown)
    for label, read, kind in items:
        with lost.part(label):
            for offset, data in read(): ue_inline_shaders(data, label, out, kind, offset, oodle_inline=oodle_inline, lost=lost)
    return lost.extra()

def pak_path(mount, name):
    """A pak file's path under its mount point ('../../../' + 'Game/Content/…'), with '/' on every system: these paths are the map's source column and part of its
    order, and os.path.normpath gives '\\\\' on Windows, where the split then made another shader_map.tsv than the profile's (as posix_rel for RomFS paths)"""
    return posixpath.normpath(mount + name)

def pak_label(mounted):
    return re.sub(r"^(\.\./)+", "", mounted)

def ue_legacy_shaders(path, rel, names, out, key=None):
    """Files of an Unreal pak with inline shaders (ue_legacy_jobs), each decoded block by block (Zlib and LZ4 in uepak.py; others with the game's own decoder, DRAGON QUEST XI S: LZ5) and scanned
    for the shader records the engine keeps inline; key: the AES key of a pak whose index and entries are encrypted (ue_legacy_jobs) → ue_packages's extra"""
    pk = _PAKS.get(path)
    if pk is None:
        pk = _PAKS[path] = uepak.Pak(path, key)
        # Name order determines which source a repeated key keeps. A large zstd
        # NUP extent replays its prefix on each seek back. Use the reader's
        # temporary random-access file only if payloads are out of order.
        # Workers must not each expand the same file. Only the serial scanner owns the entire archive.
        pk.stage_on_rewind = split_config.LARGE_LOCK is None and isinstance(pk.f.raw, nup._Zstd) and pk.f.raw.stream is not None
    label = lambda name: pak_label(pak_path(pk.mount, name))
    progress = split_progress._archive_progress.advance if split_progress._archive_progress else None
    return ue_packages(((f'/{rel}#{label(name)}', lambda name=name: [(0, pk.read(name, decode=split_decoder.oodle, progress=progress))], ue_member_kind(pak_path(pk.mount, name)))
                        for name in names), out, oodle_inline=pk.version == 6)

def ue_io_shaders(path, rel, chunks, out, key=None):
    """Export bundles of an IoStore container (ue_legacy_jobs), decoded with the game's own decoder as far as its blocks need it, and scanned as a pak's cooked packages are; labelled by the package's
    path where the container has a directory index, so that shader_groups and the shader map read as for a pak; key: an encrypted container's AES key (ue_legacy_jobs) → ue_packages's extra"""
    t, names = _PAKS.get(path) or _PAKS.setdefault(path, (lambda k: (k, k.names()))(uepak.Toc(path, key)))
    def exports(i):
        if split_progress._archive_progress is None:
            yield from uepak.inline_exports(t, i, split_decoder.oodle)
            return
        covered = 0
        def report(end):
            nonlocal covered
            if end > covered:
                split_progress._archive_progress.advance(end - covered)
                covered = end
        yield from uepak.inline_exports(t, i, split_decoder.oodle, progress=report)
        report(t.ranges[i][1])   # skipped exports were inspected through their metadata
    read = exports if sys.platform == 'android' else (lambda i: [(0, t.read(i, split_decoder.oodle))])
    return ue_packages(((f'/{rel}#{names.get(i) or t.ids[i].hex()}', lambda i=i: read(i), 'export')
                        for i in t.ahead(chunks)), out)

ZLIB_PEEK = 1024   # more than a deflate block's code tables take, so a real record shows its first bytes in it
UE_RAY = {6: 'ray generation', 7: 'ray miss', 8: 'ray hit group', 9: 'ray callable'}

def ue_unknown(fr, s):
    """What a report needs to tell an unknown record's layout by: its frequency, size, first bytes and where its control sections are"""
    at = ' '.join(f'{m.start():#x}' for m in itertools.islice(re.finditer(re.escape(CTL_MAGIC), s), 4))
    return f' (frequency {fr}, {len(s):,} bytes from {s[:16].hex()}, control sections at {at or "no offset"})'

def ue_unknown_ray(where, fr, s):
    # The table alone names a ray tracing shader (Unreal's frequencies 6 to 9). The host runs none, so one in a layout of its own is no gap in the scan.
    if fr not in UE_RAY: return False
    print(f'[RED] {where}: unsupported {UE_RAY[fr]} shader of an unknown layout, left out{ue_unknown(fr, s)}', flush=True)
    return True

def ue_ray_module(where, fr, ctl, code):
    # Only for length-checked sage_record data. UE5 EShaderFrequency and NVN2 control
    # +0x56 are independent. Require both before leaving out an unsupported ray module
    # (stage byte 8 in gfxshaderrt/*.bnsh). Its code need not start with a graphics SPH.
    stage = ctl[0x56] if len(ctl) > 0x56 else None
    if stage != 8 and fr not in UE_RAY: return False
    if stage != 8 or fr not in UE_RAY: red(f'{where}: NVN2 stage byte {stage} disagrees with frequency {fr}')
    if not code: red(f'{where}: empty NVN2 ray module')
    print(f'[RED] {where}: unsupported NVN2 {UE_RAY[fr]} shader (frequency {fr}, stage byte {stage}), left out', flush=True)
    return True

def ue_inline_shaders(d, label, out, kind='other', offset=0, *, oodle_inline=False, lost=None):
    """Shaders kept inline in cooked Unreal packages (UE 4.18, DRAGON QUEST XI S: each material's shader map in its .uexp, 38 to 87 shaders in the ones looked at, and the engine's global shaders in
    Engine/GlobalShaderCache-GLSL_SWITCH.bin, 945): each shader's code is a byte array (i32 length, then the bytes) holding one zlib stream, which inflates to an LSLG record as in the shader code
    archives (uepak.lslg). Found by the zlib header and the length in front of it: a stream that inflates whole from exactly that many bytes and starts with LSLG (every such stream in the files
    looked at). A record stored without compression (LSLG right after its length) is taken too.
    Unreal Engine 4.27 (OCTOPATH TRAVELER II: no shader code archives, each material's shaders in its .uexp, the global ones in Engine/GlobalShaderCache-SF_GLSL_SWITCH.bin) keeps them as the
    entries of FShaderMapResourceCode: the code (i32 length, then an LZ4 block, the engine's shader compression since 4.26), the raw size (i32) and the frequency (u8). Found by the LZ4 block's
    first literals, which are the record's LSLG: the token (and its literal length bytes) right in front, the length before them, and a block that decodes to exactly the raw size after it.
    The engine combines vertex and pixel shaders per draw (separable_pairs).
    lost: a shader of a proven table that does not read costs itself (Lost), not the package: an engine's global cache is one package of thousands"""
    import zlib, lz4.block
    taken = {}
    def take(s, at):
        if uepak.lslg_ray(s) and s[4:6] in (b'S1', b'S2', b'S3'):
            print(f'[RED] {label}: unsupported NVN2 ray tracing shader at {offset + at:#x} (tag {s[4:6].decode()}), left out', flush=True)
            taken[at] = len(s)
            return
        rec = uepak.lslg(s)
        if not rec: red(f'{label}: the shader record at {offset + at:#x} is not an LSLG record of the known layout')
        tag, ctl, code = rec; st = UE_TAG.get(tag)
        if not st: red(f'{label}: the shader record at {offset + at:#x} has stage tag {tag}')
        why = check(label, st, ctl, code)
        if not why and nvn2_ctl(ctl) and nvn2_stage(ctl, code) != st: why = f'the control section or the code says {nvn2_stage(ctl, code)}'
        if why: red(f'{label}: shader at {offset + at:#x} ({st}): {why}')
        out.append((f'{label}#UE{offset + at:x}', st, ctl, code))
        taken[at] = len(s)
    for m in finditer(ZLIB_HEAD, d):
        i = m.start(); n = int.from_bytes(d[i - 4:i], 'little') if i >= 4 else 0
        if not 2 <= n <= len(d) - i: continue
        try:   # its first bytes first: in a map file of 300 MB most of these headers are chance, with a length of 100 MB, and the copies took over a minute on the phone
            if n > ZLIB_PEEK and (s := zlib.decompressobj().decompress(d[i:i + ZLIB_PEEK], 4)) != b'LSLG'[:len(s)]: continue
            z = zlib.decompressobj(); s = z.decompress(d[i:i + n])
        except zlib.error: continue
        if z.eof and not z.unused_data and s[:4] == b'LSLG': take(s, i)
    for m in finditer(b'LSLG', d):
        i = m.start(); n = int.from_bytes(d[i - 4:i], 'little') if i >= 4 else 0
        if 2 <= n <= len(d) - i and uepak.lslg(d[i:i + n]): take(d[i:i + n], i); continue
        for j in range(i - 1, max(i - 6, 4) - 1, -1):   # an LZ4 block whose first literals start here: token at j, then (literal length 15 and up) its length bytes
            t, ext = d[j] >> 4, d[j + 1:i]
            if (t < 15 and ext) or (t == 15 and not (ext and ext[-1] < 0xff and all(x == 0xff for x in ext[:-1]))): continue
            n = int.from_bytes(d[j - 4:j], 'little')
            if not 8 <= n <= len(d) - j - 5: continue
            raw = int.from_bytes(d[j + n:j + n + 4], 'little')
            if raw > uepak.LZ4_RATIO * n: continue
            try: s = lz4.block.decompress(d[j:j + n], uncompressed_size=raw)
            except Exception: continue
            if len(s) == raw and s[:4] == b'LSLG': take(s, j); break
    # The same tables of the shader map with the code in Oodle: Unreal Engine 5.4 for the Switch 2 (Yoshi and the Mysterious Book) with an NVN2 record that has no LSLG (uepak.sage_record), and
    # Unreal Engine 5.1 for the Switch (DRAGON BALL Sparking! ZERO: SP_GLSL_SWITCH, its global shader cache's 2,125 entries all LSLG records, taken as above).
    # Stored and locally compressed LSLG records were collected above. A table can
    # mix them with Oodle. Decode each Oodle row once, including the first.
    decoded, refused = {}, {}
    shader_file = kind in ('global', 'shader')
    unprobed = object()
    if sys.platform == 'android':
        decoder_available = split_decoder._PROBE_DECODER
    else:
        decoder_available = split_decoder._OODLE is not None or (os.environ.get('DM_OODLE_HOST') and os.environ.get('DM_OODLE_MODULES'))
    def record(row, *, probe=False):
        at, n, raw, _ = row
        code = d[at:at + n]
        if n == raw: return code
        oodle_header = bool(uepak.OODLE_BLOCK.match(code))
        required = not probe or (shader_file and oodle_header)
        # A 256 KiB Oodle fill block takes six bytes. Even the smaller 16 KiB
        # quanta need five bytes for a standalone compressed stream.
        if n < 5 or raw * 6 > n * 0x40000:
            if required: red(f'{label}: implausible shader size at {offset + at:#x} ({n} stored bytes, {raw} expected)')
            return None
        if not oodle_header:
            if ZLIB_HEAD.match(code):
                try:
                    data = zlib_block(code, raw)
                    if len(data) == raw: return data
                except zlib.error: pass
            data = uepak.lz4_shader(code, raw, nvn2=True)
            if data is not None: return data
        # Two equal counts around 20 bytes with no pattern turn up in other data, also in the engine's global cache. The game's decoder aborts on such a row
        # (256 -> 259 and 256 -> 511 bytes in its reports), so it gets only what its headers show to be a stream. A later record can still establish the table.
        if not uepak.oodle_stream(code, raw):
            if required: red(f'{label}: shader at {offset + at:#x} is no whole stream of a known compression ({n} stored bytes, {raw} expected)')
            return unprobed
        if split_config.IN_WORKER: raise ForParent
        if sys.platform == 'android' and not (decoder_available or split_decoder._OOZ is not None or split_decoder._NATIVE):
            red(f'{label}: possible compressed shader table at {offset + at:#x}, no recognized streaming decoder in main')
        try: data = split_decoder.oodle_supposed(code, raw)
        except DecoderServiceError as e:
            first, nl, rest = str(e).partition('\n')
            raise DecoderServiceError(f'{first} ({label}, shader row at {offset + at:#x}){nl}{rest}') from e
        if data is None and required:
            red(f'{label}: decoder refused shader at {offset + at:#x} ({n} stored bytes, {raw} expected)')
        return data

    def proved(rows):
        # Neither kind of record is this small (record's own limit), so such rows prove nothing.
        if not shader_file and all(raw < 8 + 0x100 + NVN2_KEY_CTL for _, _, raw, _ in rows): return False
        unreadable = failed = None; rays = {}
        for row in rows:
            at, n, raw, _ = row
            if taken.get(at) == raw: break
            try:
                s = record(row, probe=True)
                if s is unprobed: continue   # a later record can still establish this table
                if s is not None and (uepak.lslg(s) or uepak.sage_record(s)):
                    decoded[at] = s
                    break
                if s is not None and row[3] in UE_RAY: rays[at] = s; continue   # its layout does not matter (ue_unknown_ray), and proves nothing
                if shader_file and s is not None and n < raw and (uepak.OODLE_BLOCK.match(d, at) or ZLIB_HEAD.match(d, at)):
                    red(f'{label}: decoded shader at {offset + at:#x} is not a known record{ue_unknown(row[3], s)}')
            except DecoderServiceError: raise
            except SystemExit as e:
                if not lost: raise
                refused[at] = e; failed = failed or e; continue
            if unreadable is None: unreadable = row
        else:
            if failed: raise failed
            return False
        # A later shader proves that the earlier unreadable row also belongs to this table.
        if unreadable:
            at, n, raw, _ = unreadable
            refused[at] = SystemExit(f'[RED] {label}: unreadable shader row at {offset + at:#x} ({n} stored bytes, {raw} expected)')
            if not lost: raise refused[at]
        decoded.update(rays)
        return True
    start = 0
    if kind == 'package' and d[:4] == UE3_TAG and len(d) >= 28:
        legacy = struct.unpack_from('<i', d, 4)[0]
        if legacy in (-6, -7, -8):
            versions_at = 24 if legacy == -8 else 20
            count = struct.unpack_from('<i', d, versions_at)[0]
            at = versions_at + 4 + 20 * count
            if count >= 0 and at + 4 <= len(d):
                header = struct.unpack_from('<i', d, at)[0]
                if at + 4 <= header <= len(d): start = header
    declared = start > 0 or kind in ('global', 'export', 'shader')
    map_rows = uepak.shader_map_entries(d, proved, start, declared=kind if declared else None)
    part = lost.part if lost else contextlib.nullcontext
    for at, n, raw, f in map_rows:
        if taken.get(at) == raw: continue
        where = f'{label}: shader at {offset + at:#x}'
        with part(label):
            if at in refused: raise refused[at]
            s = decoded.pop(at, None)
            if s is None: s = record((at, n, raw, f))
            if s is None or s is unprobed: red(f'{label}: unreadable shader row at {offset + at:#x} ({n} stored bytes, {raw} expected)')
            if s[:4] == b'LSLG':
                take(s, at)
                continue
            rec = uepak.sage_record(s)
            if not rec:
                if ue_unknown_ray(where, f, s): continue
                red(f'{where} is not a record of the known layout{ue_unknown(f, s)}')
            _, ctl, code = rec
            if ue_ray_module(where, f, ctl, code): continue
            st = nvn2_stage(ctl, code)
            why = check(label, st, ctl, code) if st else 'no stage'
            if why: red(f'{where} ({st}): {why}')
            out.append((f'{label}#UE{offset + at:x}', st, bytes(ctl), bytes(code)))

    if oodle_inline:
        # UE 4.20 writes the raw and stored lengths before standalone Oodle shader streams.
        map_offsets = {at for at, _, _, _ in map_rows}
        for match in uepak.OODLE_BLOCK.finditer(d):
            at = match.start()
            if at < 12 or at in map_offsets or at in taken or at + 6 > len(d): continue
            raw, stored = struct.unpack_from('<QI', d, at - 12)
            if not (16 <= stored < raw <= 1 << 24 and raw >= 0x890 and at + stored <= len(d)): continue
            size = int.from_bytes(d[at + 2:at + 5], 'big') & 0x3ffff
            if not (5 <= stored - size <= 9 if raw <= 0x40000 else 0 < size < stored): continue
            shader = split_decoder.oodle_supposed(bytes(d[at:at + stored]), raw)
            if shader is not None and uepak.lslg(shader):
                try: take(shader, at)
                except SystemExit: continue   # a speculative decode can resemble a shader with invalid control data

UE_TAG ={'SV': 'vs', 'SH': 'hs', 'SD': 'ds', 'SG': 'gs', 'SP': 'ps', 'SC': 'cs'}

def ue_shaders(d, label, decode=None):
    return list(ue_records(d, label, decode))

def ue_records(d, label, decode=None, *, src=None):
    for _, rec in ue_entries(label, ue_archive_rows(d, label, decode, src=src)):
        yield rec

def ue_archive_rows(d, label, decode=None, *, src=None, lost=None):
    """An Unreal Engine shader code archive with every shader decoded (Octopath Traveler 0: the two .ushaderbytecode files of its pak, whose shaders are Oodle-compressed; the NSP script decodes them
    on the Mac with the game's own Oodle, uepak.py): each shader is an LSLG record holding one stage's code area and control section (uepak.lslg); the stage is the record's tag (SV vertex,
    SP pixel, SC compute), checked against the archive entry's frequency. The engine combines vertex and pixel shaders per draw, so they are paired as single-stage programs (separable_pairs).
    Unreal Engine 5.6 for the Switch 2 (Orbitals: SF_GLSL_SWITCH2 / SP_GLSL_SWITCH2) keeps NVN2 records with no LSLG in the archives, as 5.4's cooked packages do (uepak.sage_record): the stage is
    then the record's own (nvn2_stage), checked against the frequency in Unreal Engine 5's numbering, where 1 and 2 are mesh and amplification (task) instead of hull and domain"""
    tables, code = uepak.archive_layout(d, label)
    part = lost.part if lost else contextlib.nullcontext
    for i, at in enumerate(tables[3]):
        s = None
        with part(f'{label}: shader {i}'):
            off, size, raw, fr = uepak.shader_entry(d, at, label, i)
            start = code + off
            if src is not None and size:
                # Only the tables use the mapping. Read payload pages through the file, one row at a time.
                if start + size > len(d): red(f'{label}: shader {i} ends early')
                src.seek(start)
                stored = src.read(size)
            else:
                stored = d[start:start + size]
            if len(stored) != size: red(f'{label}: shader {i} ends early')
            if size != raw:
                if not decode: red(f'{label}: shader {i} is still compressed (an archive the NSP script has not decoded)')
                stored = uepak.lz4_shader(stored, raw, nvn2=True) or decode(stored, raw)
            s = stored
        if s is not None: yield i, fr, s

def ue_entries(label, rows, lost=None):
    """Keep original shader indices for precedence across interleaved IoStore groups. lost: a record that does not read costs itself (Lost)"""
    part = lost.part if lost else contextlib.nullcontext
    for i, fr, s in rows:
        rec = None
        with part(f'{label}: shader {i}'): rec = ue_record(label, i, fr, s)
        if rec is not None: yield i, rec

def ue_record(label, i, fr, s):
    rec = uepak.lslg(s)
    if not rec or nvn2_ctl(rec[1]):   # an NVN2 record, with an LSLG header or without one: its control section and the frequency name its stage, a ray module's (ue_ray_module) too
        sage = uepak.sage_record(s)
        if not sage:
            if ue_unknown_ray(f'{label}: shader {i}', fr, s): return None
            red(f'{label}: shader {i} is neither an LSLG record nor an NVN2 one{ue_unknown(fr, s)}')
        _, ctl, code = sage
        # Some archives number pixel and compute 5 and 7. Resolve just these two
        # overlaps by the NVN2 control. A pixel shader must also have a pixel SPH.
        if code and len(ctl) > 0x56:
            if fr == 5 and ctl[0x56] == 1: fr = 3
            elif fr == 7 and ctl[0x56] == 5: fr = 5
        if ue_ray_module(f'{label}: shader {i}', fr, ctl, code): return None
        st = nvn2_stage(ctl, code)
        if st not in {0: ('vs',), 1: ('ms',), 2: ('ts',), 3: ('ps',), 4: ('gs',), 5: ('cs',)}.get(fr, ()): red(f'{label}: shader {i} is a {st} shader but has frequency {fr}')
        why = check(label, st, ctl, code)
        if why: red(f'{label}: shader {i} ({st}): {why}')
        return f'{label}#UE{i}', st, bytes(ctl), bytes(code)
    tag, ctl, code = rec; st = UE_TAG.get(tag)
    if not st or uepak.FREQ.get(fr) != st: red(f'{label}: shader {i} has tag {tag} but frequency {fr}')
    why = check(label, st, ctl, code)
    if why: red(f'{label}: shader {i} ({st}): {why}')
    return f'{label}#UE{i}', st, ctl, code


def ue3_file(path, rel, found):   # an Unreal Engine 3 global shader cache or package (ue3_body, ue3_shaders)
    d = whole(path)
    found += ue3_shaders(ue3_body(d, '/' + rel, split_decoder.oodle) if d[:4] == UE3_TAG else d, '/' + rel)
