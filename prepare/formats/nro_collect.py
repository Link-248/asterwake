#!/usr/bin/env python3
"""Collect the NRO modules a game registers (nn::ro): every SHA-256 its NRR files list (RomFS .nrr/*.nrr), found as loose files or inside the RomFS's archives.
Usage: nro_collect.py <RomFS> <out dir> [<nrr name>] [--exefs <ExeFS>] [--missing-ok]
Writes <out dir>/<name>.nro for each registered NRO found and <out dir>/nro.tsv (name, SHA-256, size, NRR, where it was found); exits 1 when a registered hash is not found.
--missing-ok: such a hash goes to <out dir>/missing.tsv (SHA-256, NRR) and the exit code is 0. A game may register a module it does not ship (Nintendo 64 Classics 4.2.0:
l-classics-app.nrr) or decode one while it runs; the console starts it all the same, and the host answers a load of it with an error and a log line.
An online SDK (ONLINE_SDKS: Epic Online Services, by its export EOS_Platform_Create) is listed with the name 'refused' and not written: the host refuses to load it.
<nrr name> picks one NRR (default: every NRR; Super Smash Bros. Ultimate 13.0.5 ships 14, one per release, cross2_130004.nrr the newest, with the 98 current hashes).
The game passes nn::ro::LoadModule the NRO's bytes; the host finds the rewritten copy by that SHA-256 (hle_ro.c), so the names here are only labels: nro<index> in hash order.
Where: a loose file whose bytes at +0x10 are NRO0 (Hades and Hades II ship their EOS SDK so); the .nro files among the current files of an archive with an index (Super Smash Bros. Ultimate's data.arc,
read by prepare/formats/smash_arc.py: 98 NROs, while the NRRs of every older release also register 666 superseded copies the archive still holds, which are left out); else a scan of the
other RomFS files for stored NROs and zstd frames that inflate to one (on data.arc: all 764 registered hashes in 7 minutes), with the game's own dictionaries (Tears of the
Kingdom's Switch 2 edition), and for files packed as a whole, told by their first bytes, not their names: Yaz0 (Breath of the Wild's Switch 2 edition), one LZ4 block behind its
big-endian size (Super Mario Sunshine in 3D All-Stars) and a zlib stream with the NROs anywhere inside (Nintendo 64 Classics). Which game packs its modules how comes from
nxnative's prepare/formats/nro_collect.py, Copyright (c) 2026 seedds, MIT License (LICENSE-MIT). Also the NROs a boot stub in the ExeFS beside the
RomFS packs into its own data segment (prepare/formats/boot_nro.py: Mario Tennis Fever's main), kept like any other only when an NRR registers its SHA-256. --exefs names that
ExeFS when it is not the one beside the RomFS (an update without its own RomFS: pack_android.py). DM_NRO_COLLECT_J=1 scans in this process, without a pool (the phone's
packer must not fork)."""
import contextlib, hashlib, struct, sys, time, zlib
from multiprocessing import Pool
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import decomp
from romfs import os, open, mmap

ZMAGIC = b'\x28\xb5\x2f\xfd'
UNPACKED_MAX = 1 << 29   # a packed file that holds more is not read
_DICTS = {}              # RomFS -> its zstd dictionaries, read once a process


def zstd_mod():   # compression.zstd from Python 3.14, its backport before (pip install backports.zstd), the same API
    try: from compression import zstd
    except ImportError:
        try: from backports import zstd
        except ImportError: sys.exit(f'[RED] Python {sys.version_info[0]}.{sys.version_info[1]} has no compression.zstd (3.14+): pip install backports.zstd')
    return zstd


def nrr_hashes(romfs, only=None):
    out = {}
    for dp, _, fs in os.walk(romfs):
        for f in sorted(fs):
            if not f.endswith('.nrr') or (only and f != only): continue
            d = open(os.path.join(dp, f), 'rb').read()
            if d[:4] != b'NRR0': continue
            # version 1 (byte +5; Mario Tennis Fever, SDK 20.5) has a header 0x180 longer: the hash table's offset and count at +0x4c0 (hle_ro.c reads it the same way)
            off, cnt = struct.unpack_from('<II', d, 0x4c0 if d[5] == 1 else 0x340)
            for i in range(cnt): out.setdefault(d[off + 32 * i:off + 32 * i + 32], f)
    return out


