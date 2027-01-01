"""Wrapped Vulkan objects keep the same allocator through deferred destruction."""
import unittest

from prepare.tests.vka_replay import run_replay


class GuestAllocation(unittest.TestCase):
    def test_create_and_destroy_use_the_same_heap(self):
        run_replay("guest")
