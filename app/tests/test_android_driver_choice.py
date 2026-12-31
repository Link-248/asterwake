"""Exercise the same driver policy and versioned records as Prepare and Play across separate selections."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import launcher_src


@unittest.skipUnless(shutil.which("java") and shutil.which("javac"), "JDK required")
class DriverChoice(unittest.TestCase):
    def test_driver_choice(self):
        java = Path("java/dev/nxnative/android")
        main = launcher_src.APP / "main" / java
        test = launcher_src.APP / "jvmtest" / java / "DriverChoiceJvmTest.java"
        with tempfile.TemporaryDirectory() as classes, tempfile.TemporaryDirectory() as records:
            sources = [main / f"{name}.java" for name in ("Words", "Readiness", "DriverChoice")]
            subprocess.run(["javac", "-Xlint:all", "-Werror", "-d", classes, *sources, test], check=True)
            subprocess.run(["java", "-cp", classes, "dev.nxnative.android.DriverChoiceJvmTest", records], check=True)


if __name__ == "__main__":
    unittest.main()