def nro_size(h):   # an NRO header's total size, or 0 when the bytes are not one
    if len(h) < 0x40 or h[0x10:0x14] != b'NRO0': return 0
    n = struct.unpack_from('<I', h, 0x18)[0]
    return n if 0x40 < n < 1 << 30 else 0


def zdict(romfs, head, zstd):   # the dictionary a frame names, or None
    did = decomp.zs_dict_id(head)
    if not did: return None
    if romfs not in _DICTS:
        p = os.path.join(romfs, 'Pack/ZsDic.pack.zs')
        try:
            if os.path.exists(p):
                with open(p, 'rb') as f: _DICTS[romfs] = {k: zstd.ZstdDict(v) for k, v in decomp.zs_dicts(zstd.decompress(f.read())).items()}
            else: _DICTS[romfs] = {}
        except (MemoryError, OSError): raise   # no answer: the files that need one count as not read
        except Exception as e: print(f'[RED] zstd dictionaries not read: {e}'); _DICTS[romfs] = {}
    return _DICTS[romfs].get(did)


def stored(data, a, b, want):   # (SHA-256, offset, bytes) of the wanted NROs that lie as they are in data
    p = data.find(b'NRO0', a, b)
    while p != -1:
        s = p - 0x10; n = nro_size(data[s:s + 0x40]) if s >= 0 else 0
        if n and s + n <= len(data):
            body = data[s:s + n]; h = hashlib.sha256(body).digest()
            if h in want: yield h, s, body
        p = data.find(b'NRO0', p + 4, b)


def packed(mm):
    """(how, bytes) of a file packed as a whole, or None. Yaz0 and LZ4 only when they begin with an NRO: their decoders are slow Python, and a game may pack every file so"""
    if len(mm) > UNPACKED_MAX: return None   # not copied into memory for a few bytes that match
    head = mm[:0x60]
    if head[:4] == b'Yaz0':
        first = decomp.yaz0(b'Yaz0' + (0x40).to_bytes(4, 'big') + mm[8:0x200])
        return ('yaz0', decomp.yaz0(mm[:])) if 0 < nro_size(first) == int.from_bytes(head[4:8], 'big') <= UNPACKED_MAX else None
    n = int.from_bytes(head[:4], 'big')
    if b'NRO0' in head and 0x40 < n <= UNPACKED_MAX and len(mm) <= 4 + n + n // 255 + 16:   # (at +0x10 too, where an NRO as it is has it; the length: no block of n bytes is longer)
        body = decomp.lz4_block(mm[4:], n)
        return ('lz4', body) if body else None
    if head[0] & 15 == 8 and head[0] >> 4 < 8 and not int.from_bytes(head[:2], 'big') % 31:   # (any window size, not only 0x78's)
        dec, parts, size = zlib.decompressobj(), [], 0
        for q in range(0, len(mm), 1 << 20):   # in pieces: the file is not held in memory beside what it holds
            block = mm[q:q + (1 << 20)]
            while block and not dec.eof and size <= UNPACKED_MAX:   # (a piece of 1 MiB can hold a thousand times that)
                parts.append(dec.decompress(block, 1 << 20)); size += len(parts[-1]); block = dec.unconsumed_tail
            if dec.eof or size > UNPACKED_MAX: break
        return ('zlib', b''.join(parts)) if dec.eof and size <= UNPACKED_MAX else None
    return None


def frame(mm, p, zstd, zd=None):
    dec = zstd.ZstdDecompressor(zstd_dict=zd); parts, q = [], p
    while not dec.eof and q < len(mm) and q - p < (1 << 30):
        parts.append(dec.decompress(mm[q:q + (8 << 20)])); q += 8 << 20
    return b''.join(parts)


def scan(job):
    """NROs in [a, b) of one file: stored ones (NRO0 at +0x10), zstd frames whose first block inflates to an NRO header, and those of a file packed as a whole. Returns [(sha256, path, offset, how, bytes)] of wanted ones"""
    path, a, b, want, romfs = job
    zstd = zstd_mod(); out = []
    with open(path, 'rb') as f:
        mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        out += [(h, path, s, 'stored', body) for h, s, body in stored(mm, a, b, want)]
        if a == 0:
            try: whole = packed(mm)
            except (MemoryError, OSError): whole = None; out.append((None, path, 0, 'unread', b''))   # no answer about what it holds
            except Exception: whole = None   # its first bytes only looked like a packed file
            if whole: out += [(h, path, s, whole[0], body) for h, s, body in stored(whole[1], 0, len(whole[1]), want)]
        p = mm.find(ZMAGIC, a, b)
        while p != -1:
            try:
                zd = zdict(romfs, mm[p:p + 16], zstd)
                head = zstd.ZstdDecompressor(zstd_dict=zd).decompress(mm[p:p + 0x48000], max_length=0x40)
                if nro_size(head):
                    body = frame(mm, p, zstd, zd); h = hashlib.sha256(body).digest()
                    if h in want: out.append((h, path, p, 'zstd', body))
            except (MemoryError, OSError): out.append((None, path, p, 'unread', b''))
            except Exception:
                pass
            p = mm.find(ZMAGIC, p + 4, b)
        mm.close()
    return out


