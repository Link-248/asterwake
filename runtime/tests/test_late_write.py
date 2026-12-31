"""DM_VK_LATE_WRITE's bookkeeping (vka_late_write.h), run alone."""
from pathlib import Path
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


class LateWrite(unittest.TestCase):
    def test_bookkeeping(self):
        source = Path(__file__).resolve().parents[2] / 'prepare/tests/late_write.c'
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", *INCLUDES, source, "-o", Path(tmp) / "lw"], check=True)
            subprocess.run([Path(tmp) / "lw"], check=True)


if __name__ == "__main__":
    unittest.main()
