"""Exercise the pool move and its recovery with allocation and extent failures."""
import tempfile
import unittest

from prepare.tests.vka_replay import run_replay


class FileBack(unittest.TestCase):
    def test_pool_move_requires_matching_host_pages(self):
        """Which pools may move, by page size, switches and the device's memory (GiB)."""
        saver = "DM_VK_RAM_SAVER"
        for page in (4096, 16384, -1):
            for kinds, ram, settings in ((1, 16, ()), (1, 12, ()), (1, 8, ()), (1, 8, (saver, "0")), (3, 8, (saver, "1")), (3, 16, (saver, "2")),
                                         (2, 16, ("DM_MEM_FILEBACK", "1", "DM_MEM_FILEBACK_KINDS", "texture")),
                                         (1, 8, ("DM_MEM_FILEBACK_KINDS", "shader")), (0, 8, ("DM_MEM_FILEBACK", "0"))):
                with self.subTest(page=page, settings=settings, ram=ram):
                    run_replay("fileback", str(page), str(kinds if page == 4096 else 0), str(ram), *settings)

    def test_copy_over_split_pools(self):
        run_replay("fileback", "split")

    def test_nearly_full_storage_takes_what_fits(self):
        run_replay("fileback", "full")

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