_SHOWN = [0.0]


def show(what):   # a stage line for Prepare's card, at most one a second
    if time.monotonic() > _SHOWN[0] + 1: _SHOWN[0] = time.monotonic(); print(f'stage: {what}', flush=True)


def search(jobs, complete):   # scan()'s answer for each job, with how far the search is, until complete(): the rest holds nothing the game registers
    done, total = 0, sum(b - a for _, a, b, _, _ in jobs)
    with contextlib.ExitStack() as stack:
        serial = os.environ.get('DM_NRO_COLLECT_J') == '1'
        for job, r in zip(jobs, map(scan, jobs) if serial else stack.enter_context(Pool(min(10, os.cpu_count() or 4))).imap_unordered(scan, jobs)):   # (a pool's order is its own: roughly right)
            yield r
            if complete(): return
            done += job[2] - job[1]; show(f'searching the game files for its modules {done * 100 // total} %')


# Online SDKs the host never loads, by what the module exports, whatever the game: Epic Online Services (Hades and Hades II load rom:/nro/EOSSDK-Switch-Shipping.nro; Hades' main
# imports only EOS Auth, Connect and PlayerDataStorage, Epic-account cross-save the host cannot serve). Running it would at best fail its login, at worst wait on time-outs or contact
# Epic's servers with a console identity the host makes up; refused, the game plays offline with local saves, as before the host loaded NROs
ONLINE_SDKS = {'EOS_Platform_Create': 'Epic Online Services SDK'}


def exefs_beside(romfs):   # the ExeFS folder next to a RomFS folder (a dump's exefs/romfs, an extraction's ExeFS/RomFS), or None
    up = os.path.dirname(os.path.abspath(romfs.rstrip('/')))
    try: names = os.listdir(up)
    except OSError: return None
    return next((os.path.join(up, n) for n in sorted(names) if n.lower() == 'exefs' and os.path.isdir(os.path.join(up, n))), None)


def boot_stub_nros(romfs, exe=None):   # [(where, NRO bytes)] the ExeFS's modules pack (boot_nro.py), for the builds it knows
    exe = exe or exefs_beside(romfs)
    if not exe: return []
    import boot_nro
    out = []
    for n in sorted(os.listdir(exe)):
        p = os.path.join(exe, n)
        if not os.path.isfile(p): continue
        with open(p, 'rb') as f: head = f.read(0x60)
        if head[:4] != b'NSO0' or bytes(head[0x40:0x50]).hex() not in boot_nro.BUILDS: continue   # only a known build's module is read whole
        with open(p, 'rb') as f: out += boot_nro.nros(f.read(), n)
    return out


def online_sdk(body):   # the online SDK an NRO is (by its exports), or None
    import nso_syms
    try: names = {n for n, defined, _ in nso_syms.dynsyms(body) if defined}
    except Exception: return None
    return next((what for sym, what in ONLINE_SDKS.items() if sym in names), None)


