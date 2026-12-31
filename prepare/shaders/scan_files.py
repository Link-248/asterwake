"""File dispatch, streaming probes and whole-file fallback."""
import raw_pieces, scan_windows, split_config, struct, uepak, unmarked
from archive_fields import red, unreadable_why
from bundle_members import BND2, MTARC, SCNE
from decomp import LZ4_FRAME_MAGIC, ZSTD_MAGIC, gust_gz, ungzip, unsized, unzs, xnb_decompress, yaz0
from game_archives import IGA, PKZL, VFS3, VZIP, ZIP
from game_freak import GFPAK, ONEPACK
from kpka import KPKA
from kt_archive import IDRK, PDRK, SPKG
from mvgl import MVGL
from nlg import NLG_DICT
from retro_pak import RFRM
from romfs import mapped_part, open, os
from scan_errors import Lost
from scan_windows import holds, map_file
from shader_apf import apf
from shader_archives import (CPK, CRA, DRP, SMASH_ARC, TTDAT, bea_shaders, cpk_shaders, cra_shaders, drp_shaders, gfpak_shaders,
                             mvgl_shaders, pkz_shaders, smash_arc_shaders, trinity_shaders, ttdat_shaders)
from shader_blte import blte
from shader_bpak import bpak
from shader_blob import may_hold_shaders, scan_blob
from shader_cache_blocks import cache_blocks
from shader_capcom import kpka_shaders, mtarc_file
from shader_containers import chunked, read_container
from shader_cpck import cpck
from shader_datnx import DATNX, datnx, datnx_range
from shader_dbx import dbx
from shader_generic import GEN_STREAMS, gen_add, gen_more, generic_file
from shader_glslc import glslc_shaders
from shader_godot import godot
from shader_haxe import MARK as HAXE_MARK
from shader_kpk import contents as kpk
from shader_lnk import lnk
import shader_local_zip
from shader_lspk import lspk
from shader_members import indexed_stream
from shader_monolith import arh_shaders
from shader_nintendo import shn_shaders
from shader_mt import MT, mt_file, ordered
from shader_mvgl import NARROW, narrow
from shader_nxsd import nxsd
from shader_objects import phyre_shaders
from shader_octane import OCTANE
from shader_parc import parc
from shader_phyre import clusters
from shader_pools import prefixed_frames, shader_pools
from shader_program import CS_MAGIC, GFX_MAGIC, Shaders, uniq_keys, var_pairs
from shader_rdhs import rdhs
from shader_resources import (FB_CAS, PDAT, bdt_shaders, bnd2_file, frostbite_shaders, heaps_file, idrk_shaders, iga_shaders,
                              kt_file, linkdata_shaders, nlg_shaders, pdat_shaders, snowdrop_file, vbf_shaders, vfs3_shaders)
from shader_retro import retro_file
from shader_rpkg import rpkg
from shader_sharc import sharc
from shader_tgp import tgp
from shader_tiger import TAFS, tiger
from shader_unity import unity_shaders
from shader_unreal import UE_IO, UE_LEGACY, _PAKS, close_paks, ue3_file, ue_io_shaders, ue_legacy_shaders
from shader_zip import local_range, zip_shaders
from split_decoder import DecoderServiceError, ForParent, restart_decoder
from ue3 import ue3_package


# Independent files. A reader adds stages to found and may return a loss report.
# NotImplemented lets a tentative match (Heaps) continue as an ordinary file.
INDEXED_STREAMS = {
    b'BLTE': blte,
    b'BPAK': bpak,
    b'CPCK': cpck,
    b'FPUV': apf,
    b'KPKl': indexed_stream(kpk), b'bKPK': indexed_stream(kpk),
    b'b000': lnk,
    b'2KPR': rpkg,
    b'RAHS': sharc,
    b'PARC': parc,
}

INDEXED_SUFFIXES = {
    '.nx': cache_blocks,
    '.pak': lspk,
}

ARCHIVES = {
    VFS3: vfs3_shaders,
    DRP: drp_shaders,
    BND2: bnd2_file,
    IGA: iga_shaders,
    b'PAK': heaps_file,
    SPKG: kt_file,
    b'BMSG': ue3_file,
    RFRM: retro_file,
    b'BERG': snowdrop_file,
    MTARC: mtarc_file,
    SCNE: bea_shaders,
    GFPAK: gfpak_shaders,
    b'SRYK': vbf_shaders,
}


