#!/usr/bin/env python3
"""Stage the tested archive layouts for a local Android build. Never install the input APK."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile

# Model release and runtime listed in platform/android/NOTICE.md.
MODEL_SHA = '85d43fd29b74858023ba9391edc9242235b97c7ef220498aaf0577079b17c96d'
QNN_SHA = '02fb79bc70368e86a27c4d26f54cb030f51575f18ee1cc9bd5f2fdf195b30f6c'
GENERATIONS = (68, 69, 73, 75, 79, 81, 85)


def verify(path, expected):
    digest = hashlib.sha256()
    with path.open('rb') as src:
        for chunk in iter(lambda: src.read(1024 * 1024), b''):
            digest.update(chunk)
    if digest.hexdigest() != expected:
        raise ValueError(f'Unexpected SHA-256 for {path}. See platform/android/NPU.md for supported inputs.')


def copy(archive, entry, dest):
    dest.parent.mkdir(parents=True, exist_ok=True)
    with archive.open(entry) as src, dest.open('xb') as out:
        shutil.copyfileobj(src, out)


def stage(apk, aar, output):
    if output.exists():
        raise FileExistsError(f'Choose a new output directory to avoid mixing runtimes: {output}')
    verify(apk, MODEL_SHA)
    verify(aar, QNN_SHA)
    output.parent.mkdir(exist_ok=True, parents=True)
    with TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp) / 'stage'
        with ZipFile(apk) as model, ZipFile(aar) as qnn:
            # Only model data and shaders from the APK. All native libraries come from one AAR.
            shaders = [f'{n:04}.spv' for n in (*range(11), 13)]
            for name in [*shaders, 'weights.bin', 'fsr412_lite_zc_s8.wpack', 'fsr412_lite_zc_i8.wpack']:
                rel = 'assets/fsr4/fsr412_lite/' + name
                copy(model, rel, root / rel)
            jni = 'jni/arm64-v8a/'
            for part in ['System', 'Htp', 'HtpPrepare', *(f'HtpV{n}Stub' for n in GENERATIONS)]:
                rel = jni + f'libQnn{part}.so'
                copy(qnn, rel, root / rel)
            for n in GENERATIONS:
                name = f'libQnnHtpV{n}Skel.so'
                copy(qnn, jni + name, root / 'assets/fsr4/adsp' / name)
            for name in ('LICENSE.pdf', 'NOTICE.txt'):
                copy(qnn, name, root / 'assets/notices/qnn' / name)
        if shutil.which("spirv-val"):
            generator = Path(__file__).resolve().parents[3] / 'tools/fsr4_lite_720.py'
            subprocess.run([sys.executable, generator, root / 'assets/fsr4/fsr412_lite'], check=True)
        else:
            print('Install spirv-val to include the optional 720p Lite tier.', file=sys.stderr)
        root.rename(output)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('model_apk', type=Path)
    parser.add_argument('qnn_aar', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    stage(args.model_apk, args.qnn_aar, args.output)
    print(f'-PnxFsr4Files={args.output.resolve()}/assets -PnxFsr4Jni={args.output.resolve()}/jni')
