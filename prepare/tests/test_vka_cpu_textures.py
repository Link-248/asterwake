"""Texture storage, sampled subresources, cached descriptors and write order."""
import unittest

if __package__:
    from .vka_replay import run_texture
else:
    from vka_replay import run_texture


class CpuTextures(unittest.TestCase):
    def test_storage_the_cpu_writes_is_followed_without_a_profile_key(self):
        for nvn2 in ("0", "1"):
            with self.subTest(nvn2=nvn2):
                run_texture("storage", nvn2)

    def test_a_texture_the_game_flushes_after_its_first_use_is_followed(self):
        run_texture("flush")

    def test_view_types_and_subresource_ranges(self):
        run_texture("views")

    def test_sparse_storage_and_residency(self):
        run_texture("sparse_policy")

    def test_overlapping_region_order(self):
        run_texture("region_order")


if __name__ == "__main__":
    unittest.main()