def scan_file(args, decoded=None):
    if not split_config.GENERIC: return _scan_file(args, decoded)
    with unmarked.for_file(args[0]) as budget:
        fresh = budget.path is not None
        rel, uniq, pairs, extra = _scan_file(args, decoded)
        if budget.parts and not uniq:
            found = gen_add(Shaders(), budget.parts)
            uniq, pairs = found.uniq, var_pairs(found)
        budget.parts = None
        if (budget.short or budget.issue) and not (isinstance(extra, tuple) and extra[0] == 'unreadable'):
            # A whole loose file with no hits at its own limit gets the same warning on resume.
            # Always retry a shared limit, a partial read, or a file whose earlier jobs spent part of its allowance.
            limited = (split_config.PREPARE_SCAN and fresh and len(args) == 2 and not uniq and not pairs and extra == {}
                       and not budget.issue and budget.file_limit == '/' + rel)
            extra = ('file-limit' if limited else 'unreadable', budget.short or budget.issue)
        return rel, uniq, pairs, extra

def _scan_file(args, decoded=None):
    """→ (relative path, {key: …}, pairs, extra); extra = this file's Unity type trees, 'defer' (no type tree, scanned again in the second pass),
    ('unreadable', why), ('generic', why), or ('zip_pairs', disputed variations with signatures).
    A file no reader can read (a format revision the reader does not know: its red line, or the exception it raised) is left out, and the split goes on: one such
    archive used to end the whole split with nothing written (PR #282: one of Mario Strikers: Battle League's 879 Next Level Games archives). main reports them"""
    try:
        if decoded is not None:
            return split_config.PREPARE_SCAN.buffer(decoded, *args, ZSTD_MAGIC, Shaders(), {})
        return scan_file_in(args)
    except MemoryError: raise   # out of memory is no file format: left out as unreadable, the scan went on short of its shaders
    except (Exception, SystemExit) as e:   # red() is a SystemExit
        why = unreadable_why(e, args[1])
        decoder_error = isinstance(e, DecoderServiceError)
        if decoder_error: restart_decoder(e)
    # Leave the handler first. Its traceback can hold the first reader's mapping and decoded data throughout the second scan.
    if split_config.GENERIC and len(args) == 2 and not decoder_error:
        try: progs, short = generic_file(*args)
        except (Exception, SystemExit) as g:
            if isinstance(g, DecoderServiceError): restart_decoder(g)
            progs, short = [], unreadable_why(g, args[1])
        if not short:
            print(f'[RED] {why} (read by the generic program finder instead: {len(progs)} program stage(s))', flush=True)
            found = gen_add(Shaders(), progs)
            return args[1], uniq_keys(found), var_pairs(found), ('generic', why)
        why += f'; the generic program finder did not finish it either: {short}'
        if progs:   # what it found stays: one bad part costs itself, not a whole pack of materials
            print(f'[RED] {why} ({len(progs)} program stage(s) found, the rest left out)', flush=True)
            found = gen_add(Shaders(), progs)
            return args[1], uniq_keys(found), var_pairs(found), ('unreadable', why)
    print(f'[RED] {why} (its shaders are left out)', flush=True)
    return args[1], {}, set(), ('unreadable', why)

def scan_file_in(args):
    path, rel = args[:2]
    # The jobs of each pak are contiguous. Release its file (including a possible
    # expanded NUP extent) before the next archive or the ordinary file scan.
    if _PAKS and (path not in _PAKS or len(args) == 2):
        close_paks()
    if len(args) > 2 and args[2][0] == 'unreadable': return rel, {}, set(), args[2]
    stem, ext = os.path.splitext(path)
    if ext in ('.data', '.patch', '.debug', '.nxpc') and os.path.exists(stem + '.dict'): return rel, {}, set(), {}   # read through its Next Level Games index (nlg_shaders)
    with open(path, 'rb', buffering=16) as stream:
        return scan_open(args, ext, stream)

