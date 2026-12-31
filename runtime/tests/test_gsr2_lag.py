"""GSR2 (NVN2's DLSS stand-in) on a software Vulkan driver: things that move without motion data must not drag a trail, and still pictures must keep their detail.

Needs SwiftShader (SWIFTSHADER, or the Android SDK emulator's) and a Vulkan header directory (VULKAN_INCLUDE, or the NDK's under ANDROID_NDK_HOME); skipped without them."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

HERE = Path(__file__).resolve().parent
DRIVER = Path(os.environ.get("SWIFTSHADER", Path.home() / "Library/Android/sdk/emulator/lib64/vulkan/libvk_swiftshader.dylib"))
NDK = Path(os.environ.get("ANDROID_NDK_HOME", "/nonexistent"))
HEADERS = [Path(os.environ["VULKAN_INCLUDE"])] if "VULKAN_INCLUDE" in os.environ else list(NDK.glob("toolchains/llvm/prebuilt/*/sysroot/usr/include"))
STILL, WITH_MOTION_DATA, WITHOUT_MOTION_DATA, STILL_LINES, SMALL_LIGHTS = 0, 1, 2, 3, 4
LAG = 0.7  # vka_dlss.c's clarity steps


@unittest.skipUnless(DRIVER.exists() and HEADERS, "needs SwiftShader and the Vulkan headers")
class Gsr2Lag(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = Path(cls.tmp.name) / "gsr2"
        inc = Path(cls.tmp.name) / "inc"
        inc.mkdir()
        for name in ("vulkan", "vk_video"):  # only Vulkan: the rest of an NDK sysroot would hide the host's own headers
            (inc / name).symlink_to(HEADERS[0] / name)
        subprocess.run(["clang", "-O2", *INCLUDES, f"-I{inc}", f"-I{Path(__file__).resolve().parents[2] / 'runtime/vulkan/gsr2'}", Path(__file__).resolve().parents[2] / 'runtime/vulkan/tests/test_gsr2_lag.c', "-lm", "-o", cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def error(self, scene, speed, lag=LAG):
        run = subprocess.run([self.exe, str(lag), str(scene), str(speed)], env=dict(os.environ, SWIFTSHADER=str(DRIVER)), capture_output=True, text=True, check=True)
        return float(run.stdout)

    def test_still_picture_keeps_its_detail(self):
        self.assertLess(self.error(STILL, 0), 0.0215)

    def test_lag_check_leaves_still_thin_lines_whole(self):
        self.assertLess(self.error(STILL_LINES, 0), 0.018)  # 0.015 without the check, 0.023 when it took the jitter for lag

    def test_small_bright_lights_keep_their_light(self):
        self.assertGreater(self.error(SMALL_LIGHTS, 0), 0.7)  # the share left; 0.2 while bright colours were squeezed at full scale

    def test_motion_data_is_followed(self):
        self.assertLess(self.error(WITH_MOTION_DATA, 0.7), 0.036)

    def test_movement_without_motion_data_leaves_no_trail(self):
        for speed, limit in ((0.25, 0.058), (2, 0.036), (6, 0.038)):
            with self.subTest(speed=speed):
                self.assertLess(self.error(WITHOUT_MOTION_DATA, speed), limit)

    def test_lag_check_is_what_removes_the_trail(self):
        self.assertGreater(self.error(WITHOUT_MOTION_DATA, 2, lag=0), 0.06)


if __name__ == "__main__":
    unittest.main()
