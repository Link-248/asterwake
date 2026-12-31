"""Check compute keys across the Python split, the native library and control-free capture replay."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path[:0] = [str(Path(__file__).resolve().parents[2] / 'prepare/tests')]
from test_split_generic import zip_nvn2
import shader_program
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


def vectors():
    ctl, _ = zip_nvn2('cs', 0, n=256)
    ctl = bytearray(ctl)
    struct.pack_into('<I', ctl, 0x38, 16)
    ctl[0xb5], ctl[0xba] = 16, 0x10
    code = struct.pack('<QQ', 0x794d, 0x000fea0003800000) + bytes(240)
    for x, y, z, shared in [(32, 1, 1, 0), (1, 1, 1, 0), (2, 4, 3, 33)]:
        struct.pack_into('<4I', ctl, 0x58, x, y, z, shared)
        if y > 1:
            ctl[0xa9:0xab], ctl[0xb1:0xb6], ctl[0xba:0xbc] = bytes([1, 2]), bytes([1, 2, 3, 4, 5]), bytes([0, 1])
        yield bytes(ctl), code


def source():
    code = (VK / 'vka_shader.c').read_text()
    native = code[code.index('static int local_match(const dmsh_vk_entry *e, const uint32_t dims[4]) {'):code.index('// DM_VK_LAYER_DIR=')]
    def array(b): return '{' + ','.join(map(str, b)) + '}'
    rows = []
    for ctl, body in vectors():
        key, variant = (bytes.fromhex(shader_program.skey(ctl, body, flag)) for flag in (False, True))
        rows.append('{' + ','.join([array(key), array(variant), array(ctl), str(len(ctl))]) + '}')
    return PRE + native + 'static const prog_t tests[] = {' + ',\n'.join(rows) + '};\n' + RUN


@unittest.skipUnless(sys.platform == 'darwin' and shutil.which('cc'), 'needs CommonCrypto and a C compiler')
class ComputeLookup(unittest.TestCase):
    def test_compute_keys(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'lookup.c'
            src.write_text(source())
            subprocess.run(['cc', '-std=gnu11', '-pthread', '-ffunction-sections', '-Wl,-dead_strip',
                            *INCLUDES, '-I', VK, src, VK / 'vka_shlib.c', '-o', 'lookup'], cwd=tmp, check=True)
            subprocess.run(['./lookup'], cwd=tmp, check=True)


PRE = r"""
#include "vulkan/vka_shlib.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
static void plat_sha256(const void *p, size_t n, uint8_t out[32]) { CC_SHA256(p, (CC_LONG)n, out); }
#else
extern void plat_sha256(const void *, size_t, uint8_t[32]);
#endif
enum { NVN2_CAPTURE_SIZE = 0xd8 };
typedef struct { uint8_t key[8], variant[8], ctl[NVN2_CAPTURE_SIZE]; uint32_t size; } prog_t;
typedef struct { const vka_shlib *obj; } vka_lyh;
static int vka_importing, g_lib_empty, reads;
static vka_shlib g_lib;
static vka_lyh g_ly;
static vka_lyh *vka_ly_get(vka_lyh *h) { return h->obj ? h : NULL; }
static void vka_ly_put(vka_lyh *h, vka_lyh *v) { (void)h; (void)v; }
static int lib_ready(void) { return 1; }
static int prog_key(const prog_t *p, unsigned i, uint8_t md[8]) { if (i) return 0; memcpy(md, p->key, 8); return 1; }
static const uint8_t *nvn_prog_ctl(const prog_t *p, unsigned i, uint32_t *size) {
    assert(!i); reads++; *size = p->size; return p->size ? p->ctl : NULL;
}
"""

RUN = r"""
int main(int argc, char **argv) {
    vka_shlib real = {0};
    char err[256];
    if (argc > 1) {
        assert(vka_shlib_open(&real, argv[1], NULL, NULL, NULL, err, sizeof err));
        assert(real.h->entry_count == 3);
    }
    dmsh_vk_header header = {.entry_count = 1};
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) {
        prog_t p = tests[i];
        uint32_t dims[4]; memcpy(dims, p.ctl + 0x58, sizeof dims);
        uint64_t base = vka_shlib_key(p.key), key = vka_shlib_key(p.variant);
        assert(base == vka_shlib_key(tests[0].key) && base != key);
        dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_CS, .key = key, .local = {dims[0], dims[1], dims[2]}};
        vka_shlib single = {.h = &header, .ent = &e};
        g_lib = real.h ? real : single;
        uint8_t md[8]; memcpy(md, p.key, 8);
        const dmsh_vk_entry *hit = program_entry(&p, 0, md, NULL);
        assert(hit && hit->key == key && local_match(hit, dims));
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, p.variant, 8));
        assert(!vka_capture_shader_key(&p, 1, md));
        prog_t replay = {0}; memcpy(replay.key, md, 8);
        assert(program_entry(&replay, 0, md, NULL) == hit);
        if (dims[3]) {
            prog_t aligned = p; aligned.ctl[0x64] = 48;
            assert(vka_capture_shader_key(&aligned, 0, md) && !memcmp(md, p.variant, 8));
        }
        g_lib = (vka_shlib){0}; g_lib_empty = 1;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, p.variant, 8));
        g_ly.obj = &single;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, p.variant, 8));
        e.key = base;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, p.key, 8));
        e.local[0]++;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, p.variant, 8));
        g_ly.obj = NULL; g_lib = single; g_lib_empty = 0;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, p.variant, 8));
        e.local[0]--;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, p.key, 8));
        reads = 0; e.stage = DMSH_VK_STAGE_VS;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, p.key, 8) && !reads);
        e.key = key;
        for (int j = 0; j < 5; j++) {
            prog_t bad = p;
            if (j == 0) bad.size--;
            if (j == 1) bad.ctl[0x56] = 7;
            if (j == 2) memset(bad.ctl + 0x58, 0, 4);
            if (j == 3) memset(bad.ctl + 0x64, 0xff, 4);
            memcpy(md, p.key, 8);
            assert(!program_entry(&bad, 0, md, NULL) && !memcmp(md, p.key, 8));
        }
        printf("matched %016llx local %u %u %u, replay, empty, layer, legacy, invalid\n",
               (unsigned long long)key, dims[0], dims[1], dims[2]);
    }
    if (real.h) vka_shlib_close(&real);
    return 0;
}
"""
