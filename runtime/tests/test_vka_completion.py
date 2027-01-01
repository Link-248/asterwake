"""Android replay: a fence ends with its own commit, after that commit's effects, whatever other queues wait for."""
import unittest

from prepare.tests.vka_replay import HERE, run_replay


def completion(*args):
    run_replay("completion", *args, sources=(HERE / "waits.c", HERE / "retire.c", HERE / "shutdown.c"))


class CompletionOrder(unittest.TestCase):
    def test_lost_part_preserves_pending_guest_effects(self):
        for mode in (0, 2):
            for hot in (0, 1):
                with self.subTest(mode=mode, hot=hot):
                    run_replay("loss", str(hot), str(mode), sources=(HERE / "loss_device.c",))

    def test_hang_report_identifies_the_pending_work(self):
        run_replay("submit", "report")

    def test_lost_device_exit_request(self):
        completion("shutdown")
        completion("shutdown", "lost")

    def test_loss_after_submit(self):
        run_replay("submit", "loss")

    def test_failed_replay_stops_before_later_parts(self):
        run_replay("submit", "errors")

    def test_sparse_buffer_queue_loss(self):
        completion("sparse")

    def test_overlapping_fence_waits(self):
        completion("overlap")

    def test_each_commit(self):
        completion("commits")

    def test_objects_freed_after_their_fence(self):
        completion("objects")

    def test_recover(self):
        completion("recover")

    def test_present_gate_deadline(self):
        completion("deadline")

    def test_placement(self):
        completion("affinity")

    def test_inline_retirement_waits_for_this_submission(self):
        for args in ((), ("hot",), ("hot", "worker")):
            with self.subTest(args=args):
                completion("retirement", *args)

    def test_quiet_staging(self):
        completion("scratch")

    def test_staging(self):
        for event in ("event", "parked", "learned"):
            for mode in (("1",) if event == "parked" else ("1", "2")):
                with self.subTest(event=event, mode=mode):
                    completion("staging", event, mode)
