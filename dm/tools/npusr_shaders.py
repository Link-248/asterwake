#!/usr/bin/env python3
"""Rebuilds dm/gfx/vk_android/vka_armada_npusr_spv.h from dm/gfx/vk_android/npusr/*.comp
(vka_armada_npusr.c, DM_VK_NDSR=6 on Linux) so anyone can reproduce and check the committed SPIR-V.
Target SPIR-V 1.3 (vulkan1.1) with -Os; the committed header was built with glslang 16.2.0.
  npusr_shaders.py           rebuild vka_armada_npusr_spv.h
  npusr_shaders.py --check   compile and exit 1 if the committed header differs"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile

GLSLANG_VERSION = '16.2.0'
SHADERS = [
    ('vka_ndsr_npu_pack_s2d4', 'ndsr_npu_pack_s2d4.comp', []),
    ('vka_ndsr_npu_unpack_d2s2', 'ndsr_npu_unpack_d2s2.comp', []),
    ('vka_ndsr_npu_unpack_d2s2_packed', 'ndsr_npu_unpack_d2s2.comp', ['-DNDSR_PACKED=1']),
    ('vka_ndsr_npu_unpack_d2s2_scale', 'ndsr_npu_unpack_d2s2.comp', ['-DNDSR_SCALE=1']),
    ('vka_ndsr_npu_unpack_d2s2_scale_packed', 'ndsr_npu_unpack_d2s2.comp', ['-DNDSR_SCALE=1', '-DNDSR_PACKED=1']),
]


def compile_words(glslang, src_path, defines, tmp):
    out = os.path.join(tmp, os.path.basename(src_path) + '.spv')
    cmd = [glslang, '-V', '--quiet', '-Os', '--target-env', 'vulkan1.1', '-S', 'comp', *defines, '-o', out, src_path]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f'npusr_shaders: {os.path.basename(src_path)} ({defines}): glslang failed:\n{r.stdout}{r.stderr}')
    data = open(out, 'rb').read()
    if len(data) % 4:
        sys.exit(f'npusr_shaders: {out}: size {len(data)} is not a multiple of 4')
    return struct.unpack(f'<{len(data) // 4}I', data)


def format_array(name, words):
    lines = [f'static const uint32_t {name}[] = {{']
    for i in range(0, len(words), 8):
        chunk = ', '.join(f'0x{w:08x}u' for w in words[i:i + 8])
        lines.append(f'    {chunk},')
    lines.append('};')
    return '\n'.join(lines)


def build_header(glslang, src_dir):
    parts = [
        '// Generated SPIR-V for Armada NPU spatial SR (DM_VK_NDSR=6, vka_armada_npusr.c).',
        '// Rebuilt by dm/tools/npusr_shaders.py from dm/gfx/vk_android/npusr/ndsr_npu_{pack_s2d4,unpack_d2s2}.comp.',
        '#pragma once',
        '#include <stdint.h>',
        '',
    ]
    with tempfile.TemporaryDirectory() as tmp:
        for name, rel, defines in SHADERS:
            words = compile_words(glslang, os.path.join(src_dir, rel), defines, tmp)
            parts.append(format_array(name, words))
            parts.append('')
    return '\n'.join(parts)


def main(argv=None):
    here = os.path.dirname(os.path.abspath(__file__))
    vk_dir = os.path.normpath(os.path.join(here, '..', 'gfx', 'vk_android'))
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--glslang')
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--out', default=os.path.join(vk_dir, 'vka_armada_npusr_spv.h'))
    a = ap.parse_args(argv)
    glslang = a.glslang or shutil.which('glslangValidator') or shutil.which('glslang')
    if not glslang:
        sys.exit('npusr_shaders: glslangValidator not found (--glslang PATH)')
    ver = subprocess.run([glslang, '--version'], capture_output=True, text=True).stdout
    if GLSLANG_VERSION not in ver:
        print(f'npusr_shaders: warning: glslang is not {GLSLANG_VERSION}; the words may differ from the committed ones', file=sys.stderr)
    text = build_header(glslang, os.path.join(vk_dir, 'npusr'))
    old = open(a.out, encoding='utf-8').read() if os.path.exists(a.out) else None
    if a.check:
        if old == text:
            print(f'same  {os.path.basename(a.out)}')
            return 0
        sys.exit(f'npusr_shaders: {os.path.basename(a.out)} differs from rebuilt SPIR-V (run dm/tools/npusr_shaders.py)')
    if old != text:
        with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
        print(f'wrote {os.path.basename(a.out)}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
