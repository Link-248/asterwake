"""Read a stored RomFS in two consecutive byte volumes of one ZIP, in place."""
import functools
import io
from pathlib import Path
import re
import struct
import zipfile
import zlib

from nsp import Nsp


def need(ok, message):
    if not ok:
        raise ValueError(message)


def spans(parts, offset, size):
    """Slice (path, physical start, length) extents without joining their payloads."""
    need(offset >= 0 and size >= 0 and offset + size <= sum(n for _, _, n in parts), 'split range outside source')
    for path, start, n in parts:
        if not size:
            break
        if offset >= n:
            offset -= n
            continue
        take = min(size, n - offset)
        yield path, start + offset, take
        offset = 0
        size -= take


class Reader(io.RawIOBase):
    def __init__(self, parts):
        self.parts = tuple(parts)
        self.size = sum(n for _, _, n in self.parts)
        self.pos = 0
        self.handles = {}

    def readable(self): return True
    def seekable(self): return True
    def tell(self): return self.pos
    def __len__(self): return self.size

    def seek(self, offset, whence=0):
        self._checkClosed()
        if whence not in (0, 1, 2):
            raise ValueError('invalid whence')
        pos = (0, self.pos, self.size)[whence] + offset
        if pos < 0:
            raise OSError('negative seek')
        self.pos = pos
        return pos

    def _volume(self, path):
        if path not in self.handles:
            self.handles[path] = path.open('rb', buffering=0)
        return self.handles[path]

    def mapping_range(self):
        """Map the same open volume that supplies reads, even after replacement."""
        self._checkClosed()
        if len(self.parts) != 1 or not self.size:
            raise io.UnsupportedOperation('fileno')
        path, start, size = self.parts[0]
        return self._volume(path).fileno(), start, size

    def readinto(self, dest):
        self._checkClosed()
        if self.pos >= self.size:
            return 0
        view = memoryview(dest).cast('B')
        done = 0
        for path, start, n in spans(self.parts, self.pos, min(len(view), self.size - self.pos)):
            f = self._volume(path)
            f.seek(start)
            while n:
                got = f.readinto(view[done:done+n])
                if not got:
                    raise OSError(f'{path}: short split read')
                done += got
                self.pos += got
                n -= got
        return done

    def close(self):
        for f in self.handles.values():
            f.close()
        super().close()

    def __getitem__(self, key):
        # The PAK scanner requests byte ranges, including across two members or volumes.
        need(isinstance(key, slice) and key.step is None and 0 <= key.start <= key.stop <= self.size,
             'invalid split file range')
        self.seek(key.start)
        return self.read(key.stop - key.start)


def members(parts):
    records = {}
    with Reader(parts) as source, zipfile.ZipFile(source) as archive:
        for item in archive.infolist():
            name = item.filename.rsplit('/', 1)[-1]
            if not (name.lower().endswith('.nro') or name.lower().startswith('romfs.bin.')):
                continue
            need(name not in records and item.orig_filename == item.filename, 'ambiguous ZIP member')
            need(not item.flag_bits & 0x41 and item.compress_type == zipfile.ZIP_STORED and
                 item.file_size == item.compress_size > 0, f'{name}: need plain stored bytes')
            source.seek(item.header_offset + 6)
            flags, codec = struct.unpack('<HH', source.read(4))
            need(flags == item.flag_bits and codec == item.compress_type, f'{name}: inconsistent ZIP headers')
            with archive.open(item):  # local signature, name and overlap
                start = source.tell()
            need(start + item.file_size <= archive.start_dir, f'{name}: ZIP range')
            records[name] = (start, item.file_size, item.CRC)
    nros = [name for name in records if name.lower().endswith('.nro')]
    chunks = [f'romfs.bin.{i:02}' for i in range(len(records) - 1)]
    need(len(nros) == 1 and 1 <= len(chunks) <= 100 and set(records) == set(nros + chunks),
         'expected one NRO and consecutive romfs.bin.00, .01, ...')
    return records, nros[0], chunks


def identity(first):
    result = []
    for p in (first, first.with_suffix('.002')):
        st = p.stat()
        need(p.is_file() and st.st_size, f'{p}: expected a nonempty file')
        result.extend((st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns))
    return tuple(result)


class Tables:
    def __init__(self, source):
        self.source = source

    def read(self, offset, n):
        need(n <= 16 << 20, 'RomFS table too large')
        return self.source[offset:offset+n]


class Image:
    def __init__(self, path, stamp):
        self.path, self.stat, self.stamp = path, path.stat(), stamp
        self.parts = ((path, 0, stamp[2]), (path.with_suffix('.002'), 0, stamp[7]))
        self.records, self.nro, chunks = members(self.parts)
        self.layout = tuple(span for name in chunks for span in self.member(name))
        with Reader(self.layout) as raw:
            self.files = Nsp._romfs(Tables(raw), 0, raw.size, path.name)
        self.dirs = {'': {}}
        for name in self.files:
            parent = ''
            for part in name.split('/'):
                need(part not in ('', '.', '..') and not re.search(r'[\\\x00-\x1f]', part), 'unsafe RomFS path')
                path_key = f'{parent}/{part}' if parent else part
                need(parent not in self.files, 'file used as a directory')
                self.dirs.setdefault(parent, {})[part] = path_key
                parent = path_key
        self.nodes = {name: i for i, name in enumerate((*self.dirs, *self.files), 1)}
        self.identity = (*stamp, *(x for key in sorted(self.records) for x in self.records[key]))
        self.check()

    def check(self):
        need(identity(self.path) == self.stamp, 'ZIP volumes changed during preparation')

    def member(self, name):
        return spans(self.parts, *self.records[name][:2])

    def verify(self, name):
        crc = 0
        with Reader(self.member(name)) as raw:
            while chunk := raw.read(1 << 20):
                crc = zlib.crc32(chunk, crc)
        need(crc == self.records[name][2], f'{name}: bad payload CRC')

    def find(self, key):
        if key not in self.nodes:
            raise FileNotFoundError(key)
        return key

    def entry(self, key):
        start, size = self.files.get(key, (0, 0))
        return start, size, 0, 0, int(key in self.files), 0

    def ino(self, key): return self.nodes[key]
    def children(self, key):
        if key not in self.dirs:
            raise NotADirectoryError(key)
        return self.dirs[key].items()
    def open_raw(self, key): return Reader(spans(self.layout, *self.files[key]))


@functools.lru_cache(maxsize=2)
def mount(first, stamp):
    try:
        return Image(first, stamp)
    except (zipfile.BadZipFile, NotImplementedError, struct.error) as exc:
        raise ValueError(f'{first}: unsupported or damaged ZIP: {exc}') from exc


def load(first):
    first = Path(first).absolute()
    need(first.name.lower().endswith('.zip.001') and not re.search(r'[\\\x00-\x1f]', first.name),
         'expected the first .zip.001 volume')
    return mount(first, identity(first))


def shader_source(image, exe):
    """Bind a successful split to both ZIP volumes and both validated module images."""
    import hashlib
    digest = hashlib.sha256(repr((str(image.path.resolve()), image.identity)).encode())
    for name in ('main', 'sdk'):
        with (exe / name).open('rb') as stream:
            digest.update(hashlib.file_digest(stream, 'sha256').digest())
    image.check()
    return digest.hexdigest()