def main():
    args, exe = [a for a in sys.argv[1:] if a != '--missing-ok'], None
    missing_ok = len(args) < len(sys.argv) - 1
    if '--exefs' in args:
        i = args.index('--exefs'); exe = args[i + 1]; del args[i:i + 2]
    romfs, out = args[0], args[1]
    want = nrr_hashes(romfs, args[2] if len(args) > 2 else None)
    if not want: sys.exit(f'no NRR file with hashes in {romfs}')
    os.makedirs(out, exist_ok=True)
    found, big, indexed, unread = {}, [], 0, set()
    import smash_arc
    for dp, _, fs in os.walk(romfs):
        for f in sorted(fs):
            p = os.path.join(dp, f); sz = os.path.getsize(p)
            if f.endswith('.nrr') or sz < 0x40: continue
            with open(p, 'rb') as fh: head = fh.read(0x40)
            if nro_size(head) == sz:
                body = open(p, 'rb').read(); h = hashlib.sha256(body).digest()
                if h in want: found[h] = (os.path.relpath(p, romfs), 'loose', body)
            elif head[:8] == smash_arc.MAGIC and (entries := smash_arc.files(p)) is not None:
                # an archive with an index (Super Smash Bros. Ultimate's data.arc): the .nro files among its current files. Its superseded copies, which every older release's NRR still
                # registers (764 hashes in 14 NRRs, 98 current), are never loaded and are left out
                indexed += 1; nro = smash_arc.hash40('nro')
                with open(p, 'rb') as fh, mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ) as m:
                    for e in entries:
                        if e[4] != nro: continue
                        body = smash_arc.read(m, e); h = hashlib.sha256(body).digest()
                        if h in want: found[h] = (f'{os.path.relpath(p, romfs)}#{e[0]:010x}', 'index', body)
                        else: print(f'[RED] {os.path.relpath(p, romfs)}#{e[0]:010x}: an NRO that no NRR registers')
            else: big.append((p, sz)); show(f'looking through the game files for its modules ({len(big):,})')
    for label, body in boot_stub_nros(romfs, exe):
        h = hashlib.sha256(body).digest()
        if h in want: found.setdefault(h, (label, 'boot-stub', body))
        else: print(f'[RED] {label}: decoded an NRO that no NRR registers (SHA-256 {h.hex()}): the decoder or its constants are wrong for this build')
    if indexed:   # the NROs a game loads are the current files of its archives: the hashes not among them belong to superseded copies
        print(f'{len(found)} NROs among the current files of {indexed} indexed archive(s); {len(want) - len(found)} registered hashes are superseded copies, left out')
        want = {h: n for h, n in want.items() if h in found}
    left = {h for h in want if h not in found}
    if left and big:
        jobs = []
        for p, sz in sorted(big, key=lambda b: '.nro' not in os.path.basename(b[0])):   # a file named like a module first
            step = max(64 << 20, (sz + 47) // 48)
            jobs += [(p, a, min(sz, a + step + 0x40), left, romfs) for a in range(0, sz, step)]
        print(f'{len(want)} registered NROs, {len(found)} loose; scanning {len(big)} files ({sum(s for _, s in big) / 2**30:.1f} GB) for the other {len(left)}', flush=True)
        for r in search(jobs, lambda: left <= found.keys()):
            for h, path, off, how, body in r:
                if how == 'unread': unread.add(os.path.relpath(path, romfs)); continue
                found.setdefault(h, (f'{os.path.relpath(path, romfs)}+{off:#x}', how, body))
    rows, i, refused = [], 0, 0
    for h in sorted(found):
        where, how, body = found[h]
        what = online_sdk(body)
        if what:   # listed, not written: the host refuses to load it (hle_ro.c)
            rows.append(f'refused\t{h.hex()}\t{len(body)}\t{want[h]}\t{how} {where} ({what})'); refused += 1; continue
        name = f'nro{i}'; i += 1
        open(os.path.join(out, name + '.nro'), 'wb').write(body)
        rows.append(f'{name}\t{h.hex()}\t{len(body)}\t{want[h]}\t{how} {where}')
    if refused: print(f'{refused} NRO(s) of an online SDK refused, not rewritten (listed as refused in nro.tsv)')
    open(os.path.join(out, 'nro.tsv'), 'w').write('# name\tsha256\tsize\tnrr\twhere\n' + '\n'.join(rows) + '\n')
    miss = [h.hex() for h in want if h not in found]
    if miss and unread:   # (pack_android.py collect_nros: searched again at the next preparation)
        print(f'[RED] {len(unread)} file(s) could not be read or unpacked, first {min(unread)}'); open(os.path.join(out, 'unread.tsv'), 'w').write('\n'.join(sorted(unread)) + '\n')
    if miss and missing_ok: open(os.path.join(out, 'missing.tsv'), 'w').write(''.join(f'{h}\t{want[bytes.fromhex(h)]}\n' for h in miss))
    print(f'{len(found)} of {len(want)} registered NROs found ({sum(len(found[h][2]) for h in found) / 2**20:.1f} MB) → {out}')
    if miss: print(f'[RED] {len(miss)} registered NROs not found, first {miss[0]}'); sys.exit(0 if missing_ok else 1)


if __name__ == '__main__': main()
