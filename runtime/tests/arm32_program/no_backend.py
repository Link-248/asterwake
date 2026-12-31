#!/usr/bin/env python3
"""The drawing side the graphics layer asks for, doing nothing and answering 0, for a test that only records: no_backend.py <folder with the layer's objects>."""
import pathlib, re, subprocess, sys

folder = pathlib.Path(sys.argv[1])
names = lambda flags: set(re.findall(r'^_\w+$', subprocess.run(['nm', flags, *sorted(folder.glob('*.o'))], check=True, capture_output=True, text=True).stdout, re.M))
missing = [n for n in sorted(names('-gju') - names('-gjU')) if re.match(r'_(mtl_|nvn_cap_|dm_cheats_present|dm_guest_frame_tick|front_screen_max_fps)', n)]
(folder / 'no_backend.s').write_text(''.join(f'.globl {n}\n.p2align 2\n{n}: mov x0, xzr\n ret\n' for n in missing))
