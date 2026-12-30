"""Run the same archive jobs on loose files and single-frame NUP extents. Count decoder output, including bytes skipped inside seek()."""
import base64
import io
import os
from pathlib import Path
import random
import struct
import sys
import tempfile
from types import ModuleType, SimpleNamespace
import unittest
from unittest.mock import patch
import zipfile
import zlib

sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests'), str(Path(__file__).resolve().parents[2] / 'app/tests')]; import prepare  # noqa: E702 (its folders)
from test_nup import REPO, have_zstd, nup, write_nup
with tempfile.TemporaryDirectory() as profile, patch.dict(os.environ, DM_GAME=profile):
    (Path(profile) / 'game.tsv').write_text('shader_groups\t\nshader_note\tfixture\n')
    import split_config, bundle_members, game_archives, game_freak, kpka, kt_archive, mvgl, nlg, scan_files, shader_archives, shader_capcom, shader_monolith, shader_resources, shader_unreal, shader_zip
from test_split_targeted import bnsh, vs, ps, sarc
from test_split_generic import nvn2, rfrm
from test_split_shared import inline, pixel, pak_file
from test_split_retro_pak import pak
from test_split_bnd2 import bundle
from test_uepak_iostore import chunk_id, container
from test_unity_text_glslc import glslc_output, serialized_file

ORDER = (6, 0, 7, 2, 5, 1, 4, 3)
N, W = len(ORDER), 128 << 10
pack = struct.pack


def glsl(i): return glslc_output()[:-1] + bytes([i])
def binary(i): return bnsh(vs(i), ps(i))
def slots(make): return b''.join(make(i).ljust(W, b'\0') for i in range(N))
def mixed(make): return b''.join(make(i) for i in ORDER)
def ranges(tag, entry):
    # For side indices supplied by another file (or the game's executable) start at the parsed job boundary.
    return lambda p, r: [(p, r, (tag, [entry(i)]) if tag else [entry(i)]) for i in ORDER]


