"""Version of the readers available to an Android shader search, for assets/pack/reader.txt."""
import hashlib
from pathlib import Path
import sys
from zipfile import ZipFile

REPO = Path(__file__).resolve().parents[2]


def version(pack, libs):
    digest = hashlib.sha256()

    def add(name, data):
        digest.update(str(name).encode() + b'\0' + hashlib.sha256(data).digest())

    # Use the actual APK inputs. ZIP dates, compression, ordering and profile notes can change without changing a reader.
    for archive in ('python.zip', 'tools.zip'):
        with ZipFile(pack / archive) as z:
            for name in sorted(z.namelist()):
                if name.endswith('/'): continue
                if archive == 'tools.zip' and not name.endswith(('.py', '.tsv', '/host_hooks.txt')): continue
                add(archive + '/' + name, z.read(name))
    for name in ('libpython3.14.so', 'libnxpack.so', 'libzbicdec.so', 'libcra.so', 'libnxaes.so'):
        add(name, (libs / name).read_bytes())
    if (libs / 'libnxfastprep.so').is_file():
        add('libnxfastprep.so', (libs / 'libnxfastprep.so').read_bytes())
    # The other decoder is built by CMake with the app. Include its sources and how the app supplies files to the search.
    for source in sorted((REPO / 'dm/third_party/ooz').iterdir()):
        if source.suffix in ('.cpp', '.h') or source.name == 'CMakeLists.txt': add(source.name, source.read_bytes())
    for group, names in [('main', ('Nup', 'DumpLayout')), ('ondevice', ('DumpCheck', 'OodleService'))]:
        for name in names:
            source = REPO / f'android/app/src/{group}/java/dev/nxnative/android/{name}.java'
            add(source.name, source.read_bytes())
    return digest.hexdigest()[:16]


if __name__ == '__main__':
    print(version(Path(sys.argv[1]), Path(sys.argv[2])))
