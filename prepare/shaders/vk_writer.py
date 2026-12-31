"""Write the mapped library and check its layout and modules."""
import collections, concurrent.futures as cf, hashlib, mmap, os, struct, sys
import shader_library, versions
from shader_library import VK
from spv_module import MAGIC
from vk_layout import KIND_NUM, STAGE, dim_byte
from vk_results import Stored, refl_of, stored_bytes
from vk_state import ANSWERS, stage, zstd


def bind_writer():
    global GAME, INPUTS, VKV, out
    from vk_state import GAME, INPUTS, VKV, out


def check_library(path, validator, nj):
    """Read a library back as the replay does (dmsh_abi_vk.h): the header, entries sorted by key, every binding and module in range, each module decompressed to SPIR-V of
    its recorded size and valid for spirv-val --target-env vulkan1.3. → [problems]"""
    with open(path, 'rb') as f: d = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)   # mapped as the replay maps it: a large game's library is several GB
    bad = []
    magic, version, chain, vkc, game, inputs, ne, eo, nb, bo, nm, mo, blob_off, blob_size, sg, sa = struct.unpack_from('<II16s16s16s16sIIIIIIQQHH', d, 0)
    if magic != VK['LIB_MAGIC'] or version != VK['LIB_VERSION']: return [f'magic {magic:#x} version {version}']
    if blob_off + blob_size != len(d): bad.append('blob does not end the file')
    keys = [struct.unpack_from('<Q', d, eo + VK['ENTRY_SIZE'] * i)[0] for i in range(ne)]
    if keys != sorted(set(keys)): bad.append('entries not sorted by key, or a key twice')
    jobs_ = []
    for i in range(ne):
        key, _, stage, mc, flags, m0, b0, bc = struct.unpack_from('<QQBBHIIH', d, eo + VK['ENTRY_SIZE'] * i)
        if m0 + mc > nm or b0 + bc > nb or stage > VK['STAGE_MS']: bad.append(f'{key:016x}: entry out of range'); continue
        _e = d[eo + VK['ENTRY_SIZE'] * i:eo + VK['ENTRY_SIZE'] * (i + 1)]
        if shader_library.c1_off(_e) + struct.unpack_from('<I', _e, 48)[0] > blob_size: bad.append(f'{key:016x}: c1 bytes out of the blob')
        vs = [struct.unpack_from('<IIIBBH', d, mo + VK['MOD_SIZE'] * j)[3] for j in range(m0, m0 + mc)]
        if not vs or vs[0] != VK['MOD_BASE'] or len(set(vs)) != len(vs): bad.append(f'{key:016x}: modules {vs}: the base module first, each variant once')
        for j in range(m0, m0 + mc):
            off, size, stored, variant, codec, off_hi = struct.unpack_from('<IIIBBH', d, mo + VK['MOD_SIZE'] * j)
            off = shader_library.mod_off(off, off_hi)
            if off + stored > blob_size: bad.append(f'{key:016x}: module out of the blob'); continue
            jobs_.append((f'{key:016x}_{variant}', blob_off + off, stored, size, codec))
    def one(job):
        tag, at, n, size, codec = job
        raw = d[at:at + n]   # read when checked, not all at once
        if codec == VK['CODEC_ZSTD']:
            if zstd is None: return f'{tag}: zstd module and no zstd module in this Python'
            raw = zstd.decompress(raw)
        elif codec != VK['CODEC_RAW']: return f'{tag}: codec {codec}'
        if len(raw) != size or raw[:4] != struct.pack('<I', MAGIC): return f'{tag}: not SPIR-V of {size} bytes'
        err = validator(raw)
        return None if err is None else f'{tag}: ' + err[:160]
    with cf.ThreadPoolExecutor(nj) as ex: bad += [x for x in ex.map(one, jobs_) if x]
    print(f'{path}: {ne} shaders, {len(jobs_)} modules, game {game.rstrip(bytes(1)).decode()}, chain {chain.rstrip(bytes(1)).decode()}, vk chain {vkc.rstrip(bytes(1)).decode()}'
          + f', subgroup size {sg or 32}, storage buffer alignment {sa or "exact"}, modules by variant ' + ', '.join(f'{v} {n}' for v, n in sorted(collections.Counter(int(t.split('_')[1]) for t, *_ in jobs_).items())) + ': '
          + (f'{len(bad)} problems' if bad else 'every module decompresses and passes spirv-val --target-env vulkan1.3'))
    return bad


def key_int(k): return int(k, 16)


def entry_parts(key, refl, nmods):
    """One shader's part of the library as the library stores it: (its 64-byte entry with its positions in the file zero, its binding records, its c1 bytes). A result
    reused from an older library (delta) carries them as they were there"""
    if refl.get('reused'): return bytes.fromhex(refl['lib']['entry']), bytes.fromhex(refl['lib']['binds']), bytes.fromhex(refl['lib']['c1'])
    binds = bytearray()
    for e in refl['bindings']:
        s = e.get('soff'); s = 0xFFFF if s is None else s
        binds += struct.pack('<BBHBBHhHBBhHHI', KIND_NUM[e['kind']], e['desc'], e['binding'], e['set'], e['flags'], 0 if e['set'] == VK['SET_POOL'] else min(e['count'], 0xFFFF),
                             -1 if e.get('reg') is None else e['reg'], e.get('off') or 0, KIND_NUM[e['skind']] if e.get('skind') else 0, dim_byte(e.get('dim')),
                             -1 if e.get('sreg') is None else e['sreg'], s, 0, e.get('bytes') or 0)
    c1 = bytes.fromhex(refl['c1'])
    vin_mask = sum(1 << int(l) for l in refl['vin']); vin_types = sum(t << (2 * int(l)) for l, t in refl['vin'].items())
    fout_mask = sum(1 << int(l) for l in refl['fout'] if int(l) < 8); fout_types = sum(t << (2 * int(l)) for l, t in refl['fout'].items() if int(l) < 8)
    lx, ly, lz = (list(refl['local']) + [1, 1, 1])[:3]
    entry = shader_library.ENTRY.pack(key_int(key), vin_types, STAGE[refl['stage']], nmods, refl['flags'], 0, 0, len(refl['bindings']), fout_types,
                             lx, ly, lz, fout_mask, refl.get('uint_mask', 0), refl['shared'], 0, len(c1), vin_mask)
    return entry, bytes(binds), c1


