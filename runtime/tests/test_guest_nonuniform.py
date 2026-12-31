# Descriptor indices that vary within a draw get NonUniform in a Vulkan game's shaders (runtime/vulkan/vka_guestnu.h): the result stays valid SPIR-V and only those are marked
import pathlib, shutil, subprocess, tempfile, unittest
INCLUDES = [f'-I{pathlib.Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start
ROOT = pathlib.Path(__file__).resolve().parents[2]
TOOLS = [shutil.which(t) for t in ('glslangValidator', 'spirv-val', 'spirv-dis', 'cc')]
VERT = '''#version 450
layout(set=0,binding=0) uniform B { vec4 m[64]; } pos[4];
layout(set=0,binding=1) buffer S { vec4 m[]; } st[2];
layout(location=0) in vec4 p; layout(location=1) in uint i;
void main() { gl_Position = p * %s; }'''
FRAG = '''#version 450
layout(set=0,binding=0) uniform sampler2D t[8]; layout(location=0) flat in int i; layout(location=0) out vec4 c;
void main() { c = texture(t[%s], vec2(0)); }'''


@unittest.skipUnless(all(TOOLS), 'needs glslang, SPIRV-Tools and a C compiler')
class GuestNonUniform(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(); cls.d = pathlib.Path(cls.tmp.name)
        subprocess.run([TOOLS[3], '-Wall', '-Werror', '-fsanitize=address,undefined', *INCLUDES, '-o', cls.d / 't', ROOT / 'runtime/vulkan/tests/t_guest_nonuniform.c'], check=True)

    @classmethod
    def tearDownClass(cls): cls.tmp.cleanup()

    def run_one(self, src, stage, env):
        (self.d / f's.{stage}').write_text(src); a, b = self.d / 'a.spv', self.d / 'b.spv'; b.unlink(missing_ok=True)
        subprocess.run([TOOLS[0], '-V', '--target-env', env, '-o', a, self.d / f's.{stage}'], check=True, capture_output=True)
        added = int(subprocess.run([self.d / 't', a, b], check=True, capture_output=True, text=True).stdout)
        if not added: return ''
        r = subprocess.run([TOOLS[1], '--target-env', env, b], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return subprocess.run([TOOLS[2], b], check=True, capture_output=True, text=True).stdout

    def test_varying_indices_are_marked(self):
        for env in 'vulkan1.0', 'vulkan1.1', 'vulkan1.2':
            for stage, src, cap in (('vert', VERT % 'pos[i >> 6].m[i & 63]', 'UniformBufferArray'), ('vert', VERT % 'st[i & 1].m[i]', 'StorageBufferArray'), ('frag', FRAG % 'i', 'SampledImageArray')):
                with self.subTest(env=env, cap=cap):
                    t = self.run_one(src, stage, env); self.assertIn(f'OpCapability {cap}NonUniformIndexing', t); self.assertIn(' NonUniform\n', t)

    def test_constant_indices_stay(self):
        self.assertEqual(self.run_one(VERT % 'pos[2].m[i & 63]', 'vert', 'vulkan1.1'), ''); self.assertEqual(self.run_one(FRAG % '3', 'frag', 'vulkan1.1'), '')


if __name__ == '__main__': unittest.main()