def scan_open(args, ext, stream):
    path, rel = args[:2]
    # Before any reader: a pack of materials is mapped and small in memory, but what is found in it is not (Metroid Prime 4's DuplicateData.pak gives 1.3 GB, which a worker
    # hands over in copies; four such packs at once filled the phone's preparation, 4.7 GB)
    if split_config.IN_WORKER and len(args) == 2 and os.path.getsize(path) >= min(split_config.LARGE_FILE, split_config.WORKER_LARGEST): raise ForParent
    head = stream.read(16)
    if len(args) > 2: stream.close()   # archive ranges have their own readers
    found = Shaders(); trees = {}
    if head and ext.lower() == '.ucas' and len(args) == 2:
        return scan_partition(path, rel, head, found, trees)
    if len(args) == 2 and split_config.GENERIC and ext.lower() == '.datnx':
        extra = datnx(stream, os.path.getsize(path), '/' + rel, found)
        if extra is not NotImplemented: return rel, uniq_keys(found), var_pairs(found), extra or trees
    if len(args) > 2 and args[2][0] == b'ARH':   # ARH1 and ARH2 share archive jobs
        arh_shaders(path, rel, args[2][1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and args[2][0] == MT:
        extra = clusters(ordered(*args[2][1:]), '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), extra or trees
    if len(args) == 2 and split_config.GENERIC and ext == '.mt' and head[:4] != b'RYHP':
        extra = mt_file(stream, head, os.path.getsize(path), '/' + rel, found)
        if extra is not NotImplemented: return rel, uniq_keys(found), var_pairs(found), extra or trees
    if len(args) > 2 and args[2][0] == TAFS:
        extra = tiger(path, rel, args[2], found)
        return rel, uniq_keys(found), var_pairs(found), extra or trees
    if len(args) > 2 and args[2][0] == TTDAT:   # files of a TT Games DAT archive (ttdat_jobs), told by the job's tag: the archive's first bytes are its index's place, not a magic
        ttdat_shaders(path, rel, args[2][1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and head[:4] == MVGL and args[2][0] == MVGL:   # 'shad' entries of a 64-bit MVGL archive (mvgl_jobs)
        mvgl_shaders(path, rel, args[2][1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == NLG_DICT:
        nlg_shaders(path, '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:8] in (IDRK, PDRK):
        idrk_shaders(path, '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2: return scan_range(path, rel, head, args[2], found, trees)
    return scan_independent(stream, path, rel, head, found, trees, ext)


def scan_range(path, rel, head, job, found, trees):
    if job[0] == shader_local_zip.LOCAL:
        extra = local_range(path, rel, job, found)
        return rel, uniq_keys(found), var_pairs(found), extra or trees
    if job[0] == DATNX:
        extra = datnx_range(path, rel, job[1], found)
        return rel, uniq_keys(found), var_pairs(found), extra or trees
    if head[:4] == MVGL and job[0] == NARROW:
        extra = narrow(path, rel, job[1], found)
        return rel, uniq_keys(found), var_pairs(found), extra or trees
    if head[:8] == ONEPACK:   # a range of Trinity packs (trpfs_jobs)
        lost = trinity_shaders(path, rel, job, found)
        return rel, uniq_keys(found), var_pairs(found), lost or trees
    if head[:4] == PDAT:   # a byte range of a phx archive (pdat_jobs)
        pdat_shaders(path, rel, job[1], job[2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] in (ZIP, VZIP, OCTANE) and job[0] == ZIP:   # members of a zip archive (zip_jobs)
        lost = Lost(); disputed = zip_shaders(path, rel, job[1], found, lost, indexed=head[:4] == OCTANE)
        return rel, uniq_keys(found), var_pairs(found), lost.extra() or (('zip_pairs', disputed) if disputed else trees)
    if job[0] == UE_LEGACY:   # files of a legacy Unreal pak (ue_legacy_jobs)
        lost = ue_legacy_shaders(path, rel, job[1], found, *job[2:])
        return rel, uniq_keys(found), var_pairs(found), lost or trees
    if job[0] == UE_IO:   # export bundles of an IoStore container beside such a pak (ue_legacy_jobs)
        lost = ue_io_shaders(path, rel, job[1], found, *job[2:])
        return rel, uniq_keys(found), var_pairs(found), lost or trees
    if job[0] == FB_CAS:   # CompiledBytecode resources of a Frostbite cas file (frostbite_jobs)
        frostbite_shaders(path, rel, job[1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == PKZL:   # entries of a PlatinumGames PKZ (pkz_jobs)
        pkz_shaders(path, rel, job, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == CRA:   # files of Camelot's archive (cra_jobs)
        cra_shaders(path, rel, job, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == CPK:   # entries of a CRI CPK (cpk_jobs)
        pairs, lost = cpk_shaders(path, rel, job, found)
        return rel, uniq_keys(found), var_pairs(found) | {(*x, 'prog') if len(x) == 2 else x for x in pairs}, lost or trees
    if head[:4] == KPKA:   # entries of an RE Engine PAK (kpka_jobs)
        lost = kpka_shaders(path, rel, job, found)
        return rel, uniq_keys(found), var_pairs(found), lost or trees
    if head[:8] == SMASH_ARC:   # files of Super Smash Bros. Ultimate's data.arc (smash_arc_jobs)
        smash_arc_shaders(path, rel, job, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == b'BDF3':   # entries of a FromSoftware dvdbnd archive (bdt_jobs)
        bdt_shaders(path, rel, job, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    linkdata_shaders(path, rel, job, found)  # a range of LINKDATA entries (linkdata_jobs)
    return rel, uniq_keys(found), var_pairs(found), trees


def scan_independent(stream, path, rel, head, found, trees, ext):
    indexed = lost = None
    if split_config.GENERIC:
        indexed = INDEXED_STREAMS.get(head[:4]) or INDEXED_SUFFIXES.get(ext.lower())
    if indexed:
        before = len(found)
        extra = indexed(stream, os.path.getsize(path), '/' + rel, found)
        if extra is not NotImplemented:
            if not extra or len(found) > before: return rel, uniq_keys(found), var_pairs(found), extra or trees
            lost = extra   # refused before adding a stage: the readers below still search the file
            stream.seek(16)
    for magic, reader in ARCHIVES.items():
        if head.startswith(magic): break
    else:
        reader = None
        if head[:4] == b'\0\0\1\0' and path.endswith('.gz'): reader = kt_file
        elif ue3_package(head): reader = ue3_file
    if reader:
        extra = reader(path, rel, found)
        if extra is not NotImplemented: return rel, uniq_keys(found), var_pairs(found), extra or lost or trees
    # a file read whole: one of LARGE_FILE bytes or more is read by one worker at a time (LARGE_LOCK). Orbitals Deluxe Edition has a 6.4 GB IoStore container and
    # 0.1 to 0.9 GB videos; with every worker holding one, its full scan ran a 32 GB PC out of memory. Their shader markers occur in them by chance, so they are read
    large = head[:4] != ZSTD_MAGIC and split_config.LARGE_LOCK is not None and os.path.getsize(path) >= split_config.LARGE_FILE
    if lost: unmarked.current().issue = lost[1]
    if large: split_config.LARGE_LOCK.acquire()
    try:
        *result, extra = scan_whole(path, rel, head, found, trees, stream)
        return *result, lost or extra
    finally:
        if large: split_config.LARGE_LOCK.release()

def whole_texture(d, size):
    return d[:8] == b'BNTX\0\0\0\0' and int.from_bytes(d[0x1c:0x20], 'little') == size

def stream_empty(stream, head, path):
    """After a failed mapping, apply scan_buffer's two empty results without an allocation the size of the file.
    Leave every earlier format probe to its reader, including Unity bundles behind a prefix or mask."""
    import unityfs
    if split_config.COMMON is not None or len(head) != 16 or head.startswith((b'SHN!', b'\x1f\x8b\x08', b'HCPS', b'xbc1', b'DRSM', b'cmp\0zlib', b'RYHP', b'Yaz0', b'XNB', unityfs.UNITYFS)):
        return False
    if head[4:5] == b'\x78' and path.endswith('.gz') or head[4:8] in (ZSTD_MAGIC, LZ4_FRAME_MAGIC) or head[8:12] == GFX_MAGIC: return False
    size = os.path.getsize(path)
    prefix = head + stream.read(48)
    if unityfs.is_serialized(prefix, size): return False
    texture = whole_texture(prefix, size)
    # A SARC's Yaz0 marker can be far from its header. The generic finder also looks inside unmarked streams.
    if not texture and head[:4] == b'SARC': return False
    # gen_loose also probes indexed data, gen_unmarked raw deflate at offsets named in the first 64 bytes.
    # Defer any possible probe to the original scan, with its file and search budgets intact.
    if split_config.GENERIC and not texture:
        if len(prefix) < min(size, 64) or head[:4] in (b'HBH1', b'FZLC', b'TGP0') or next(unmarked.offsets(prefix, size), None) is not None: return False
        prefix += stream.read(unmarked.BACK - len(prefix))
        if raw_pieces.possible(prefix, size, stream): return False
    # Read to EOF even for a texture so a short read or damaged frame still fails the scan.
    local = split_config.GENERIC and (head[:4] == shader_local_zip.SIGNATURE or path.endswith('/main') or shader_local_zip.store(path))
    overlap = shader_local_zip.OVERLAP if local else 15
    n, piece = len(prefix), prefix
    while True:
        if not texture:
            if may_hold_shaders(piece): return False
            if local and shader_local_zip.ENTRY.search(piece): return False
            if split_config.GENERIC and path.endswith('/main') and (HAXE_MARK in piece or b'KPKl' in piece or b'bKPK' in piece): return False
            if split_config.GENERIC and (GFX_MAGIC in piece or CS_MAGIC in piece or any(r.search(piece) for r in GEN_STREAMS)): return False
        chunk = stream.read(min(scan_windows.SCAN_WINDOW, 1 << 20))
        if not chunk: return n == size
        n += len(chunk)
        piece = piece[-overlap:] + chunk if not texture else b''   # retain every possible split marker

def scan_whole(path, rel, head, found, trees, stream):   # scan_file_in for a file no archive reader took: mapped when large, else read whole, decoded by its first bytes, then scanned
    if head and head[:4] != ZSTD_MAGIC and (path.lower().endswith('.pak') or os.path.getsize(path) >= min(split_config.LARGE_FILE, split_config.WORKER_FILE)):
        try: d = map_file(path)
        except OSError as e:
            if stream_empty(stream, head, path): return rel, {}, set(), {}
            print(f'/{rel}: read whole, not mapped ({e})', flush=True)   # a split file has no single fd to map, and an expanded .nup member needs disk space
        else:
            stream.close()
            return scan_buffer(d, path, rel, head, found, trees)
    # Drop header read-ahead before rewinding. A seek within the buffer would join
    # the buffered prefix and the rest of the file, briefly holding a second copy.
    stream.seek(0, 2)
    stream.seek(0)
    d = stream.read()
    stream.close()
    if head[:4] == ZSTD_MAGIC: d = unzs(path, d)
    if split_config.PREPARE_SCAN is not None: return split_config.PREPARE_SCAN.buffer(d, path, rel, head, found, trees)
    return scan_buffer(d, path, rel, head, found, trees)

def scan_partition(path, rel, head, found, trees):
    """An IoStore partition, which may start with a block from any member. Only the blocks its container index calls stored can show a shader: the compressed ones, nearly all of
    a file of 20 GB and more, went through every search, and the file cache they filled had Android end the preparation (reports of FINAL FANTASY VII REBIRTH and Stellar Blade)"""
    d = map_file(path, split_limit=split_config.SPLIT_STAGE)
    ranges = uepak.stored_ranges(path)
    if ranges is None: return scan_buffer(d, path, rel, head, found, trees)
    for a, b in ranges:
        b = min(b, len(d))
        if b - a < 0x100: continue   # no program and its control section fit
        part = d[a:b] if b - a < split_config.WORKER_FILE else mapped_part(d, a, b)
        scan_buffer(part, path, f'{rel}#STORED@{a:#x}', part[:16], found, trees)
    return rel, uniq_keys(found), var_pairs(found), trees

INDEXED = {
    b'GDPC': godot,
    b'SHAD': dbx,
    b'NXSD': nxsd,
}

CONTAINERS = (
    rdhs,
    tgp,
    shader_pools,
    chunked,
)

def scan_buffer(d, path, rel, head, found, trees):
    if d[:4] == b'SHN!':
        found += shn_shaders(d, '/' + rel)
        return rel, uniq_keys(found), var_pairs(found), trees
    if d[:3] == b'\x1f\x8b\x08':   # standard gzip: Skyward Sword HD's Shaders.arc.gz wraps paired GLSLC outputs
        d = ungzip(d, '/' + rel); head = d[:16]   # later format probes inspect decoded bytes, not the gzip timestamp
    if head[4:5] == b'\x78' and path.endswith('.gz') and (z := gust_gz(d)) is not None: d = z   # Gust's chunked zlib (gust_gz)
    # Monolith also ships these containers loose, without an ARH/ARD archive
    # (Xenoblade DE). The generic prefilter below otherwise drops even HCPS.
    # DRSM model streams contain several embedded XBC1 resources.
    if d[:4] in (b'HCPS', b'xbc1', b'DRSM') or d[:8] == b'cmp\0zlib':
        scan_blob(d, '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if split_config.GENERIC and d[:4] == b'RYHP' and d[12:16] == b' NVN':
        extra = clusters((d,), '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), extra or trees
    if d[:4] == b'RYHP' or d[8:12] == GFX_MAGIC:
        found += phyre_shaders(d, '/' + rel)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] != ZSTD_MAGIC and head[4:8] in (ZSTD_MAGIC, LZ4_FRAME_MAGIC) and not (split_config.GENERIC and prefixed_frames(d)):
        d = unsized(d, '/' + rel)   # HAL's .cmp containers (Kirby and the Forgotten Land: 7,201 of them, 5,121 zstd frames with 19,364 BNSH inside and 2,080 LZ4 frames). Read raw, the split found 121 shaders and the game asked for 900 it did not have ("[RED] shader ... is not in the shader map")
    if d[:4] == b'Yaz0': d = yaz0(d, '/' + rel, fail=red)
    if d[:3] == b'XNB' and d[4] == 5 and d[5] & 0xC0 and len(d) > 14:   # a compressed XNB (Stardew Valley: 3,535 LZ4 files, 8 LZX): only effects (EffectReader) carry MGFX shaders, and for LZX the reader names sit in the first block, so it decides whether the rest is worth decoding
        if d[5] & 0x80:
            head_d = xnb_decompress(d, first_block=True)
            if b'EffectReader' not in head_d: return rel, {}, set(), {}
            d = head_d if len(head_d) >= struct.unpack_from('<I', d, 10)[0] else xnb_decompress(d)
        else:
            d = xnb_decompress(d)
    import unityfs
    if split_config.COMMON is not None and (bundle := unityfs.bundle_payload(d)) is not None: d = bundle   # (one behind a short prefix or an XOR mask too)
    if d[:8] == unityfs.UNITYFS or (d[8:11] == b'\0\0\0' and unityfs.is_serialized(d)):
        try: pairs = unity_shaders(d, '/' + rel, found, trees if not split_config.TREES else dict(split_config.TREES))
        except unityfs.NoTree: return rel, {}, set(), 'defer'
        return rel, uniq_keys(found), var_pairs(found) | {(*x, 'prog') if len(x) == 2 else x for x in pairs}, trees
    elif whole_texture(d, len(d)):   # one whole texture file: 19 of Ocarina of Time's 25 GB, 70 % of the search's time
        return rel, {}, set(), {}
    lost = None
    if split_config.GENERIC:
        reader = INDEXED.get(d[:4])
        lost, done = read_container(d, '/' + rel, found, (reader, *CONTAINERS) if reader else CONTAINERS)
        if done: return rel, uniq_keys(found), var_pairs(found), lost or trees
        if lost: unmarked.current().issue = lost[1]
    if not may_hold_shaders(d):
        if not split_config.GENERIC: return rel, {}, set(), {}
        gen_more(found, d, '/' + rel)   # no marker in its bytes: its streams may hold programs
    else:
        scan_blob(d, '/' + rel, found)
        # whole GLSLC outputs in a file no other reader takes (FINAL FANTASY TACTICS - The Ivalice Chronicles: its engine's technique files, resources_nx/…/shader/*.tec, 261 outputs beside
        # main's 49). Metroid Dread's MSHD files hold GLSLC outputs too, which mshd_shaders already reads; no other profile's loose files hold any
        if not found and d[:4] != b'MSHD' and holds(d, b'\x91\x68\x86\x19'): found += glslc_shaders(d, '/' + rel, need=False)
        if split_config.GENERIC: gen_more(found, d, '/' + rel)   # the control sections and streams its readers left
    return rel, uniq_keys(found), var_pairs(found), lost or trees
