"""Build a private, separately signed Android worker from staged files. No network access."""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile
import zipfile


def run(*args):
    subprocess.run(args, check=True)


def build(stage, output):
    sdk = Path(os.environ['ANDROID_HOME'])
    tools = sdk / 'build-tools/36.0.0'
    android = sdk / 'platforms/android-36/android.jar'
    ndk = sdk / 'ndk/28.2.13676358/toolchains/llvm/prebuilt'
    clang, = ndk.glob('*/bin/aarch64-linux-android33-clang')
    here = Path(__file__).resolve().parent
    repo = here.parents[1]
    vk = repo / 'runtime/vulkan'
    assets = stage / 'assets'
    libs = stage / 'jni/arm64-v8a'
    files = {'assets/notices/NOTICE.md': repo / 'platform/android/NOTICE.md',
             'assets/notices/fsr4/LICENSE.GPL-3.0': vk / 'fsr4npu/LICENSE.GPL-3.0'}
    for name in ['qnn/LICENSE.pdf', 'qnn/NOTICE.txt', 'mlfg/SOURCE.txt',
                 'mlfg/package-30.txt', 'mlfg/FidelityFX-SDK-2.4.0.md']:
        files['assets/notices/' + name] = assets / 'notices' / name
    for arch in [73, 79, 81]:
        for step in [1, 3]:
            path = f'fsr4/v{arch}/mlfi_s{step}.bin'
            files['assets/' + path] = assets / path
    for prefix in ['', '720_']:
        for dtype in ['s8', 'i8']:
            path = f'fsr4/fsr412_lite/{prefix}fsr412_lite_zc_{dtype}.wpack'
            files['assets/' + path] = assets / path
    for name in ['System', 'Htp', 'HtpPrepare']:
        files[f'lib/arm64-v8a/libQnn{name}.so'] = libs / f'libQnn{name}.so'
    for stub in sorted(libs.glob('libQnnHtpV*Stub.so')):
        skel = stub.name.replace('Stub.so', 'Skel.so')
        files['lib/arm64-v8a/' + stub.name] = stub
        files['assets/fsr4/adsp/' + skel] = assets / 'fsr4/adsp' / skel
    for arch in [73, 79, 81]:
        if f'lib/arm64-v8a/libQnnHtpV{arch}Stub.so' not in files:
            raise ValueError('Missing graph runtime')
    for path in files.values():
        if not path.is_file() or not path.stat().st_size:
            raise ValueError(f'Missing {path}')
    if output.exists():
        raise FileExistsError(output)
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        run(clang, '-O2', '-shared', '-fPIC', '-Wall', '-Werror', '-Wno-unused-function',
            '-DNX_FSR4_NPU=1', '-DNX_SUPPORT_SERVICE', '-I', vk, '-I', repo / 'runtime',
            here / 'serve.c', vk / 'fsr4npu/fsr4_qnn.c', vk / 'vka_fsr4_qnn.c',
            '-o', d / 'libsupport.so', '-Wl,--no-undefined,-z,max-page-size=16384',
            '-landroid', '-ldl', '-llog')
        run('javac', '--release', '17', '-cp', android, '-d', d, here / 'Engine.java')
        run(tools / 'd8', '--lib', android, '--min-api', '33', '--output', d, *d.rglob('*.class'))
        run(tools / 'aapt2', 'link', '--manifest', here / 'AndroidManifest.xml',
            '-I', android, '-o', d / 'raw.apk')
        files['classes.dex'] = d / 'classes.dex'
        files['lib/arm64-v8a/libsupport.so'] = d / 'libsupport.so'
        with zipfile.ZipFile(d / 'raw.apk', 'a', compression=zipfile.ZIP_DEFLATED) as apk:
            for name, path in files.items():
                apk.write(path, name)
        run(tools / 'zipalign', '4', d / 'raw.apk', d / 'aligned.apk')
        (d / 'raw.apk').unlink()
        run(tools / 'apksigner', 'sign', '--ks', os.environ['NX_SIGN_STORE'], '--ks-key-alias',
            os.environ['NX_SIGN_ALIAS'], '--ks-pass', 'env:NX_SIGN_PASS', '--v4-signing-enabled',
            'false', '--out', output, d / 'aligned.apk')
        run(tools / 'apksigner', 'verify', '--print-certs', output)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stage', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    build(args.stage, args.output)
