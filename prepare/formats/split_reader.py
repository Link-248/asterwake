"""Reader identities for search checkpoints and the packaged assets/pack/reader.txt."""
import hashlib
import os
from pathlib import Path
import sys
from zipfile import ZipFile

REPO = Path(__file__).resolve().parents[2]


def built_sources():
    """Decoders built separately from the packaged libraries."""
    for source in sorted((REPO / 'third_party/ooz').glob('*')):
        if source.suffix in ('.cpp', '.h') or source.name == 'CMakeLists.txt': yield source
    yield REPO / 'prepare/formats/cpk_crilayla.c'


def native_digest():
    """The app supplies its reader stamp. A source checkout also has native files and optional library overrides."""
    h = hashlib.sha256(os.fsencode(os.environ.get('NX_SPLIT_READER', '')))
    local = (REPO / 'prepare/formats' / name for name in ('cra_unscramble.c', 'aes_ecb.c', 'piece_lengths.c', 'lzham.c', 'lzo1x.c'))
    for path in (*built_sources(), *local):
        if path.is_file(): h.update(path.name.encode() + b'\0' + hashlib.sha256(path.read_bytes()).digest())
    for name in ('DM_CPK_LIB', 'DM_CRA_LIB', 'DM_ZBIC_LIB', 'DM_AES_LIB', 'DM_OODLE_OOZ_LIB'):
        value = os.environ.get(name)
        if not value: continue
        h.update(name.encode() + b'\0' + os.fsencode(value) + b'\0')
        if Path(value).is_file():
            with open(value, 'rb') as f: h.update(hashlib.file_digest(f, 'sha256').digest())
    return h.digest()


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
    # The other decoders are built by CMake with the app. Include their sources and how the app supplies files to the search.
    for source in built_sources(): add(source.name, source.read_bytes())
    for group, names in [('main', ('Nup', 'DumpLayout')), ('ondevice', ('DumpCheck', 'OodleService'))]:
        for name in names:
            source, = (REPO / f'app/src/{group}/java').rglob(name + '.java')
            add(source.name, source.read_bytes())
    return digest.hexdigest()[:16]


if __name__ == '__main__':
    print(version(Path(sys.argv[1]), Path(sys.argv[2])))
