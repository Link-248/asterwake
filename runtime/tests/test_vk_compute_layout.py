"""A concurrent import publishes progress only after the workers finish."""
import errno
from pathlib import Path
import struct
import sys
import tempfile
import unittest

from prepare.tests.vka_replay import HERE, VKA, run_replay, shader_sources


class ComputeImport(unittest.TestCase):
    def test_parallel_import_drains_before_checkpoint(self):
        cases = [(0, 0, mode) for mode in range(5)]
        cases += [(101, 0, 0), (104, 0, 0), (105, 0, 0), (0, 1, 0), (0, errno.ENOSPC, 0), (0, errno.ENOSPC, 4)]
        for args in cases:
            with self.subTest(args=args), tempfile.TemporaryDirectory() as folder:
                run_replay("import", "progress", *map(str, args), cwd=folder,
                           sources=(HERE / "import_driver.c", *shader_sources))


class ComputeWait(unittest.TestCase):
    def test_waits_then_skips(self):
        run_replay("compute_wait", "waits")

    def test_slow_and_stalled_workers(self):
        run_replay("compute_wait", "timing")

    def test_refused_integer_pipeline_keeps_its_type(self):
        run_replay("compute_wait", "refused")


def vectors():
    from test_split_generic import zip_nvn2
    ctl, _ = zip_nvn2('cs', 0, n=256)
    ctl = bytearray(ctl)
    struct.pack_into('<I', ctl, 0x38, 16)
    ctl[0xb5], ctl[0xba] = 16, 0x10
    code = struct.pack('<QQ', 0x794d, 0x000fea0003800000) + bytes(240)
    for x, y, z, shared in [(32, 1, 1, 0), (1, 1, 1, 0), (2, 4, 3, 33)]:
        struct.pack_into('<4I', ctl, 0x58, x, y, z, shared)
        if y > 1:
            ctl[0xa9:0xab], ctl[0xb1:0xb6], ctl[0xba:0xbc] = bytes([1, 2]), bytes([1, 2, 3, 4, 5]), bytes([0, 1])
        yield bytes(ctl), code


@unittest.skipUnless(sys.platform == 'darwin', 'needs CommonCrypto')
class ComputeLookup(unittest.TestCase):
    def test_compute_keys(self):
        sys.path.insert(0, str(HERE.parent))
        import shader_program
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'vectors'
            with path.open('wb') as out:
                for ctl, body in vectors():
                    for flag in (False, True):
                        out.write(bytes.fromhex(shader_program.skey(ctl, body, flag)))
                    out.write(ctl)
            run_replay("compute_keys", path, sources=(VKA / "vka_shlib.c",))
