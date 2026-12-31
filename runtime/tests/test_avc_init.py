"""Call all video decoder initializers according to their exported argument lists."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

ROOT = Path(__file__).resolve().parents[2]
HEADER = r"""
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
typedef struct mavc mavc;
typedef void AMediaCodec;
#include "media/av_android.h"
#define QMAX 16
#define LOG(...) ((void)0)
void mavc_avcc(mavc *, const uint8_t *, size_t);
typedef uint32_t Result;
enum { CV_H264, CV_AV1, CV_VP8, CV_VP9 };
"""
RECEIVER = r"""
static uint8_t record[] = {1,0x42,0,0x1e,0xff,0xe1,0,4,0x67,0x42,0,0x1e,1,0,2,0x68,0xc0};
static int calls, target, want_codec, configured;
static const char *want_route;
static Result cv_dec_init(const char *route, void *t, int codec, uint16_t w, uint16_t h, uint32_t in,
                          uint32_t out, const void *csd, uint64_t csd_n) {
    calls++;
    if (strcmp(route, want_route)) return 5;
    if (t != &target || codec != want_codec || w != 1280 || h != 720 || in != 3 || out != 4) return 1;
    if (!configured) return (!csd && !csd_n) ? 42 : 2;
    if (csd != record || csd_n != sizeof record) return 3;
    mavc a = {0};
    mavc_param_sets(&a, csd, csd_n);
    return a.nal_width == 4 && a.nsps == 4 && !memcmp(a.sps, record+8, 4) &&
           a.npps == 2 && !memcmp(a.pps, record+15, 2) ? 42 : 4;
}
#define CHECK(codec, cfg, expr) do { want_codec = codec; configured = cfg; calls = 0; \
    Result rc = (expr); if (rc != 42 || calls != 1) { \
    fprintf(stderr, "%s -> %u, calls %d\n", #expr, rc, calls); failures++; } } while (0)
"""

def initializers(source):
    # Expand the same family registrations as the host, retaining only public init handlers.
    section = source[source.index("#define CV_FAMILY("):source.index('HLE_FORCE("_ZN2nn5codec36GetH264DecoderOutputBufferProperties')]
    stub = "#define HLE_FORCE(sym,why,ret,fn,...) ENTRY sym static ret fn(__VA_ARGS__)\n"
    expanded = subprocess.check_output(["clang", "-E", "-P", "-x", "c", "-"],
                                       input=stub+section, text=True)
    return re.findall(r'ENTRY "([^"]*Initialize[^"]*)" (static Result (\w+)\([^)]*\)\s*\{[^{}]*\})', expanded)


class TestDecoderInit(unittest.TestCase):
    def test_configuration(self):
        avc = (ROOT / 'runtime/media/movie_avc_android.c').read_text()
        parser = avc[avc.index("struct mavc {"):avc.index("mavc *mavc_new(")]
        parser += avc[avc.index("static void keep_ps("):avc.index("static int open_codec(")]
        methods = initializers((ROOT / 'runtime/media/hle_codec_video.c').read_text())
        self.assertEqual(len({symbol for symbol, _, _ in methods}), 21)
        cases = []
        for symbol, _, name in methods:
            codec, form = re.search(r"Initialize(H264|Av1|Vp8|Vp9)Decoder.*?DecoderTypeE(Pvmm|mm|m)ttj", symbol).groups()
            args = "&target, " + {"Pvmm": "&target,4096,512", "mm": "512,4096", "m": "512"}[form]
            args += ",1280,720,2,3,4"
            if "VideoDecoderOutputMode" in symbol:
                args += ",5"
            self.assertEqual(symbol.endswith("PKvm"), codec == "H264")
            for cfg in range(2 if codec == "H264" else 1):
                extra = (",record,sizeof record" if cfg else ",NULL,0") if codec == "H264" else ""
                cases.append(f'want_route = "{name}"; CHECK(CV_{codec.upper()}, {cfg}, {name}({args}{extra}));')
        self.assertEqual(len(cases), 27)
        unit = HEADER + parser + RECEIVER + "\n".join(method for _, method, _ in methods)
        unit += "\nint main(void) { int failures = 0;\n" + "\n".join(cases) + "\nreturn failures; }\n"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "init"
            subprocess.run(["clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", *INCLUDES, "-I", ROOT / 'runtime',
                            "-x", "c", "-", "-o", exe], input=unit, text=True, check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