BLOB_MAX = 1 << 48   # module offsets have 48 bits (off, off_hi), c1 offsets 64 (dmsh_abi_vk.h)


def write_library(results, release=None, checkpoint=None):
    """dmsh_vk.lib: header, entries sorted by key, binding records, module records, blob (dmsh_abi_vk.h). The tables are made first, with each blob piece's place; then
    the pieces are written one at a time, so the blob is never in memory as a whole. Offsets past 4 GiB keep their high bits in c1_off_hi / off_hi, which are 0 in a
    smaller library: that one is written as before. Equal modules are stored once, their records with the same place: a program under several names (share_twins) would
    else be there once a name. The host takes those entries for the same shader (vka_shlib_same)"""
    ok = sorted(((k, r) for k, st, _, r in results if st == 'ok'), key=lambda x: key_int(x[0]))
    entries, binds, mods = bytearray(), bytearray(), bytearray(); pieces = []; blen = 0
    nb = nm = 0
    alike = collections.Counter((size, len(stored)) for _, (_, modules) in ok for _, size, stored, _, _ in modules); at = {}   # only modules of equal sizes are read to compare them
    def put(b, last=False, size=None):   # size: a module's; None: c1 bytes, stored once too
        nonlocal blen
        if size is None or alike[size, len(b)] > 1:
            d = hashlib.sha256(stored_bytes(b)).digest()
            if d in at: pieces.append((None, b, last)); return at[d]
            at[d] = blen + -blen % 16
        blen += -blen % 16; off = blen; pieces.append((off, b, last)); blen += len(b)
        if blen > BLOB_MAX: sys.exit(f'[RED] the library blob passes {BLOB_MAX >> 40} TiB, the most a module record addresses')
        return off
    for key, (refl, modules) in ok:
        entry, bb, c1 = entry_parts(key, refl_of(refl), len(modules))
        c1_off = put(c1) if c1 else 0
        b0, m0 = nb, nm
        for i, (variant, size, stored, codec, _) in enumerate(modules):
            off = put(stored, i + 1 == len(modules), size)
            mods += struct.pack('<IIIBBH', off & 0xFFFFFFFF, size, len(stored), variant, codec, off >> 32); nm += 1
        binds += bb; nb += len(bb) // VK['BIND_SIZE']
        e = bytearray(entry)
        for o, v in zip(shader_library.POS, (m0, b0, c1_off & 0xFFFFFFFF, c1_off >> 32)): struct.pack_into('<I', e, o, v)
        entries += e
    hs = VK['HEADER_SIZE']; eo = hs; bo = eo + len(entries); mo = bo + len(binds); blob_off = (mo + len(mods) + 15) // 16 * 16
    pad = lambda s: s.encode()[:16].ljust(16, b'\0')   # NUL padded; a 16-character value (a title ID) has no terminator
    head = shader_library.HEAD.pack(VK['LIB_MAGIC'], VK['LIB_VERSION'], b'', pad(VKV), pad(GAME.id), pad(INPUTS),
                           len(ok), eo, nb, bo, nm, mo, blob_off, blen, ANSWERS['subgroup_size'], ANSWERS['ssbo_align'], versions.LIBRARY.encode())
    assert len(head) == hs and len(entries) == len(ok) * VK['ENTRY_SIZE'] and len(binds) == nb * VK['BIND_SIZE'] and len(mods) == nm * VK['MOD_SIZE']
    data = head + entries + binds + mods; data += b'\0' * (blob_off - len(data))
    path = os.path.join(out, VK['LIB_FILE']); tmp = path + '.tmp'
    with open(tmp, 'wb', buffering=1 << 20) as f:   # (1 MiB: the pieces in a few large writes, not two each; the phone's shared storage takes each write as a round trip)
        checksum = hashlib.sha256(data) if checkpoint else None
        f.write(data); pos = 0
        stage(f'writing the shader library: 0 of {blen >> 20:,} MB')
        for off, piece, last in pieces:
            if off is None:   # stored already
                if release and last and isinstance(piece, Stored): release(piece.path)
                continue
            b = stored_bytes(piece)
            alignment = b'\0' * (off - pos)
            f.write(alignment); f.write(b); pos = off + len(b)
            if checksum:
                checksum.update(alignment)
                checksum.update(b)
            if release and last and isinstance(piece, Stored): release(piece.path)
            stage(f'writing the shader library: {pos >> 20:,} of {blen >> 20:,} MB', 0.5)
        stage('saving the shader library to storage')
        assert pos == blen and f.tell() == blob_off + blen
        f.flush()
        if checkpoint: checkpoint.seal(checksum.hexdigest())
        os.fsync(f.fileno())   # whole on storage before it takes the library's name (write_result)
    os.replace(tmp, path)
    return path, blob_off + blen


# ---- the build
