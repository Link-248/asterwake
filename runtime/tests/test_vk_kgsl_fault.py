"""Kernel reset reports and the driver defaults after a lost context."""
import unittest

from prepare.tests.vka_replay import VKA, run_replay


class KgslFault(unittest.TestCase):
    def test_goes_on_after_a_recovered_fault_only(self):
        run_replay("kgsl", sources=(VKA / "vka_query.c",))

    def test_page_report_uses_live_device_addresses(self):
        run_replay("kgsl", "pages", sources=(VKA / "vka_query.c",))

    def test_a_fault_on_an_adreno_8xx_turns_gpu_render_conditions_off(self):
        run_replay("present")
