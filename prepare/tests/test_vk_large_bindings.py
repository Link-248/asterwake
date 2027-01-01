"""Synthetic shaders through a library to a one-pixel draw and a dispatch on a software Vulkan driver."""
import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from prepare.tests.vka_replay import REPO, VKA, run_replay
import versions
import shader_job
import vk_finish
import vk_publish
import vk_results
import vk_resume
import vk_state
import vk_tools
import vk_writer


def program(stage, count, texels):
    """Every input contributes to the result, in order. The last binding receives it."""
    if stage == 'vs':
        return '''#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}''', []
    prefix = 'fp' if stage == 'ps' else 'cp'
    lines = ['#version 450']
    if stage == 'cs': lines.append('layout(local_size_x=1) in;')
    body, sbufs = ['void main() { uint x = 7u;'], []
    for i in range(count):
        if texels and i < count - 1:
            name = f'{prefix}_t_cb3_{2*i:X}'
            lines.append(f'layout(set=0, binding={i}) uniform usamplerBuffer {name};')
            expr = f'texelFetch({name}, 0).x'
        else:
            name = f'{prefix}_s{i}'
            lines.append(f'layout(set=0, binding={i}, std430) buffer B{i} {{ uint v; }} {name};')
            sbufs.append(dict(binding=i, cb_slot=3, cb_offset=2*i, flags=int(i == count - 1)))
            expr = f'{name}.v'
        if i < count - 1: body.append(f'x = x * 33u + {expr};')
        else: body.append(f'{expr} = x; }}')
    return '\n'.join(lines + body), sbufs


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs glslang and SPIRV-Tools')
class LargeBindings(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch.dict(os.environ, DMSH_VK_RAW='0', DMSH_VK_REQUIRE_ALL='1', DMSH_VK_PARTIAL='1', DMSH_VK_KEEP='1'))
        self.enterContext(patch.object(vk_results, 'ZSTD_LEVEL', 1, create=True))
        self.validate = vk_tools.spirv_validator(shutil.which('spirv-val'))
        self.enterContext(patch.object(vk_tools, 'VALIDATE', self.validate, create=True))
        self.enterContext(patch.multiple(vk_finish, create=True, DUAL_WANT=set(), MESH_PRIM={}, MESH_SHARED={}, PAIRS={}, PS_INPUTS={}))
        self.enterContext(patch.multiple(vk_writer, create=True, GAME=SimpleNamespace(id='0' * 16), INPUTS='a' * 12,
                                         VKV=versions.SHADERS, out=str(self.root), stage=lambda *args: None))

    def translate(self, index, stage, count, texels=False):
        key = f'{index:016x}'
        source, sbufs = program(stage, count, texels)
        ext = {'vs': 'vert', 'ps': 'frag', 'cs': 'comp'}[stage]
        glsl = self.root / f'{key}.{ext}'
        glsl.write_text(source)
        subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', glsl, '-o', self.root / (key + '.spv')],
                       check=True, stdout=subprocess.PIPE)
        (self.root / (key + '.res.json')).write_text(json.dumps(dict(sbufs=sbufs, notes=[])))
        result = self.finish(key, count, dict(stage=stage, attr={}), b'')
        self.assertTrue(all(r['reg'] == 0 and r['off'] == i * 8 for i, r in enumerate(result[3][0]['bindings'])))
        return result

    def stores(self, index, stage, count):
        """Ampere. Write a different float to each storage texel buffer. The two remaining bindings are the support and c0 buffers."""
        from test_dmsh_ampere_bindless import pixel_header
        from test_dmsh_ampere_image_rules import mov32
        from test_vk_slot_images import ENTRY, EXIT, direct, image_program, store
        key = f'{index:016x}'
        code = (pixel_header() if stage == 'ps' else b'') + ENTRY
        code += b''.join(direct(12, i * 8) + mov32(4, 0x3f800000 + i) + store(1) for i in range(count - 2))
        job, c1 = shader_job.job_for(key, stage, image_program(code + EXIT), str(self.root), {})
        job.update(ssbo_align=64, local=[1, 1, 1])
        path = self.root / 'job.json'
        path.write_text(json.dumps([job]))
        run = subprocess.run([os.environ['DMSH_TEST_XLATE'], path, self.root], capture_output=True, text=True)
        self.assertTrue((self.root / (key + '.spv')).is_file(), run.stdout + run.stderr)
        return self.finish(key, count, job, c1)

    def finish(self, key, count, job, c1):
        with patch.multiple(vk_finish, create=True, loc={key: ('synthetic', 0)}, pc_of={key: 0}):
            status, error, payload = vk_finish.finish(key, self.root, job, c1)
        self.assertEqual((status, error), ('ok', ''))
        records = payload[0]['bindings']
        self.assertEqual(len(records), count)
        self.assertEqual(len({r['binding'] for r in records}), count)
        self.assertTrue(all(not r['set'] for r in records))
        return key, status, error, payload

    def update_library(self, results):
        # Same version before and after. Prepare stages the new library beside the one the game can still use.
        old = self.root / 'previous'
        old.mkdir()
        keys = [r[0] for r in results]
        stages = {k: payload[0]['stage'] for k, _, _, payload in results}
        settings = dict(GAME=vk_writer.GAME, INPUTS=vk_writer.INPUTS, VKV=vk_writer.VKV, RES=str(self.root),
                        VAL_ID='val', RAW=False, STAGE_OF=stages, _split_scope=None, out=str(self.root))
        job = dict(**settings, keys=keys, NJ=1, want=set())
        def noop(*args): pass
        with patch.multiple(vk_results, create=True, **settings), patch.multiple(vk_publish, create=True, **job, stage=noop,
                progress=noop, report_failures=noop), patch.multiple(vk_state, create=True, **job, PAIRS={}, cache_root=str(self.root)), \
                patch.object(vk_resume, 'stage', noop), patch.dict(os.environ, DMSH_VK_DELTA_FROM=str(old)), contextlib.redirect_stdout(io.StringIO()):
            failed = [(k, 'reflection failed', 'more than 64 bindings in one stage', None) for k in keys[1:]]
            with patch.object(vk_writer, 'out', str(old)), patch.object(vk_publish, 'out', str(old)):
                missing, receipts = vk_publish.publish([results[0], *failed], set(), None, False, None, False, (), None)
            self.assertEqual(missing, set(keys[1:]))
            self.assertEqual(len((old / 'failed.tsv').read_text().splitlines()), len(missing))
            heads, reused, _, _ = vk_resume.resume(receipts, None, None)
            self.assertEqual(set(heads), {keys[0]})
            self.assertEqual(reused, set(heads))
            recovered = [vk_results.read_result(keys[0]), *results[1:]]
            missing, hashes = vk_publish.publish(recovered, reused, None, False, None, False, (), None)
            self.assertFalse(missing or (self.root / 'failed.tsv').exists())
            self.assertEqual(set(hashes), set(keys))
            self.assertEqual(hashes[keys[0]], receipts[keys[0]])

    def test_library(self):
        results = [self.translate(1, 'vs', 0), self.translate(2, 'ps', 70), self.translate(3, 'cs', 100),
                   self.translate(4, 'cs', 70, texels=True), self.translate(5, 'cs', 258, texels=True)]
        if os.environ.get('DMSH_TEST_XLATE'):
            results.extend((self.stores(6, 'ps', 70), self.stores(7, 'cs', 100)))
        self.update_library(results)
        path = self.root / 'dmsh_vk.lib'
        self.assertEqual(vk_writer.check_library(path, self.validate, 1), [])
        if os.environ.get('SWIFTSHADER'):
            run_replay('large_bindings', path, sources=(VKA / 'vka_bind.c', VKA / 'vka_shlib.c', REPO / 'third_party/zstd/zstddeclib.c'))
