"""A still colour stays still in FSR and GSR history when the game changes pre-exposure."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class PreExposure(unittest.TestCase):
    def test_history_follows_the_current_frame(self):
        header = (VK / "vka.h").read_text()
        fsr = (VK / "vka_fsr3.c").read_text()
        gsr = (VK / "vka_dlss.c").read_text()
        start = header.index("static inline float vka_dlss_pre(")
        pre = header[start:header.index("}", start) + 1]
        start = fsr.index("\n", fsr.index("    k.delta_time ="))
        update = fsr[start:fsr.index("    F.frame_index =", start)]
        scale = next(s for s in gsr.splitlines() if s.startswith("float vka_dlss_range("))
        colour = next(s for s in gsr.splitlines() if "const float ldr = vka_dlss_range(" in s)
        start = gsr.rindex("struct {", 0, gsr.index("} pc3 ="))
        convert = gsr[start:gsr.index("    _Static_assert", start)]
        code = r"""
#include <assert.h>
#include "gpu/nvn_obj.h"
#define VKA_ENV(name, value) (value)
""" + pre + "\n" + scale + r"""
static float gsr_history(float exposure, int full) {
    const p_dlss *o = &(p_dlss){.pre_exposure = exposure};
    int iw = 16, ih = 16, ow = 32, oh = 24, sx = 0, sy = 0;
    float mvs[2] = {1,1}, kfov = 1, rst = 0;
    struct { float vrej, vlo, vk; } T = {0};
""" + colour + "\n" + convert + r"""
    assert(pc3.motion_grid[0] == (full ? 2.0f : 0.0f));
    assert(pc3.motion_grid[1] == (full ? 1.5f : 0.0f));
    return exposure * pc3.range;
}
static float frame(float exposure, int reset) {
    static struct { float prev_pre; } F;
    struct { float delta_pre_exposure, view_space_to_meters; } k = {0};
    const p_dlss *g = &(p_dlss){.pre_exposure = exposure};
""" + update + r"""
    return k.delta_pre_exposure;
}
int main(int argc, char **argv) {
    // Same light, multiplied by 0.5, 2 and 0.5 on consecutive frames.
    if (argc > 1) {
        for (int full = 0; full <= 1; full++)
            assert(gsr_history(0.5f, full) == 0.02f && gsr_history(2, full) == 0.02f);
        return 0;
    }
    assert(frame(0.5f, 1) == 1);
    assert(0.5f * frame(2, 0) == 2);
    assert(2 * frame(0.5f, 0) == 0.5f);
    assert(frame(2, 1) == 1);
    assert(frame(2, 0) == 1);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "exposure"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", *INCLUDES, "-I", Path(__file__).resolve().parents[2] / 'runtime/nvn',
                            "-I", Path(__file__).resolve().parents[2] / 'runtime/gpu', "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            for name, args in (("FSR 3.1", []), ("GSR 2", ["gsr"])):
                with self.subTest(upscaler=name):
                    subprocess.run([exe, *args], check=True)


if __name__ == "__main__":
    unittest.main()
