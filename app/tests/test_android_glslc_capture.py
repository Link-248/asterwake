import os
import struct
from pathlib import Path
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


ROOT = Path(__file__).resolve().parents[2]
HOST = ROOT / 'runtime'

class CaptureRecorder(unittest.TestCase):
    def test_compiler_result_is_published_by_content(self):
        source = r'''
#include "services/hle_glslc.c"
#include <assert.h>
static uint8_t result;
static uint8_t compile(void *obj) { return result; }
void *guest_sym(const char *name) { assert(!strcmp(name, "glslcCompile")); return compile; }
__thread dm_guest_local_memory dm_guest_local;
static dm_guest_span spans[4];
static int mutate;
int dm_guest_copy_checked(uint64_t addr, void *dst, size_t n, int write, const dm_guest_local_memory *t) {
    assert(!write && t->caller_sp);
    for (int i = 0; i < 4; i++)
        if (addr == spans[i].base && n <= spans[i].size) {
            memcpy(dst, (void *)addr, n);
            if (i == 3 && n == spans[i].size) {
                if (mutate == 1) ((uint8_t *)addr)[4] ^= 1;
                if (mutate == 2) ((uint32_t *)dst)[0x44 / 4] += 4;
            }
            return 0;
        }
    return -1;
}
int main(int argc, char **argv) {
    if (argc == 1) { result = 1; assert(h_glslc_Compile(NULL)); return 0; }
    uint8_t status[16] = {0};
    uint32_t blob[20] = {0x19866891};
    blob[0x44 / 4] = sizeof blob;
    const void *pair[] = {status, blob};
    const void **obj = pair;
    spans[0] = (dm_guest_span){(uintptr_t)&obj, sizeof obj};
    spans[1] = (dm_guest_span){(uintptr_t)pair, sizeof pair};
    spans[2] = (dm_guest_span){(uintptr_t)status, sizeof status};
    spans[3] = (dm_guest_span){(uintptr_t)blob, sizeof blob};
    status[12] = 1;
    assert(!h_glslc_Compile(&obj));          // failed call with stale results
    result = 1;
    status[13] = 1;
    assert(h_glslc_Compile(&obj));           // allocation error
    status[13] = 0;
    if (!strcmp(argv[1], "invalid")) {
        blob[0] = 0;
        h_glslc_Compile(&obj);
        blob[0] = 0x19866891;
        blob[0x44 / 4] = 12;
        h_glslc_Compile(&obj);
        blob[0x44 / 4] = sizeof blob + 4;
        h_glslc_Compile(&obj);
        blob[0x44 / 4] = sizeof blob;
        mutate = 2;
        h_glslc_Compile(&obj);               // header changed before snapshot
        mutate = 0;
        for (int i = 0; i < 4; i++) {
            size_t old = spans[i].size;
            spans[i].size = 0;
            h_glslc_Compile(&obj);
            spans[i].size = old;
        }
    } else {
        mutate = 1;
        assert(h_glslc_Compile(&obj));
        blob[1] = 0;
        assert(h_glslc_Compile(&obj));
    }
    if (argc > 2) {   // a program of two stages, saved once
        const void *ctl[] = {"CTL1", "CONTROL2"}, *code[] = {"code", "codecode"};
        uint32_t nctl[] = {4, 8}, ncode[] = {4, 8};
        for (int i = 0; i < 2; i++) dm_glslc_save_program(2, ctl, nctl, code, ncode);
        dm_glslc_save_program(0, ctl, nctl, code, ncode);
        dm_glslc_save_program(7, ctl, nctl, code, ncode);
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            src, exe, outputs = work / 'capture.c', work / 'capture', work / 'outputs'
            src.write_text(source)
            subprocess.run(['clang', '-Wall', '-Werror', *INCLUDES, '-I', HOST,
                            '-I', HOST / 'tests/memory_profile', src, '-o', exe], check=True)
            env = dict(os.environ)
            env.pop('DM_GLSLC_CAPTURE', None)
            subprocess.run([exe], env=env, check=True)
            env['DM_GLSLC_CAPTURE'] = str(outputs)
            subprocess.run([exe, 'invalid'], env=env, check=True)
            self.assertEqual(list(outputs.iterdir()), [])
            blob = bytearray(80)
            blob[:4] = bytes.fromhex('91688619')
            blob[0x44] = len(blob)
            h = 0xcbf29ce484222325
            for b in blob:
                h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
            expected = outputs / f'{h:016x}.glslc'
            expected.write_bytes(bytes(len(blob)))
            subprocess.run([exe, 'valid'], env=env, check=True)
            self.assertEqual(list(outputs.iterdir()), [expected])
            self.assertEqual(expected.read_bytes(), blob)
            subprocess.run([exe, 'valid', 'program'], env=env, check=True)
            program, = set(outputs.iterdir()) - {expected}
            data = program.read_bytes()
            self.assertEqual(data[:0x20], bytes.fromhex('91688619') + b'NVNP' + struct.pack('<6I', 2, 4, 4, 8, 8, 0)[:24])
            self.assertEqual(struct.unpack_from('<I', data, 0x44), (len(data),))
            self.assertEqual(data[0x48:], b'CTL1codeCONTROL2codecode')
            h = 0xcbf29ce484222325
            for b in data: h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
            self.assertEqual(program.name, f'{h:016x}.glslc')
