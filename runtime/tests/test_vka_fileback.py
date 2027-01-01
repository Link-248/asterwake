"""Exercise the pool move and its recovery with allocation and extent failures."""
import tempfile
import unittest

from prepare.tests.vka_replay import run_replay


class FileBack(unittest.TestCase):
    def test_pool_move_requires_matching_host_pages(self):
        for page in (4096, 16384, -1):
            for kinds, settings in ((1, ()), (3, ("DM_VK_RAM_SAVER", "1")),
                                    (2, ("DM_MEM_FILEBACK", "1", "DM_MEM_FILEBACK_KINDS", "texture")),
                                    (0, ("DM_MEM_FILEBACK", "0"))):
                with self.subTest(page=page, settings=settings):
                    run_replay("fileback", str(page), str(kinds if page == 4096 else 0), *settings)

    def test_copy_over_split_pools(self):
        run_replay("fileback", "split")

    def test_overlapping_guest_copy(self):
        run_replay("fileback", "overlap")

    def test_copy_skips_untouched_pages(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_replay("fileback", "touched", cwd=tmp)

    def test_new_alias_mapping(self):
        for fault in range(8):
            with self.subTest(fault=fault), tempfile.TemporaryDirectory() as tmp:
                run_replay("fileback", "alias", str(fault), cwd=tmp)

    def test_failed_move_preserves_original_bytes(self):
        run_replay("fileback", "move")
