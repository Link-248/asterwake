"""Replay output, texture and command state with the host test driver."""
import unittest

from vka_replay import VKA, run_replay, texture_sources


class OutputBindings(unittest.TestCase):
    def test_texture_trace_reports_each_view_result_once(self):
        lines = run_replay("placeholder", "peek", sources=(VKA.parent / "gpu/nvn_tex.c",), capture=True)
        self.assertEqual([line.split(" view ")[-1] for line in lines.splitlines()], ["made: slot 1", "none: slot 1"])

    def test_unbound_numeric_classes_without_learned_formats(self):
        run_replay("placeholder", sources=(VKA.parent / "gpu/nvn_tex.c",))

    def test_aliases_share_storage_and_keep_their_own_views(self):
        run_replay("texture_aliases", sources=texture_sources)

    def test_sparse_fragment_outputs(self):
        run_replay("outputs")

    def test_draw_decisions(self):
        run_replay('draw_rules')

    def test_instance_run_and_later_list(self):
        run_replay('draw_runs')

    def test_cpu_rewrites_a_handle_between_recording_and_replay(self):
        run_replay("state", sources=(VKA / "vka_bind.c",))
