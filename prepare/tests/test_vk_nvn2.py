"""NVN2 stage constants and Vulkan storage-image reductions through the offline translator."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[2] / 'prepare/shaders'
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import dmsh_ampere
import dmsh_abi as abi
import shader_job
from spv_caps import strip_unused_caps, wide_image_atomics
from spv_module import Module, OP_COPY_OBJECT, VK_STORAGE_BUFFER, VK_STORAGE_IMAGE

from vk_batch import fold_push_offsets
from vk_layout import dim_byte


XLATE = os.environ.get('DMSH_TEST_XLATE')


def inst(hi, lo):
    return struct.pack('<QQ', lo, hi)


EXIT = inst(0x000fea0003800000, 0x794d)


class StageBanks(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.work = Path(folder.name)

    def job(self, stage, code=EXIT, words=0):
        ctl = bytearray(0xd8)
        struct.pack_into('<II', ctl, 0, dmsh_ampere.CTL_MAGIC, dmsh_ampere.CTL_VERSION)
        struct.pack_into('<I', ctl, 0x38, len(code))
        ctl[0xaa] = words
        ctl[0xb3] = 3
        ctl[0xba] = 0x40
        job, _ = shader_job.job_for('k', stage, bytes(0x38) + code + ctl, self.work, {})
        job.update(ssbo_align=16, local=[32, 1, 1])
        return job

    def test_banks(self):
        for stage, bank in zip(('vs', 'hs', 'ds', 'gs', 'ps', 'ts', 'ms'), (25, 26, 27, 28, 29, 25, 26)):
            self.assertEqual(self.job(stage)['stage_bank'], bank)
        self.assertEqual(self.job('cs', words=6)['nvn2_cs'], [0, 0, 3, 64, 0, 0, 0, 24])
        self.assertEqual(shader_job.decode_ubo_tex('cp_t_cb24_40', push=True), ((21, 256), (21, 256)))
        self.assertIsNone(shader_job.decode_ubo_tex('cp_t_cb17_40', push=True))

    @unittest.skipUnless(XLATE and shutil.which('spirv-val'), 'needs offline translator and spirv-val')
    def test_push_address_with_constant_offset(self):
        # Run the Android compiler including the offline translator, reflection and final binding assignment.
        import hashlib
        folder = self.work / '0000000000000001'
        folder.mkdir()
        (folder / 'game.tsv').write_text('name\tCompute test\n')
        (folder / 'shader_pairs.tsv').touch()
        payload = inst(0x000fe20000000f00, 0x10 << 38 | 6 << 16 | 0x7a02)
        base = inst(0x000fe20000000a00, 0x20 << 38 | 4 << 16 | 0x7ab9)  # ULDC.64 UR4, push block 1
        offset = inst(0x000fe20000000f00, 1 << 54 | 8 << 38 | 2 << 16 | 0x7a02)  # MOV R2, c[1][8]
        store = inst(0x000fe20008000904, 6 << 32 | 2 << 24 | 0x7986)  # STG [UR4.64 + R2], R6
        load = inst(0x000fe20008000900, 4 << 32 | 2 << 24 | 6 << 16 | 0x7981)
        output = inst(0x000fe20000000a00, 0x30 << 38 | 8 << 16 | 0x7ab9) + inst(0x000fe20008000908, 6 << 32 | 255 << 24 | 0x7986)
        literal = inst(0x000fe20000000f00, 8 << 32 | 2 << 16 | 0x7802)
        cases = [payload + base + offset + store, base + payload + offset + store,
                 base + offset + payload + store, offset + base + load + output]
        keys = []
        with (self.work / 'cs_test.bin').open('wb') as f:
            for body in cases + [c.replace(offset, literal) for c in cases]:
                code = body + EXIT
                ctl = bytearray(0xd8)
                struct.pack_into('<II', ctl, 0, dmsh_ampere.CTL_MAGIC, dmsh_ampere.CTL_VERSION)
                struct.pack_into('<I', ctl, 0x38, len(code))
                struct.pack_into('<II', ctl, 0x40, 256, 512)
                ctl[0xa9], ctl[0xaa], ctl[0xb2], ctl[0xba] = 1, 4, 1, 0x40
                area = code.ljust(256, b'\0') + struct.pack('<III', 0, 0, 8) + bytes(244)
                keys.append(hashlib.sha256(ctl[:0x48] + area).hexdigest()[:16])
                f.write(b'BTCDBTCD' + bytes(0x20) + struct.pack('<II', len(ctl), len(area)) + bytes(8) + area + ctl)
        (folder / 'shader_map.tsv').write_text(''.join(f'cs_test.bin\t{i}\tcs\t{k}\ttest\n' for i, k in enumerate(keys)))
        (folder / 'shader_facts.tsv').write_text(''.join(k + '\t{"local":[1,1,1]}\n' for k in keys))
        env = dict(os.environ, DM_GAME=folder.name, DM_GAMES_DIR=str(self.work), DM_GAMES_FIRST='1',
                   DMSH_VK_PROCS='1', DMSH_VK_LOOSE='1', DMSH_VK_RESULTS=str(self.work / 'results'), XLATE=str(Path(XLATE).resolve()))
        r = subprocess.run([sys.executable, '-B', TOOLS / 'vk_android_build.py', '--target', 'android', self.work, self.work],
                           env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        out = next(self.work.glob('v-*'))
        shaders = json.loads((out / 'index.json').read_text())['shaders']
        for i, key in enumerate(keys[:len(cases)]):
            with self.subTest(schedule=i):
                is_load = cases[i].endswith(output)
                bindings = shaders[key]['bindings']
                pointers = [(b['kind'], b['reg'], b['off'], b['flags']) for b in bindings if b['desc'] == VK_STORAGE_BUFFER]
                expected = [(abi.KIND_SBUF_UBO, abi.PUSH_BANK - 3, abi.PUSH_SIZE, int(not is_load))]
                if is_load: expected.append((abi.KIND_SBUF, 0, 0, 1))
                self.assertCountEqual(pointers, expected)
                self.assertEqual((out / 'spv' / (key + '.spv')).read_bytes(),
                                 (out / 'spv' / (keys[i + len(cases)] + '.spv')).read_bytes())

    def test_push_offset_guards(self):
        fold = fold_push_offsets
        layout = [1, 1, 0, 0x50, 8, 0, 0, 16]
        c1 = struct.pack('<I', 0x80000008)
        mov = inst(0x000fe20000000f00, 1 << 54 | 2 << 16 | 0x7a02)
        uldc = inst(0x000fe20000000a00, 0x10 << 38 | 4 << 16 | 0x7ab9)
        stg = inst(0x000fe20008000904, 6 << 32 | 2 << 24 | 0x7986)
        code = uldc + mov + stg + EXIT
        literal = inst(0x000fe20000000f00, 0x80000008 << 32 | 2 << 16 | 0x7802)
        folded = fold(code, c1, layout)
        self.assertEqual(folded, uldc + literal + stg + EXIT)
        self.assertIs(fold(folded, c1, layout), folded)
        payload = inst(0x000fe20000000f00, 0x10 << 38 | 6 << 16 | 0x7a02)
        for body in (uldc + payload + mov, uldc + mov + payload):
            self.assertEqual(fold(body + stg, c1, layout), body.replace(mov, literal) + stg)
        clobber = inst(0x000fe20000000f00, 2 << 16 | 0x7a02)
        predicated = inst(0x000fe20000000f00, 6 << 16 | 0xfa02)
        for gap in (clobber, predicated, EXIT, payload + payload):
            changed = uldc + mov + gap + stg
            self.assertIs(fold(changed, c1, layout), changed)
        for pos, bit in ((0, 16), (0, 73), (0, 91), (0, 54), (0, 40),  # UR mismatch, width, bindless, bank, address
                         (16, 16), (16, 91), (16, 55), (16, 41), (16, 40),  # Ra, bindless, c3, bounds, raw path
                         (32, 72), (32, 76), (32, 90), (32, 91), (32, 12)):  # pair, descriptor, Ra.64, form, predicate
            with self.subTest(pos=pos, bit=bit):
                changed = bytearray(code)
                changed[pos + bit // 8] ^= 1 << (bit % 8)
                self.assertIs(fold(changed, c1, layout), changed)
        self.assertIs(fold(code, c1[:3], layout), code)
        layout[4] = 4  # its aligned extent would fit a pointer, the declared block does not
        self.assertIs(fold(code, c1, layout), code)

    def translate(self, job):
        jobs = self.work / 'jobs.json'
        jobs.write_text(json.dumps([job]))
        r = subprocess.run([XLATE, jobs, self.work], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return Module((self.work / 'k.spv').read_bytes())

    @unittest.skipUnless(XLATE, 'set DMSH_TEST_XLATE')
    def test_pixel_push_address_plus_constant(self):
        # ULDC.64 from the stage's push block and c1, then UIMAD.WIDE with a multiplier of one.
        header = bytearray(0x80)
        struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
        struct.pack_into('<I', header, 18 * 4, 0xf)
        one = inst(0x000fe20000000000, 1 << 32 | 12 << 16 | 0x7882)
        push = inst(0x000fe20000000a00, 29 << 54 | 32 << 38 | 6 << 16 | 0x7ab9)
        offset = inst(0x000fe20000000a00, 1 << 54 | 4 << 16 | 0x7ab9)
        add = inst(0x000fe2000f8e0004, 0x000000060c0472a5)
        load = inst(0x000fe20008000900, 4 << 32 | 255 << 24 | 0x7981)
        value = inst(0x000fe20000000f00, 0x11223344 << 32 | 6 << 16 | 0x7802)
        store = inst(0x000fe20008000904, 6 << 32 | 255 << 24 | 0x7986)
        for access, flags in ((load, 0), (value + store, 1)):
            with self.subTest(flags=flags):
                job = self.job('ps', header + one + push + offset + add + access + EXIT)
                job.update(c1=struct.pack('<II', 16, 0).hex(), ssbo_align=64)
                self.translate(job)
                buf, = json.loads((self.work / 'k.res.json').read_text())['sbufs']
                self.assertEqual((buf['cb_slot'], buf['cb_offset'], buf['flags']), (24, 0x520 // 4, flags))

    @unittest.skipUnless(XLATE, 'set DMSH_TEST_XLATE')
    def test_compute_push_address_plus_constant(self):
        # The second push block follows the padded first one. UIMAD.WIDE adds a c1 offset.
        one = inst(0x000fe20000000000, 1 << 32 | 12 << 16 | 0x7882)
        add = inst(0x000fe2000f8e0004, 0x000000060c0472a5)
        load = inst(0x000fe20008000900, 4 << 32 | 255 << 24 | 0x7981)
        keep = inst(0x000fe80000000800, 0xff << 24 | 0x7388)  # STS.U32 [RZ], R0
        value = inst(0x000fe20000000f00, 0x11223344 << 32 | 6 << 16 | 0x7802)
        store = inst(0x000fe20008000904, 6 << 32 | 255 << 24 | 0x7986)
        for first, words, byte, literal in ((0, 2, 0, 0), (4, 10, 32, 8), (20, 64, 248, 16)):
            address = 16 + ((first + 15) & ~15) + byte
            push = inst(0x000fe20000000a00, address << 38 | 6 << 16 | 0x7ab9)
            offset = inst(0x000fe20000000a00, 1 << 54 | literal << 38 | 4 << 16 | 0x7ab9)
            for access, flags in ((load + keep, 0), (value + store, 1)):
                with self.subTest(first=first, byte=byte, flags=flags):
                    job = self.job('cs', one + push + offset + add + access + EXIT, words)
                    job['nvn2_cs'][4] = first
                    job['nvn2_cs'][3] = 16 + ((first + 15) & ~15) + ((words * 4 + 15) & ~15) + 3 * 8
                    job.update(shared=16, c1=(bytes(literal) + struct.pack('<II', 72, 0)).hex(), ssbo_align=64)
                    self.translate(job)
                    buf, = json.loads((self.work / 'k.res.json').read_text())['sbufs']
                    self.assertEqual((buf['cb_slot'], buf['cb_offset'], buf['flags']), (24, 64 + byte // 4, flags))


    @unittest.skipUnless(XLATE, 'set DMSH_TEST_XLATE')
    def test_pixel_uldc(self):
        header = bytearray(0x80)
        struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
        struct.pack_into('<I', header, 18 * 4, 0xf)
        code = header + inst(0x000fe40000000a00, 0x0740000000047ab9) + EXIT
        self.translate(self.job('ps', code))

    @unittest.skipUnless(XLATE and shutil.which('spirv-val'), 'needs offline translator and spirv-val')
    def test_single_atomic_with_bounds_check(self):
        for op, expected in ((1, 237), (2, 239)):
            with self.subTest(op=op):
                code = inst(0x000fe2000010e000 | (2 << 9) | (op << 23), 0x60000c000400759f) + EXIT
                m = self.translate(self.job('cs', code))
                self.assertEqual(wide_image_atomics(m), 1)
                self.assertEqual(wide_image_atomics(m), 0)
                self.assertTrue({11, 12, 5016}.issubset(m.caps))
                atom, = [x for x in m.ins if x[0] & 0xffff in (237, 239)]
                self.assertEqual((atom[0] & 0xffff, m.int_type(atom[1])), (expected, (64, 0)))
                self.assertTrue(any(x[0] & 0xffff == 104 for x in m.ins))
                dim, = [r['dim'] for r in m.resources() if r['desc'] == VK_STORAGE_IMAGE]
                self.assertEqual(dim_byte(json.loads(json.dumps(dim))), 1 | 64 | 128)
                strip_unused_caps(m)
                subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', '-'], input=m.data(), check=True)

    @unittest.skipUnless(XLATE, 'set DMSH_TEST_XLATE')
    def test_only_paired_markers(self):
        base = 0x000fe2000010e000 | (2 << 23)
        def module(size):
            return self.translate(self.job('cs', inst(base | (size << 9), 0x60000c000400759f) + EXIT))
        m = module(0)
        data = m.data()
        self.assertEqual(wide_image_atomics(m), 0)
        self.assertEqual(data, m.data())
        m = module(2)
        i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff == 239)
        del m.ins[i]
        with self.assertRaisesRegex(ValueError, 'unpaired'):
            wide_image_atomics(m)
        m = module(2)
        i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff == 239)
        x = m.ins[i]
        m.ins.insert(i + 2, [4 << 16 | OP_COPY_OBJECT, x[1], m.new_id(), x[2]])
        with self.assertRaisesRegex(ValueError, 'reused'):
            wide_image_atomics(m)
