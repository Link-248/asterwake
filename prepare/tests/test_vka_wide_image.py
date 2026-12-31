"""Host-side storage view selection for 64-bit image atomics."""
import tempfile
import unittest

if __package__:
    from .vka_replay import run_texture
else:
    from vka_replay import run_texture


class WideImageViews(unittest.TestCase):
    def test_wide_storage_format_learning_and_usage(self):
        with tempfile.TemporaryDirectory() as cache:
            run_texture("wide", cache)
