"""Exercise reflected sampler words and descriptor selection on the host."""
from pathlib import Path
import sys
import unittest
from prepare.tests.vka_replay import VKA, run_replay

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import dmsh_abi as abi
from vk_layout import classify
from spv_module import VK_COMBINED, VK_SAMPLED_IMAGE, VK_SAMPLER, VK_UNIFORM_TEXEL


class RenderGates(unittest.TestCase):
    def test_screenshot_reports_the_present_crop_before_selecting_the_copy_region(self):
        lines = run_replay("skips", "screenshot", capture=True).splitlines()
        self.assertEqual(lines, ['[dm] [vk] ctl: present source 32x16 VkFormat 37, crop 3,2 31x15',
                                 '[dm] [vk] ctl: present source 32x16 VkFormat 44, crop 4,5 9x7'])

    def test_capture_separates_skipped_draws_and_dispatches(self):
        lines = run_replay("skips", capture=True).splitlines()
        self.assertEqual(lines, ['[dm] [vk] ctl: skips frame 127 draw refused-shader=1 compiling=2',
                                 '[dm] [vk] ctl: skips frame 127 dispatch missing-shader=1 no-pipeline=1'])

    def test_recording_and_queue_state(self):
        for case in ("widths", "rates", "ranges", "handles", "sampler", "scissor"):
            with self.subTest(case=case):
                run_replay("state", case, sources=(VKA / "vka_bind.c",))

    def test_viewport_zero_survives_unrelated_ranges(self):
        run_replay("viewport", sources=(VKA / "vka_bind.c",))

    def test_query_draw_paths_and_failure_reports(self):
        lines = run_replay("query", capture=True).splitlines()
        prefix = '[dm] [vk] GPU state TU_OQ_WFI=2 done=8176 queued=8180 last_recorded='
        self.assertEqual(lines, [
            prefix + '8177 count_direct=1 count_mesh=1 predicate=1',
            prefix + '0 count_direct=0 count_mesh=0 predicate=0',
        ])

    def test_graphics_writer_before_mesh_across_pass_split(self):
        run_replay("barriers")

    def test_mesh_look_ahead_stops_at_a_barrier_after_a_writer(self):
        run_replay("lookahead", sources=(VKA / "vka_bind.c", VKA / "vka_drawmesh.c"))

    def test_saved_fragment_pools(self):
        run_replay("prepass", sources=(VKA / "vka_bind.c",))

    def test_uniform_sampler_word(self):
        def record(desc, bank, handle):
            r = dict(name=f'fp_t_cb{bank}_{handle:08X}', desc=desc, count=2, id=1, binding=0, dim=None)
            return classify('ps', r, {}, None)
        bank, handle = 2 | 11 << 16, 2 << 28 | 8 << 14 | 0x5a
        combined = record(VK_COMBINED, bank, handle)
        separate = record(VK_SAMPLER, bank, handle)
        self.assertEqual(record(VK_SAMPLER, 2 | (abi.PUSH_BANK + 1) << 16, handle)['reg'], abi.PUSH_BANK - 3)
        self.assertEqual((combined['kind'], combined['reg'], combined['off']), (abi.KIND_TEX_C2A, 128, 0x168))
        self.assertEqual(separate['soff'], 0x168)
        self.assertEqual((combined['skind'], combined['sreg'], combined['soff'], combined['flags']),
                         (abi.KIND_SAMP_UBO, 7, 32, 16))
        self.assertEqual((separate['kind'], separate['reg'], separate['off'], separate['flags']),
                         (abi.KIND_SAMP_UBO, 7, 32, 16))
        buffer = [classify('vs', dict(name=n, desc=VK_UNIFORM_TEXEL, count=1, id=1, binding=0, dim=None), {}, None) for n in ('vp_tb_cb7_2A', f'vp_tb_cb{3 << 16 | 4}_10570004', 'vp_tb_cb2_8')]
        self.assertEqual([(e['kind'], e['reg'], e['off']) for e in buffer[:2]], [(abi.KIND_TEX_UBO, 4, 0xa8), (abi.KIND_TEX_UBO, 1, 16)])   # buffer textures whose handle the game keeps
        self.assertEqual(buffer[2]['kind'], abi.KIND_TBUF)
        for desc, b, h in [(VK_SAMPLED_IMAGE, bank, handle), (VK_COMBINED, 2, handle),
                           (VK_COMBINED, 2 | 18 << 16, handle), (VK_COMBINED, bank, handle ^ 3 << 28)]:
            self.assertEqual(record(desc, b, h)['flags'], 0)
        run_replay("state", "uniform", sources=(VKA / "vka_bind.c",))
