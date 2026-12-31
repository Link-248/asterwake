#!/usr/bin/env python3
"""Build the 32-bit test program as two NSO files (kinds.c is made by kinds.py first): build.py <ld.lld> <clang> <folder of kinds.c> [thumb].
With thumb its C parts are Thumb code, in <folder>/thumb. build.py <ld.lld> <clang> <folder> dump: a game to start in the app instead (phone.c), main in Thumb code and sdk in ARM code."""
import hashlib, pathlib, struct, subprocess, sys

HERE = pathlib.Path(__file__).resolve().parent
CFLAGS = ['-target', 'armv8-none-eabihf', '-march=armv8-a', '-mfpu=neon-fp-armv8', '-mfloat-abi=hard', '-fPIC', '-fsemantic-interposition', '-O2', '-ffast-math', '-nostdinc', '-ffreestanding', '-fno-builtin', '-Wall', '-Werror']
NVN = HERE.parents[2] / 'runtime/nvn'
PT_LOAD = 1
PHONE_ID = 0x0100A32A32A32000


def nso(elf):
    phoff, = struct.unpack_from('<I', elf, 28); size, count = struct.unpack_from('<HH', elf, 42)
    loads = [p for p in (struct.unpack_from('<8I', elf, phoff + i * size) for i in range(count)) if p[0] == PT_LOAD]
    assert len(loads) == 3, loads
    head, body = bytearray(0x100), b''
    head[:4] = b'NSO0'
    for i, (_, off, addr, _, filesz, _, _, _) in enumerate(loads):
        struct.pack_into('<III', head, 0x10 + 16 * i, 0x100 + len(body), addr, filesz)
        struct.pack_into('<I', head, 0x60 + 4 * i, filesz)
        body += elf[off:off + filesz]
    struct.pack_into('<I', head, 0x3C, loads[2][5] - loads[2][4])   # bss
    head[0x40:0x50] = b'32-bit test prog'
    return bytes(head) + body


def nro(elf, name):   # the same as a module a game loads later: the image itself, its header in the first bytes of the text
    b = nso(elf); segments = [struct.unpack_from('<III', b, 0x10 + 16 * i) for i in range(3)]
    size = (segments[2][1] + segments[2][2] + 0xFFF) & ~0xFFF; image = bytearray(size)
    for off, addr, n in segments: image[addr:addr + n] = b[off:off + n]
    assert not any(image[0x10:0x80]), 'no room for the header'
    bss = (struct.unpack_from('<I', b, 0x3C)[0] + 0xFFF) & ~0xFFF
    struct.pack_into('<4sIII6II', image, 0x10, b'NRO0', 0, size, 0, 0, segments[1][1], segments[1][1], segments[2][1] - segments[1][1], segments[2][1], size - segments[2][1], bss)
    image[0x40:0x50] = name.encode().ljust(16)
    return bytes(image)


def dump(lld, clang, out):
    exefs = out / f'{PHONE_ID:016X}/base/exefs'; exefs.mkdir(parents=True, exist_ok=True); (exefs.parent / 'romfs').mkdir(exist_ok=True); (exefs.parent / 'romfs/readme.txt').write_text('32-bit test program\n')
    own = subprocess.run([clang, '-print-resource-dir'], check=True, capture_output=True, text=True).stdout.strip()
    subprocess.run([clang, '-target', 'armv8-none-eabihf', '-c', '-o', out / 'start.o', HERE / 'start.S'], check=True)
    for name, mode, parts in (('main', '-mthumb', ('main', 'threads', 'phone')), ('sdk', '-marm', ('sdk', 'phone_sdk'))):
        for p in parts: subprocess.run([clang, *CFLAGS, mode, '-isystem', f'{own}/include', '-I', pathlib.Path(__file__).resolve().parents[3] / 'runtime/gpu', '-I', NVN, '-c', '-o', out / f'{p}.o', HERE / f'{p}.c'], check=True)
        subprocess.run([lld, '-shared', '--hash-style=sysv', '-init', '_init', '-z', 'notext', '-T', HERE / 'link.ld', '-o', out / f'{name}.elf', out / 'start.o', *(out / f'{p}.o' for p in parts)], check=True)
        module = bytearray(nso((out / f'{name}.elf').read_bytes())); module[0x40:0x50] = hashlib.sha256(module).digest()[:16]; (exefs / name).write_bytes(module)
    b = bytearray(0x400); b[:4] = b'META'; b[0xC] = 0; b[0x20:0x30] = b'Arm32Test'.ljust(16, b'\0')   # flags 0: 32-bit instructions
    struct.pack_into('<IIII', b, 0x70, 0x100, 0x100, 0x200, 0x100); b[0x100:0x104] = b'ACI0'; struct.pack_into('<Q', b, 0x110, PHONE_ID); (exefs / 'main.npdm').write_bytes(b)


def main():
    if sys.argv[4:] == ['dump']: return dump(sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3]))
    lld, clang, out = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
    kinds, thumb = out / 'kinds.c', sys.argv[4:] == ['thumb']
    if thumb: out /= 'thumb'
    out.mkdir(parents=True, exist_ok=True)
    own = subprocess.run([clang, '-print-resource-dir'], check=True, capture_output=True, text=True).stdout.strip()
    flags = [*CFLAGS, '-mthumb' if thumb else '-marm', '-isystem', f'{own}/include', '-I', pathlib.Path(__file__).resolve().parents[3] / 'runtime/gpu', '-I', NVN]
    subprocess.run([clang, '-target', 'armv8-none-eabihf', '-c', '-o', out / 'start.o', HERE / 'start.S'], check=True)
    subprocess.run([clang, '-target', 'armv8-none-eabihf', '-DNRO', '-c', '-o', out / 'start_nro.o', HERE / 'start.S'], check=True)
    for name, parts in {'main': ('main', 'threads', 'kinds', 'draw'), 'sdk': ('sdk', 'movie'), 'plugin': ('plugin',)}.items():
        objects = [out / ('start_nro.o' if name == 'plugin' else 'start.o'), *(out / f'{p}.o' for p in parts)]
        for p in parts: subprocess.run([clang, *flags, '-c', '-o', out / f'{p}.o', kinds if p == 'kinds' else HERE / f'{p}.c'], check=True)
        subprocess.run([lld, '-shared', '--hash-style=sysv', '-init', '_init', '-fini', '_fini', '-z', 'notext', '-T', HERE / 'link.ld', '-o', out / f'{name}.elf', *objects], check=True)
        elf = (out / f'{name}.elf').read_bytes()
        if name != 'plugin': (out / f'{name}.nso').write_bytes(nso(elf)); continue
        image = nro(elf, name); (out / 'plugin.nro').write_bytes(image)
        (out / 'nro.tsv').write_text(f'plugin\t{hashlib.sha256(image).hexdigest()}\t{len(image)}\ttest.nrr\tplugin.nro\n')


if __name__ == '__main__': main()
