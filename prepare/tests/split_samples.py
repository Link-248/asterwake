"""Synthetic programs, compressed pieces and the whole-file shader scan."""
import contextlib
import io
import os
from pathlib import Path
import random
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
import prepare  # noqa: F401 (preparation module paths)
with patch.dict(os.environ, DM_GAME='010012101468C000'):
    import decomp, game_archives, scan_files, scan_jobs, shader_key, shader_program, split_config

zstd = decomp.zstd_mod()
SPH1 = {'vs': 1 | 3 << 5 | 1 << 10, 'ps': 2 | 3 << 5 | 5 << 10, 'gs': 1 | 3 << 5 | 4 << 10}   # NVN SPH word 0: type, version 3, shader type
SPH2 = {'vs': 1 | 4 << 5 | 1 << 10, 'ps': 2 | 4 << 5 | 5 << 10}   # NVN2's, version 4


def nvn1(st, tag, n=0x100, own=0x880, extra=0):
    """An NVN program stage: (control section, code area). extra: bytes GLSLC puts after the section (+0x7e8 / +0x7ec)"""
    ctl = bytearray(own + extra); ctl[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', ctl, 4, 1); struct.pack_into('<I', ctl, 0x20, own); struct.pack_into('<I', ctl, 0x704, n)
    if extra: struct.pack_into('<II', ctl, 0x7e8, own, extra)
    code = bytearray(n)
    if st == 'cs': code[:4] = shader_program.CS_MAGIC; struct.pack_into('<3I', ctl, 0x748, 64, 1, 1)
    else: code[:4] = shader_program.GFX_MAGIC; struct.pack_into('<I', code, 0x30, SPH1[st])
    code[-4:] = struct.pack('<I', tag); ctl[0x7c0:0x7c4] = struct.pack('<I', tag)
    return bytes(ctl), bytes(code)


def nvn2(st, tag, n=0x200, own=0xd8):
    """An NVN2 program stage: a control section (version 0xc9, its length at +0x30, the code area's at +0x44, the stage byte at +0x56) and a code area (an SPH, no header)"""
    ctl = bytearray(own); ctl[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', ctl, 4, 0xc9); struct.pack_into('<I', ctl, 0x30, own); struct.pack_into('<I', ctl, 0x44, n)
    ctl[0x56] = {'vs': 0, 'ps': 1, 'cs': 5}[st]
    code = bytearray(n)
    if st == 'cs': struct.pack_into('<3I', ctl, 0x58, 32, 1, 1); code[:4] = b'\xc3\x79\x04\x00'
    else: struct.pack_into('<I', code, 0, SPH2[st])
    code[-4:] = struct.pack('<I', tag); ctl[0x40:0x44] = struct.pack('<I', tag)
    return bytes(ctl), bytes(code)


def record(stages, align=1):
    """A record: the code areas back to back, then the control sections back to back (each starting at the next multiple of align)"""
    out = b''.join(code for _, code in stages)
    for ctl, _ in stages: out += bytes(-len(out) % align) + ctl
    return out


def keys(stages): return {shader_program.skey(ctl, code) for ctl, code in stages}


def junk(n, seed=1): return random.Random(seed).randbytes(n)


def found_keys(progs): return {shader_program.skey(c, k) for _, _, c, k in progs}


def replace(d, at, value):
    return d[:at] + struct.pack('<I', value) + d[at + 4:]


def legacy_stage(kind, tag, n=256, own=2176):
    ctl, code = nvn1(kind, tag, n, own)
    return replace(ctl, 4, 0), code


def old_stage(kind, tag):
    ctl, code = legacy_stage(kind, tag)
    # Older records also declare the stage and both lengths outside the NVN program.
    word = (1 if kind == 'vs' else 5) << 10 | 1
    return ctl, code[:48] + words(word) + code[52:]


def words(*values):
    return struct.pack(f'<{len(values)}I', *values)


def program(stages):
    head = bytearray(144 * (1 + len(stages)))
    head[:4] = bytes.fromhex('91688619')
    head[76:80] = words(len(stages))
    data = bytearray()
    for i, (ctl, code) in enumerate(stages, 1):
        p = 144 * i
        head[p:p + 12] = words(len(ctl) + len(code), len(head) + len(data), 0)
        head[p + 48:p + 64] = words(0, len(ctl), len(code), len(ctl))
        data += ctl + code
    head[68:72] = words(len(head) + len(data))
    return bytes(head + data)


def deflate(data, level=-1):
    encoder = zlib.compressobj(level, wbits=-15)
    return encoder.compress(data) + encoder.flush()


def block(data, **options):
    import lz4.block
    return lz4.block.compress(data, store_size=False, **options)


def chunks(parts, encode, layout):
    blocks = [encode(part) for part in parts]
    sizes = [(len(b), len(p)) for b, p in zip(blocks, parts)]
    if layout == 'fzlc':
        pos = 12 + 12 * len(parts)
        table = bytearray(b'FZLC' + words(len(parts), pos))
        for n, raw in sizes:
            pos += n
            table += words(n, raw, pos)
        return bytes(table) + b''.join(blocks)
    prefix = bytes(range(256)) * 8
    if layout == 'table':
        return prefix + words(len(parts)) + b''.join(words(*s) for s in sizes) + b''.join(blocks)
    return prefix + b''.join({'direct': b'', 'size': words(n), 'both': words(raw, n),
                             'reverse': words(n, raw)}[layout] + b for (n, raw), b in zip(sizes, blocks))


def body(n, seed):   # bytes that pack about as well as shader code does
    r = random.Random(seed); words = [r.randbytes(8) for _ in range(300)]
    return b''.join(r.choice(words) for _ in range(n // 8))


def compressible_stage(st, tag, nvn=nvn1, n=0x900):
    ctl, code = nvn(st, tag, n=n); k = 0x80
    return ctl, code[:k] + body(n - k - 8, tag) + code[-8:]


def raw_deflate(data):
    return deflate(data, level=9)


def sized_block(data):
    z = block(data)
    return words(len(z)) + z


NVN_PAIR = [compressible_stage('vs', 1), compressible_stage('ps', 2)]
NVN2_PAIR = [compressible_stage('vs', 3, nvn2), compressible_stage('ps', 4, nvn2)]


def sarc(members):   # a SARC of (name, bytes) members (tools/fuzz/fuzz_shader_split.py's)
    names = b''.join(n + b'\0' + bytes(-(len(n) + 1) % 4) for n, _ in members)
    sfat = b'SFAT' + struct.pack('<HHI', 0xc, len(members), 0x65)
    data, at, offs = b'', 0, []
    for n, m in members:
        offs.append(at); data += m + bytes(-len(m) % 0x100); at = len(data)
    noff = 0
    for (n, m), o in zip(members, offs):
        sfat += struct.pack('<IIII', 0, 0x01000000 | noff // 4, o, o + len(m)); noff += len(n) + 1 + (-(len(n) + 1) % 4)
    head = 0x14 + len(sfat) + 8 + len(names); doff = (head + 0xff) & ~0xff
    d = b'SARC' + struct.pack('<HHII', 0x14, 0xfeff, doff + len(data), doff) + bytes(4) + sfat + b'SFNT' + struct.pack('<HH', 8, 0) + names
    return d + bytes(doff - len(d)) + data


def bnsh_stage(sph_type, n):
    """(control section, code area) of one stage as tools/fuzz/fuzz_shader_split.py's stage makes it, with n in an instruction word so each n is another shader"""
    code = bytearray(shader_program.GFX_MAGIC + bytes(0x2c)); code += struct.pack('<I', sph_type) + bytes(0x4c); code += bytes.fromhex('0f00000000000000') * 7 + struct.pack('<Q', n)
    ctl = bytearray(0x880); ctl[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', ctl, 0x20, 0x880); struct.pack_into('<I', ctl, 0x704, len(code))
    return bytes(ctl), bytes(code)


def vs(n): return bnsh_stage(0x0461, n)
def ps(n): return bnsh_stage(0x1462, n)


def bnsh(v, p):
    """A BNSH of one variation: vertex v, pixel p (tools/fuzz/fuzz_shader_split.py's layout)"""
    d = bytearray(0x300); d[:8] = b'BNSH\0\0\0\0'; d[0x60:0x64] = b'grsc'
    struct.pack_into('<IQ', d, 0x7c, 1, 0x100); struct.pack_into('<Q', d, 0x110, 0x140)
    for si, desc, (ctl, code) in ((0, 0x200, v), (4, 0x240, p)):
        struct.pack_into('<Q', d, 0x148 + 8 * si, desc)
        at = len(d); d += ctl + code
        struct.pack_into('<QQII', d, desc + 8, at, at + len(ctl), len(code), len(ctl))
    struct.pack_into('<I', d, 0x1c, len(d))
    return bytes(d)


def zip_nvn2(st, tag, **kwargs):
    ctl, code = nvn2(st, tag, **kwargs)
    ctl = bytearray(ctl)
    struct.pack_into('<I', ctl, 0x38, len(code))
    struct.pack_into('<I', ctl, 0x40, len(code))
    return bytes(ctl), code


def zip_bahs(ctl, code):
    """One NVN2 program with its own control and 256-byte aligned code region."""
    d = bytearray(0x400)
    d[:4] = b'BAHS'
    struct.pack_into('<II', d, 0x18, len(code), len(d))
    struct.pack_into('<IIIi', d, 0x100, 0, 0, len(ctl), 0x68)
    d[0x168:0x168 + len(ctl)] = ctl
    return bytes(d) + code


def rfrm(kind, chunks):
    """A little-endian RFRM form: header, then chunks (fourcc, u64 length, three u32: a version and two zeros, data from +0x18)"""
    body = b''.join(cc + struct.pack('<QIII', len(data), 1, 0, 0) + data for cc, data in chunks)
    return b'RFRM' + struct.pack('<Q', len(body)) + bytes(8) + kind + struct.pack('<II', 22, 22) + body


def snvn_chunk(progs):
    """An SNVN / NVN2 chunk of zstd records: a small table, then each record's lengths (u32 code, u32 control, a byte, u32 stream) and its frames"""
    out = struct.pack('<4I', 1, 0, len(progs), 4)
    for prog in progs:
        rec = record(prog, 16); frames = zstd.compress(rec) + zstd.compress(b'')
        out += struct.pack('<IIBI', sum(len(k) for _, k in prog), len(rec) - sum(len(k) for _, k in prog), 0, len(frames)) + frames
    return out


def mtrl_pak(res):
    """A little-endian PACK of one MTRL resource: a TOCC form, then the ADIR chunk of one 60-byte entry, then the resource"""
    entry = b'MTRL' + bytes(range(16)) + struct.pack('<IIQQQQ', 219, 219, 0x20 + 0x20 + 0x1c + 60, len(res), len(res), 0)
    adir = b'ADIR' + struct.pack('<QIII', 4 + 60, 1, 0, 0) + struct.pack('<I', 1) + entry
    return b'RFRM' + bytes(16) + b'PACK' + struct.pack('<II', 1, 1) + b'RFRM' + bytes(16) + b'TOCC' + struct.pack('<II', 4, 4) + adir + res


def scan(data, generation='1', rel='objects.bin', *, members=None):
    with tempfile.TemporaryDirectory() as folder, patch.object(split_config, 'GENERIC', True), \
            patch.dict(os.environ, DM_SPLIT_NVN=generation, DM_SPLIT_GENERIC='1'):
        path = Path(folder) / Path(rel).name
        path.write_bytes(data)
        job = (str(path), rel)
        if members is None:
            big, regular = scan_jobs.scan_jobs([job])
            assert not big and list(regular) == [job], (big, regular)
        else:
            job = (*job, (game_archives.ZIP, members))
        log = io.StringIO()
        with contextlib.redirect_stdout(log):
            _, found, pairs, extra = scan_files.scan_file(job)
        actual = {key: (entry[2], shader_program.entry_code(entry)) for key, entry in found.items()}
        return actual, pairs, extra, log.getvalue()


def scan_zip(data, generation='1'):
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        return scan(data, generation, 'bundle.pak', members=tuple(archive.namelist()))


class ScanCase(unittest.TestCase):
    """Compare bytes in discovery order, pair ownership and the diagnostic for a damaged file."""
    path = 'objects.bin'
    generation = '1'
    paired = False

    def check(self, data, stages, issue=False, rel=None):
        path = rel or self.path
        result = scan(data, self.generation, path)
        self.assert_records(result, stages, issue, path)
        return result[2], result[3]

    def assert_records(self, result, stages, issue=False, path='objects.bin', links=None):
        found, pairs, _, log = result
        ids = [shader_program.skey(*stage) for stage in stages]
        self.assertEqual(list(found.items()), list(zip(ids, stages)), log)
        if links is None:
            expected = set(zip(ids[::2], ids[1::2])) if self.paired else set()
        else:
            expected = {(ids[v], ids[p]) for v, p in links}
        self.assertEqual(pairs, expected, log)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue:
            self.assertIn(path, log)


def nvn2_stage(sph_type, code_words=0x40):
    """(control section, code area) of one NVN2 stage: a 0x80-byte SPH (word 0 the stage) and instructions, no code header; the control's version 0xc9 at +4, its own length at +0x30, the code's at +0x44"""
    code = struct.pack('<I', sph_type) + bytes(0x7c) + bytes.fromhex('0f00000000000000') * code_words
    ctl = bytearray(0xe0); ctl[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', ctl, 4, 0xc9); struct.pack_into('<I', ctl, 0x30, len(ctl)); struct.pack_into('<I', ctl, 0x44, len(code))
    return bytes(ctl), code
