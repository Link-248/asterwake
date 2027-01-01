"""Shader storage ownership and geometry input variants."""
import unittest

from prepare.tests.vka_replay import run_replay, shader_sources


class ShaderModules(unittest.TestCase):
    def test_no_limit_and_one_refusal(self):
        run_replay("modules", "geometry", sources=shader_sources)

    def test_failed_static_block_releases_only_acquired_resources(self):
        run_replay("modules", "blocks", sources=shader_sources)

    def test_shader_constant_storage_has_a_single_owner(self):
        run_replay("modules", "constants", sources=shader_sources)
