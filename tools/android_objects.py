#!/usr/bin/env python3
"""Compiles the general Android game host file by file, without the app build.
  android_objects.py OUT             the object files, for a look
  android_objects.py --compare REV   is the machine code of this tree the same as that of commit REV? (for changes that only move code)"""
import concurrent.futures as cf, hashlib, json, os, re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FLAGS = ('--target=aarch64-linux-android33', '-w', '-fvisibility=hidden', '-D_GNU_SOURCE', '-DDM_GENERIC_HOST=1', '-DDM_NUP_ZSTD', '-DDM_NXFORMAT', '-DNX_COOP_VENDOR=0',
         '-DNX_LSFG', '-DNX_FSR4_LITE', '-DDM_VK_GEOM_TRIAL=1', '-DDM_VK_SPARSE_GEOMETRY=1', '-DDM_RELEASE_DIAGNOSTICS_TRIAL=1',
         '-DDM_VK_HC_CHUNK_SEC=120', '-DDM_VK_HC_RETRY=1')


def tool(name):
    """The path of an NDK program"""
    ndk = os.environ.get('ANDROID_NDK_HOME')
    if not ndk:
        sdk = os.environ.get('ANDROID_HOME') or next((l.split('=', 1)[1].strip() for f in [ROOT / 'app/local.properties'] if f.exists()
                                                      for l in f.read_text().splitlines() if l.startswith('sdk.dir=')), '')
        found = sorted((Path(sdk) / 'ndk').glob('*')) if sdk else []
        if not found: sys.exit('no Android NDK: set ANDROID_HOME or ANDROID_NDK_HOME')
        ndk = os.environ['ANDROID_NDK_HOME'] = str(found[-1])   # for the other commit's copy of this script too
    return str(next(Path(ndk).glob(f'toolchains/llvm/prebuilt/*/bin/{name}')))


def sources(root):
    runtime = root / 'runtime'
    found = [f for f in runtime.glob('*/*.c') if f.parent.name != 'tests']
    for part in ('fsr4npu', 'lsfg'): found += (runtime / 'vulkan' / part).glob('*.c')
    return sorted(found + [root / 'platform/android/npu/client.c'])


def compile_host(root, out, optimise='-O2'):
    """{source path in the tree: object file}. Stops with the compiler's message when a file fails"""
    root, out = Path(root).resolve(), Path(out).resolve()
    third = root / 'third_party'
    for folder in ('generic', 'arm32', 'o'): (out / folder).mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, root / 'prepare/survey/game.py', 'generic-header', root / 'runtime/base', out / 'generic/game_profile.h'], check=True, cwd=root)
    subprocess.run([sys.executable, root / 'prepare/rewrite/arm32_thunks.py', out / 'arm32/arm32_thunks.h'], check=True, cwd=root)
    include = [out / 'generic', out / 'arm32', root / 'runtime', root, third / 'vulkan-headers/include', third / 'libvpx',
               third / 'libvpx/config', third / 'dav1d/include', third / 'stb_vorbis', third / 'eden-duo-mods', third / 'pokopia-coop', third / 'zstd']
    clang, common = tool('clang'), [optimise, *FLAGS, f'-ffile-prefix-map={root}=.', *(f'-I{p}' for p in include)]

    def one(source):
        name = source.relative_to(root).as_posix(); obj = out / 'o' / (name.replace('/', '__') + '.o')
        done = subprocess.run([clang, *common, '-c', source, '-o', obj], capture_output=True, text=True)
        return name, obj, done.stderr if done.returncode else ''
    with cf.ThreadPoolExecutor(4) as pool: made = list(pool.map(one, sources(root)))
    failed = [f'{n}: {e[:400]}' for n, _, e in made if e]
    if failed: sys.exit('\n'.join(failed))
    whole = subprocess.run([clang, common[1], '-nostdlib', '-r', '-Wl,--error-limit=0', *(o for n, o, _ in made if 'fsr4_qnn' not in n), '-o', os.devnull], capture_output=True, text=True)   # (npu/client.c stands in for fsr4_qnn.c)
    twice = sorted(set(re.findall(r'duplicate symbol: (\w+)', whole.stderr)))
    if whole.returncode: sys.exit(f'defined in more than one file: {" ".join(twice)}' if twice else whole.stderr[:2000])
    return {n: o for n, o, _ in made}


def functions(objects):
    """{(function, digest of its instructions)}: independent of the file a function is in and of where its strings lie"""
    found = set()
    for obj in objects.values():
        text = subprocess.check_output([tool('llvm-objdump'), '-d', '-r', '--no-show-raw-insn', '--no-leading-addr', obj], text=True)
        for part in re.split(r'\n(?=<)', text)[1:]:
            name, _, body = part.partition('>:\n')
            body = re.sub(r'^\s*[0-9a-f]+:\s', '', body, flags=re.M)   # a relocation's address
            body = re.sub(r'(\t\.(?:L\.str|rodata|data|bss|text|L__)[\w.]*)(?:[+-]0x[0-9a-f]+)?', '\\t(data)', body)
            body = re.sub(r'(\tadrp\t\w+, ).*', r'\1', body)            # its relocation says what it means
            body = re.sub(r'\b0x[0-9a-f]+ <', '<', body)              # a branch target's address, beside its name
            body = re.sub(r'(?<=\w)\.\d+\b(?=[+>\s])', '', body)     # the number the compiler gives a function's static variable
            found.add((re.sub(r'\.\d+$', '', name[1:]), hashlib.sha1(body.encode()).hexdigest()))
    return found


def checkout(rev, out):
    """The source of commit rev in folder out, without the titles' shader tables and the app's pictures and texts. Works for the folders of any commit"""
    out.mkdir(parents=True)
    tar = subprocess.Popen(['git', 'archive', rev], cwd=ROOT, stdout=subprocess.PIPE)
    subprocess.run(['tar', '-x', '-C', out, '--exclude', '*/shader_*.tsv', '--exclude', '*/src/main/res/*'], stdin=tar.stdout, check=True)
    return out


def compare(rev):
    with tempfile.TemporaryDirectory() as tmp:
        old = checkout(rev, Path(tmp) / 'old')
        script = old / 'tools/android_objects.py'
        tool('clang')
        before = functions(compile_host(old, Path(tmp) / 'a') if not script.exists() else json.loads(subprocess.check_output([sys.executable, script, Path(tmp) / 'a'], text=True).splitlines()[-1]))
        after = functions(compile_host(ROOT, Path(tmp) / 'b'))
    print(f'{len(after)} functions, {len(before - after)} of {rev} changed or gone, {len(after - before)} changed or new')
    for name in sorted({n for n, _ in before ^ after})[:60]: print(' ', name)
    return 1 if before ^ after else 0


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--compare': sys.exit(compare(sys.argv[2]))
    if len(sys.argv) != 2: sys.exit(__doc__)
    print(json.dumps({n: str(o) for n, o in compile_host(ROOT, sys.argv[1]).items()}))