def archives():
    """Name, member to measure, files, jobs. Slot i holds shader i. Mix directory order independently of placement where the format allows it."""
    import drp, ttdat
    def planned(planner): return lambda p, r: planner([(p, r)])[0]
    def loose(p, r): return [(p, r)]
    bins, shaders = slots(binary), slots(glsl)
    yield 'CPK', 'x.cpk', {'x.cpk': shader_archives.CPK + bins}, ranges(None, lambda i: (str(i), 4+i*W, W, W))
    yield 'ARH', 'x.ard', {'x.ard': shaders}, ranges(b'ARH', lambda i: (f'/{i}', i*W, W))
    index = pack('<4sII4x', b'arh2', N, 16) + mixed(lambda i: pack('<QII', i, W, W))
    yield 'ARH2', 'x.ard', {'x.ard': shaders, 'x.arh': index}, (lambda p, r: shader_monolith.arh_jobs([(p[:-1]+'h', 'x.arh')])[0])
    yield 'PDAT', 'x.dat', {'x.dat': shader_resources.PDAT + bytes(4) + slots(lambda i: b''.join(nvn2('cs', i)))}, (
        lambda p, r: [(p, r, (shader_resources.PDAT, i*W, (i+1)*W)) for i in ORDER])
    idx = mixed(lambda i: pack('<QQQQ', i*W, W, W, 0))
    yield 'LINKDATA', 'DATA1.bin', {'DATA0.bin': idx, 'DATA1.bin': shaders}, shader_resources.linkdata_jobs

    names = b''.join(f'{i}\0'.encode() for i in range(N))
    start = 32 + 32*N + 5 + len(names)
    h = pack('<4sIQIIII', game_archives.PKZL, 0x10000, start+len(bins), N, 32, 5+len(names), 0)
    h += mixed(lambda i: pack('<IIQQQ', 5+2*i, 0, W, start+i*W, W))
    yield 'PKZ', 'x.pkz', {'x.pkz': h+b'None\0'+names+bins}, planned(shader_archives.pkz_jobs)
    start = 32 + 160*N
    h = pack('<4sIIIQQ', mvgl.MVGL, N, N, N, start, start+len(bins))
    h += b''.join(pack('<4I', 0, i, 0, 0) for i in range(N))
    h += b''.join(pack('<4s124s', b'shad', str(i).encode()) for i in range(N))
    h += mixed(lambda i: pack('<QII', i*W, W, W))
    yield 'MVGL', 'x.mvgl', {'x.mvgl': h+bins}, planned(shader_archives.mvgl_jobs)
    t = pack('>I8siIIII', 0, ttdat.SIG, -11, 0, N, N+1, len(names)) + names + bytes(12)
    t += b''.join(pack('>HHIHH', 0, 0, 2*i, 0, i) for i in range(N))
    t += pack('>IiI', 0, -11, N) + mixed(lambda i: pack('>QII', i*W+8, W, W))
    yield 'TT DAT', 'x.dat', {'x.dat': pack('<II', 8+len(bins), len(t)-4)+bins+t}, planned(shader_archives.ttdat_jobs)

    def sdf(i):
        ctl, code = nvn2('cs', i)
        h = bytearray(0x180)
        struct.pack_into('<4sHH', h, 0, b'SDF\0', 1, 1)
        struct.pack_into('<Q', h, 0x28+5*8, 0x128)
        struct.pack_into('<II', h, 0x130, len(ctl), len(code))
        return h + ctl + code
    h = pack('<4sB3xI4x', kpka.KPKA, 4, N) + mixed(lambda i: pack('<Qqqqqq', i, 16+48*N+i*W, W, W, 0, 0))
    yield 'KPKA', 'x.pak', {'x.pak': h+slots(sdf)}, planned(shader_capcom.kpka_jobs)
    yield 'Smash ARC', 'data.arc', {'data.arc': shader_archives.SMASH_ARC+bins}, ranges(None, lambda i: (i, 8+i*W, W, W, 0))
    def trinity(i):
        d = bytearray(80)
        struct.pack_into('<I4H3I', d, 0, 12, 8, 12, 4, 8, 8, 8, 16)
        struct.pack_into('<IQII', d, 24, 1, i, 1, 20)
        struct.pack_into('<7H', d, 44, 14, 20, 0, 0, 0, 4, 12)
        struct.pack_into('<IQII', d, 60, 16, len(binary(i)), 4, len(binary(i)))
        return d + binary(i)
    yield 'Trinity', 'x.trpfs', {'x.trpfs': game_freak.ONEPACK+slots(trinity)}, ranges(None, lambda i: (8+i*W, str(i), W))
    def bnd3(i):
        g = glsl(i)
        h = pack('<4s8xB3xi12x', b'BND3', 0x5c, 1)
        return h + pack('<B3xiQiIi4s', 0, len(g), 64, 0, 60, len(g), b'x') + g
    bhd = pack('<4sB3xIIIIQIIQ', b'BHD5', 255, 1, 48+N*16, 1, 0, 32, N, 0, 48)
    bhd += mixed(lambda i: pack('<IIQ', i, W, 4+i*W))
    yield 'BDT', 'x.bdt', {'x.bdt': b'BDF3'+slots(bnd3), 'x.bhd5': bhd}, planned(shader_resources.bdt_jobs)
    def cas(i):
        ctl, code = vs(i)
        d = bytearray(0x60)
        d[32:36] = b'VNVN'
        struct.pack_into('<4I', d, 0x3a, 0x40, len(code), 0x40+len(code), len(ctl))
        d += code + ctl
        return pack('>IBBH', len(d), 0, 0x70, len(d)) + d
    yield 'Frostbite CAS', 'x.cas', {'x.cas': slots(cas)}, ranges(shader_resources.FB_CAS, lambda i: (i*W, len(cas(i)), len(cas(i))-8, str(i)))

    h = game_archives.VFS3 + pack('<I28xI', 1, N) + mixed(lambda i: pack('<QQQIIIhh', i*W, W, W, 0, i, 0, 3, -1))
    base = (len(h)+24+15) & -16
    chunks = base + len(shaders)
    table = pack('<I', 4*N) + bytes(4*N)
    ds = chunks + len(table)
    h += pack('<3Q', chunks, ds, ds+8)
    names = pack('<I', N) + b''.join(pack('<I6s', 6, f'{i}.vfxo'.encode()) for i in range(N)) + pack('<II4s', 1, 4, b'root')
    yield 'VFS3', 'x.vfs', {'x.vfs': h.ljust(base, b'\0')+shaders+table+bytes(8)+names}, loose
    names = b''.join(pack('<I', N*4+4*i) for i in range(N)) + mixed(lambda i: f'{i}\0y\0'.encode())
    h = pack('<4s9IQI4x', game_archives.IGA, 13, 20*N, N, 2048, 0, 0, 0, 0, 0, 2048+len(shaders), len(names))
    h += bytes(4*N) + mixed(lambda i: pack('<4I', 2048+i*W, i, W, 0xffffffff))
    yield 'IGA', 'x.pak', {'x.pak': h.ljust(2048, b'\0')+shaders+names}, loose
    name = shader_resources.HEAPS_CACHE.encode()
    tree = pack('<BBI', 0, 1, N)
    tree += mixed(lambda i: pack('<BcBIB', 1, str(i).encode(), 1, 1, len(name))+name+pack('<BIII', 0, i*W, W, 0)) + b'DATA'
    h = pack('<4sii', b'PAK\0', 12+len(tree), N*W) + tree
    yield 'Heaps', 'x.pak', {'x.pak': h+slots(lambda i: b'//BIN='+base64.b64encode(glsl(i))+b'#')}, loose
    names = b''.join(f'shaders/{i}.vs.bin\0'.encode() for i in range(N))
    start = 16 + 64*N + 4 + len(names) + 2*N
    def program(i): return b''.join(reversed(vs(i)))
    h = pack('<4sIQ', b'SRYK', start, N) + bytes(32*N)
    h += mixed(lambda i: pack('<IIQQQ', i, 0, len(program(i)), start+i*W, i*len(names)//N))
    h += pack('<I', len(names)+4)+names+pack('<H', len(program(0)))*N
    yield 'VBF', 'x.vbf', {'x.vbf': h+slots(program)}, loose

    def idrk(i):
        d = b'_DOK0000'+glsl(i)
        return kt_archive.IDRK+pack('<QQQ4I', 48+len(d), len(d), len(d), 0, i, 0, 0)+d
    yield 'IDRK', 'x.rdb', {'x.rdb': mixed(idrk)}, loose
    tail = pack('<I', N)+bytes(128)
    h = pack('<4I', drp.MAGIC, zlib.crc32(tail), drp.CHECK_MAGIC, drp.CRYPTO_BLOCK)+tail
    def drpf(i):
        g = glsl(i)
        return pack('<6I8s', zlib.crc32(g), drp.CHUNK_MAGIC, 32+len(g), 0x2F6D9B0B, len(g), len(g), f'entry{i}'.encode())+g
    yield 'DRPF', 'x.drp', {'x.drp': h+mixed(drpf)}, loose
    yield 'BND2', 'x.bndl', {'x.bndl': bundle([(i, 4, [glsl(i)]) for i in ORDER], compressed=False)}, loose
    yield 'SARC', 'x.sarc', {'x.sarc': sarc([(str(i).encode(), binary(i)) for i in ORDER])}, loose
    assets = serialized_file([(str(i), glsl(i)) for i in ORDER])
    yield 'Unity', 'x.assets', {'x.assets': assets}, loose
    info = bytes(16) + pack('>iIIHiqqI', 1, len(assets), len(assets), 0, 1, 0, len(assets), 4) + b'CAB-1\0'
    h = b'UnityFS\0' + pack('>I', 6) + b'5.x.x\0' + b'2020.1.17f1\0'
    h += pack('>qIII', len(h)+20+len(info)+len(assets), len(info), len(info), 0x40)
    yield 'UnityFS', 'x.bundle', {'x.bundle': h+info+assets}, loose

    h = pack('<8s4I3Q', game_freak.GFPAK, 0x1000, 0, N, 0, 48, 0, 0)
    h += mixed(lambda i: pack('<HHIIIQ', 0, 0, W, W, 0, 48+24*N+i*W))
    yield 'GFPAK', 'x.gfpak', {'x.gfpak': h+bins}, loose
    h = pack('<4s6I', game_archives.PGDAT, N, 28, 28+4*N, 28+8*N, 32+12*N, 0)
    h += mixed(lambda i: pack('<I', 32+16*N+i*W))+bytes(4*N)+pack('<I', 4)
    h += mixed(lambda i: pack('<4s', str(i).encode())) + pack('<I', W)*N
    yield 'PG DAT', 'x.dat', {'x.dat': h+bins}, loose
    import test_bea_members as bea
    with patch.object(bea, 'FILES', [(str(i), binary(i), False) for i in ORDER]):
        inline_bea, pointers = bea.archive(True), bea.archive(False)
    yield 'BEA inline', 'x.bea', {'x.bea': inline_bea}, loose
    yield 'BEA pointers', 'x.bea', {'x.bea': pointers}, loose
    spk = len(program(0))+4
    h = pack('<4sHH', bundle_members.MTARC, 7, N)
    h += mixed(lambda i: pack('<128s4I', str(i).encode(), 0, spk, spk, 8+144*N+i*W))
    yield 'MT ARC', 'x.arc', {'x.arc': h+slots(lambda i: bundle_members.MTSPK+program(i))}, loose
    def global_shader(i):
        ctl, code = vs(i)
        return pack('<4I', len(code)+len(ctl)+16, len(code), len(ctl), 0)+code+ctl
    yield 'UE3', 'x.bin', {'x.bin': b'BMSG'+mixed(global_shader)}, loose
    yield 'SPKG', 'x.spkg', {'x.spkg': kt_archive.SPKG+mixed(glsl)}, loose
    from test_split_snowdrop import slice_of, record, nvn
    berg = slice_of(*(record(b'reflection'+b''.join(nvn(i+1)), 0xc5) for i in ORDER))
    yield 'Snowdrop BERG', 'x.sdfdata', {'x.sdfdata': berg}, loose
    stream = zlib.compress(mixed(binary))
    mux = pack('<8sI5xBB5xI12xI4x', bundle_members.SUMO_MUX, 48, 2, 1, N*len(binary(0)), len(stream))
    yield 'Sumo Mux', 'x.mux', {'x.mux': mux+stream}, loose

    # Several variant slots in the dictionary can name the same data file.
    ctl, code = mixed(lambda i: vs(i)[0]), mixed(lambda i: vs(i)[1])
    h = nlg.NLG_DICT + pack('<4BI4B', 4, 1, 0, 0, len(ctl), 3, 1, N, 0)
    h += pack('<IHH7xBB7x', 0, 0, 0, 1, 2) + bytes(16)
    h += pack('<3I2xBB', len(ctl), len(code), 0, 0, 0) + pack('<3I2xBB', 0, len(ctl), 0, 1, 0)
    yield 'NLG', 'x.data', {'x.dict': h+b'.data\0'*N, 'x.data': ctl+code}, (lambda p, r: [(p[:-4]+'dict', 'x.dict')])
    def mtrl(i):
        ctl, code = vs(i)
        z = zlib.compress(code+ctl)
        return rfrm(b'MTRL', [(b'SNVN', pack('<IIBI', len(code), len(ctl), 0, len(z))+z)])
    data = pak([(b'MTRL', bytes([i])*16, mtrl(i), None) for i in range(N)])
    h = data[:92]+mixed(lambda i: data[92+i*60:92+(i+1)*60])
    yield 'Retro PACK', 'x.pak', {'x.pak': h+data[len(h):]}, loose

    for kind, limit in [('ZIP', 1<<31), ('ZIP64', W-1)]:
        buf = io.BytesIO()
        with patch.object(zipfile, 'ZIP64_LIMIT', limit), zipfile.ZipFile(buf, 'w') as z:
            for i in ORDER: z.writestr(str(i), binary(i).ljust(W, b'\0'))
        yield kind, 'x.zip', {'x.zip': buf.getvalue()}, planned(shader_zip.zip_jobs)

    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        pak_file(root/'x.pak', [(f'{i}.uexp', inline(pixel(i+1)).ljust(W, b'\0')) for i in ORDER])
        yield 'UE Pak', 'x.pak', {'x.pak': (root/'x.pak').read_bytes()}, planned(shader_unreal.ue_legacy_jobs)
        toc = container(root, 'x.utoc', [(chunk_id(i+1, 1), inline(pixel(i+1)).ljust(W, b'\0')) for i in range(N)])
        data = bytearray(toc.read_bytes())
        for k, i in enumerate(ORDER):
            a = 144 + 22*N + 12*k
            data[a:a+5] = (i*W).to_bytes(5, 'little')
        yield 'IoStore', 'x.ucas', {'x.utoc': data, 'x.ucas': toc.with_suffix('.ucas').read_bytes()}, (
            lambda p, r: shader_unreal.ue_legacy_jobs([(p[:-4]+'utoc', 'x.utoc'), (p, r)])[0])

    import cra
    from test_split_cra import narc
    yield 'NARC', 'x.narc', {'x.narc': narc([binary(i) for i in ORDER])}, loose
    root = bundle_members.PACX4_ROOT + bytes(40) + b'Shader' + mixed(binary)
    h = pack('<8s8xIII4xII8xIII', bundle_members.PACX4, 60, len(root), len(root), 0, 12, 1, len(root), len(root))
    yield 'PACx', 'x.pac', {'x.pac': h+root}, loose
    def scrambled(i):
        plain = binary(i).translate(cra.REV8)
        key = cra.keys_2021(str(i)) * (len(plain)//16+1)
        return bytes(x ^ y for x, y in zip(plain, key))
    yield 'CRA', '42', {'42': shader_archives.CRA+slots(scrambled)}, ranges(None, lambda i: (
        i, str(i), len(binary(i)), 4+i*W, zlib.crc32(binary(i)) ^ cra.SUM_2021, cra.LAYOUT_2021))
    # Raw VZIP chunks carry a length on disk and the unwrapped size and CRC in the directory.
    buf = io.BytesIO()
    buf.write(game_archives.VZIP + bytes(60))
    with zipfile.ZipFile(buf, 'w') as z:
        for i in ORDER:
            raw = binary(i)
            z.writestr(str(i), pack('<I', len(raw))+raw)
            info = z.getinfo(str(i))
            info.file_size, info.CRC = len(raw), zlib.crc32(raw)
    yield 'VZIP', 'x.zip', {'x.zip': buf.getvalue()}, planned(shader_zip.zip_jobs)


@unittest.skipUnless(have_zstd(), 'needs zstd')
class Archives(unittest.TestCase):
    def scan(self, path, name, jobs):
        try:
            result = []
            for job in jobs(path, name):
                rel, entries, pairs, extra = scan_files.scan_file_in(job)
                self.assertFalse(isinstance(extra, tuple) and extra[0] == 'unreadable', extra)
                result.append((rel, list(entries.items()), pairs, extra))
            self.assertGreaterEqual(len({k for _, entries, _, _ in result for k, _ in entries}), N)
            return result
        finally:
            shader_unreal.close_paks()
            kpka.kpka_blocks.cache_clear()

    def check_archive(self, root, name, files, jobs, *, slices=False):
        rom = root / 'base/romfs'
        rom.mkdir(parents=True)
        for rel, data in files.items(): (rom / rel).write_bytes(data)
        expected = self.scan(str(rom / name), name, jobs)
        path = str(write_nup(root, root/'test.nup')) + ':base/romfs/' + name
        image, node = nup.resolve(path)
        length, offset, stored, _, codec = image.record(node)
        self.assertEqual(codec, nup.ZSTD)
        read = nup._Zstd._read_frame
        def counted(reader, frame, size):
            nonlocal decoded
            data = read(reader, frame, size)
            if frame.raw.start == offset: decoded += len(data)
            return data
        for room in (True, False):
            decoded = 0
            with self.subTest(room=room), nup.held(), patch.object(nup._Zstd, '_read_frame', counted), \
                    patch('shutil.disk_usage', return_value=SimpleNamespace(free=1<<40 if room else 0)):
                self.assertEqual(self.scan(path, name, jobs), expected)
                self.assertGreater(decoded, 0)
                if room or slices: self.assertLessEqual(decoded, 3*length)

    @patch.multiple(split_config, KEEP=None, GENERIC=False, COMMON={})
    def test_pak_ranges(self):
        # Each job opens the same PAK and probes an entry before reading it. Count both the
        # signature reads and the full reads, even when the volume cannot hold a mapping.
        _, name, files, jobs = next(case for case in archives() if case[0] == 'KPKA')
        # Cross multiple input buffers and revisit the same offsets under different opens.
        data = bytearray(files[name])
        for i in range(N):
            end = len(data) - i * W
            data[end - 16384:end] = random.Random(i).randbytes(16384)
        def repeated(p, r): return [j for j in jobs(p, r) for _ in range(2)]
        for small in (nup.SMALL, 1):
            with self.subTest(small=small), patch.object(nup, 'SMALL', small), tempfile.TemporaryDirectory() as folder:
                self.check_archive(Path(folder), name, {name: data}, repeated, slices=True)

    @patch.object(nup, 'SMALL', 1)
    @patch.object(nup, 'REPLAY', 8192, create=True)
    @patch.object(shader_resources, 'PDAT_SPAN', W//16)
    @patch.multiple(split_config, KEEP=None, GENERIC=False, COMMON={})
    def test_archives(self):
        # These fixtures use stored blocks only. Some readers import lz4 even then. Leave the stand-in without
        # any codec methods so a path which actually tries to use LZ4 still fails.
        try: import lz4.block
        except ModuleNotFoundError:
            lz4 = ModuleType('lz4')
            lz4.block = ModuleType('lz4.block')
            self.enterContext(patch.dict(sys.modules, {'lz4': lz4, 'lz4.block': lz4.block}))
        for kind, name, files, jobs in archives():
            with self.subTest(archive=kind), tempfile.TemporaryDirectory() as folder:
                self.check_archive(Path(folder), name, files, jobs)


if __name__ == '__main__': unittest.main()
