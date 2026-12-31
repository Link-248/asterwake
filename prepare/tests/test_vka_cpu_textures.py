"""Which textures the replay takes from guest storage, with and without the tex_dirty_upload profile key."""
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


if __name__ == "__main__":
    unittest.main()
