"""Read-only paths inside DMROMFS1 images and NUP files, without extracting their contents.

Readers opt into Path/open/os/mmap here; the real filesystem is untouched. A path
like /game/RomFS.img/Data/archive is a bounded view of that image entry, and one like
/games/game.nup:update/458752/romfs/Data/archive a file of that NUP package (nup.py,
platform/android/NUP.md). Ordinary paths retain their normal behavior, including writes to
generated outputs.
"""
import builtins
from contextlib import nullcontext
import errno
import fnmatch
import functools
import hashlib
import io
import json
import mmap as _mmap
import os as _os
from pathlib import Path
import shutil
import stat as _stat
import struct
import sys
import tempfile
import weakref
from types import SimpleNamespace
import nup as _nup
from typing import TYPE_CHECKING

HEAD = struct.Struct('<8sQQQ')
ENT = struct.Struct('<QQIHBB')
MAGIC = b'DMROMFS1'


class Image:
    def __init__(self, path):
        self.path = _os.path.abspath(path)
        self.stat = _os.stat(self.path)
        with builtins.open(self.path, 'rb') as f:
            head = f.read(HEAD.size)
            if len(head) < HEAD.size: raise ValueError(f'invalid RomFS image header: {path}')
            magic, off, size, count = HEAD.unpack(head)
            if magic != MAGIC or not 0 < count <= 0xffffffff or off < HEAD.size or off > self.stat.st_size or size != self.stat.st_size - off or count > size // ENT.size:
                raise ValueError(f'invalid RomFS image header: {path}')
            f.seek(off); self.index = f.read(size)
        if len(self.index) != size: raise ValueError(f'incomplete RomFS image: {path}')
        self.count, self.pool = count, count * ENT.size
        next_child = 1
        for k in range(count):
            a, b, no, nl, t, flags = self.entry(k)
            if no + nl > size - self.pool or t > 1 or flags > t or (k == 0 and (t or nl)):   # flags: 1 on a damaged file (romfs_image.py), 0 otherwise
                raise ValueError(f'invalid RomFS image entry {k}: {path}')
            name = self.name(k)
            if k and (not nl or nl > 0x300 or b'\0' in name or b'/' in name or name in (b'.', b'..')):
                raise ValueError(f'invalid RomFS image name: {path}')
            if t:
                if a < HEAD.size or a > off or b > off - a: raise ValueError(f'invalid RomFS image file range: {path}')
            else:
                if a != next_child or a <= k or a > count or b > count - a: raise ValueError(f'invalid RomFS image tree: {path}')
                next_child += b
        if next_child != count: raise ValueError(f'unreachable RomFS image entries: {path}')
        for k in range(count):
            a, b, _, _, t, _ = self.entry(k)
            if not t and any(self.name(j - 1) >= self.name(j) for j in range(a + 1, a + b)):
                raise ValueError(f'unsorted or duplicate RomFS image names: {path}')

    def entry(self, k): return ENT.unpack_from(self.index, k * ENT.size)
    def name(self, k):
        _, _, no, nl, _, _ = self.entry(k)
        return self.index[self.pool + no:self.pool + no + nl]

    def find(self, relative):
        k = 0
        for part in relative.split('/'):
            if not part or part == '.': continue
            a, b, _, _, t, _ = self.entry(k)
            if t: raise NotADirectoryError(relative)
            lo, hi, wanted = a, a + b, _os.fsencode(part)
            while lo < hi:
                mid = (lo + hi) // 2
                if self.name(mid) < wanted: lo = mid + 1
                else: hi = mid
            if lo == a + b or self.name(lo) != wanted: raise FileNotFoundError(relative)
            k = lo
        return k

    def children(self, k):
        a, b, _, _, t, _ = self.entry(k)
        if t: raise NotADirectoryError(self.path)
        return [(_os.fsdecode(self.name(j)), j) for j in range(a, a + b)]

    def open_raw(self, k): return _File(self, k)
    def ino(self, k): return k + 1


class _NupView:
    """A node of a NUP file (nup.py) as an Image: find, entry (only the size and the type are used), children, open_raw"""
    def __init__(self, nup, top): self.nup, self.top, self.path, self.stat = nup, top, nup.path, nup.stat
    def find(self, relative): return self.nup.find(relative, self.top)
    def entry(self, k):
        d = self.nup.is_dir(k)
        return 0, 0 if d else self.nup.file_size(k), 0, 0, 0 if d else 1, 0
    def children(self, k): return self.nup.children(k)
    def open_raw(self, k): return self.nup.open(k, _fd_ranges)
    def ino(self, k): return k + 1 if isinstance(k, int) else 0


@functools.lru_cache(maxsize=8)
def _image(path, identity): return Image(path) if is_image(path) else None


def is_image(path):
    try:
        with builtins.open(path, 'rb') as f: return f.read(8) == MAGIC
    except (OSError, TypeError): return False


def _resolve(path):
    p = _os.path.abspath(_os.fsdecode(path))
    if '.nup:' in p or '.nsp:' in p:
        found = _nup.resolve(p)
        if found: return _NupView(*found), ''
    parts = p.replace(_os.sep, '/').split('/') if _os.sep != '/' else p.split('/')   # Windows: abspath gives '\\'; the image is opened as 'C:/…/RomFS.img'
    for i, part in enumerate(parts):
        if part.lower().endswith('.zip.001') and parts[i+1:i+2] == ['romfs']:
            first = Path('/'.join(parts[:i + 1]))
            if first.is_file():
                import split_romfs
                return split_romfs.load(first), '/'.join(parts[i+2:])
        if not part.endswith('.img'): continue
        image = '/'.join(parts[:i + 1])
        try: st = _os.stat(image)
        except OSError: continue
        if not _stat.S_ISREG(st.st_mode): continue
        loaded = _image(image, (st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns))
        if loaded is not None: return loaded, '/'.join(parts[i + 1:])
    return None


def source(extraction):
    image = Path(extraction) / 'RomFS.img'
    return Path(image if image.is_file() else Path(extraction) / 'RomFS')


_fd_ranges = {}


class _File(io.RawIOBase):
    def __init__(self, image, k):
        self.fd = _os.open(image.path, _nup.O_RDONLY)   # O_BINARY on Windows (nup.py)
        self.start, self.length = image.entry(k)[:2]
        self.pos = 0
        _fd_ranges[self.fd] = (self.start, self.length)
    def readable(self): return True
    def seekable(self): return True
    def fileno(self): return self.fd
    def tell(self): return self.pos
    def seek(self, offset, whence=0):
        pos = offset + (self.pos if whence == 1 else self.length if whence == 2 else 0)
        if whence not in (0, 1, 2) or pos < 0: raise ValueError('invalid seek')
        self.pos = pos; return pos
    def readinto(self, buffer):
        size = min(len(buffer), max(0, self.length - self.pos))
        data = _nup.pread(self.fd, size, self.start + self.pos)
        buffer[:len(data)] = data; self.pos += len(data)
        return len(data)
    def close(self):
        if not self.closed:
            _fd_ranges.pop(self.fd, None); _os.close(self.fd)
        super().close()


# Type checkers see the builtin's overloads, so a reader's open(..., 'rb').read() stays bytes and 'r' stays str.
if TYPE_CHECKING:
    from builtins import open
else:
    def open(file, mode='r', buffering=-1, encoding=None, errors=None, newline=None, **kwargs):
        resolved = _resolve(file) if not isinstance(file, int) else None
        if not resolved: return builtins.open(file, mode, buffering, encoding, errors, newline, **kwargs)
        if mode not in ('r', 'rb', 'rt'): raise OSError(errno.EROFS, 'RomFS images and NUP files are read-only', file)
        image, relative = resolved; k = image.find(relative)
        if not image.entry(k)[4]: raise IsADirectoryError(file)
        raw = image.open_raw(k)
        if buffering == 0 and 'b' in mode: return raw
        reader = io.BufferedReader(raw, io.DEFAULT_BUFFER_SIZE if buffering < 0 else buffering or io.DEFAULT_BUFFER_SIZE)
        return reader if 'b' in mode else io.TextIOWrapper(reader, encoding=encoding, errors=errors, newline=newline)


def stat(path, **kwargs):
    resolved = _resolve(path)
    if not resolved: return _os.stat(path, **kwargs)
    image, relative = resolved
    return _entry_stat(image, image.find(relative))


def refresh_mounts():
    # Some document providers report the same stat after replacing the package.
    # Reopen its directory and per-member digests for each Prepare.
    _image.cache_clear()
    _nup._open.cache_clear()
    _nup.look_again()
    if 'split_romfs' in sys.modules:
        sys.modules['split_romfs'].mount.cache_clear()


def file_identity(path):
    """Resume identity for a physical file or a member of an image / picked package."""
    resolved = _resolve(path)
    st = resolved[0].stat if resolved else _os.stat(path)
    identity = (st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns)
    if resolved:
        image, relative = resolved
        node = image.find(relative)
        if hasattr(image, 'identity'):
            return (*image.identity, relative, *image.entry(node)[:2])
        if isinstance(image, _NupView) and not image.nup.synthetic:
            return (*identity, image.nup.record(node)[3].hex())
        identity += (image.ino(node), image.entry(node)[1])
    if st.st_ino and st.st_ctime_ns % 1_000_000_000 and _os.name != 'nt': return identity
    with open(path, 'rb') as f: return (*identity, hashlib.file_digest(f, 'sha256').hexdigest())


def content_identity(path):
    """What stays the same while a file's bytes do: in a .nup the SHA-256 its record has, so another version of the game that keeps the file keeps this; else file_identity"""
    resolved = _resolve(path)
    if resolved and isinstance(resolved[0], _NupView) and not resolved[0].nup.synthetic:
        size, _, _, sha, _ = resolved[0].nup.record(resolved[0].find(resolved[1]))
        return size, sha
    return file_identity(path)


# The first bytes of a package's files, kept between the steps of a Prepare (DM_PREPARE_HEADS=<file>): the survey reads them of every file, and the split asked for
# them again. Only for a .nup, whose table of contents says in one look that no file changed.
def _package(root):
    resolved = _resolve(root)
    if not resolved or not isinstance(resolved[0], _NupView): return None
    n = resolved[0].nup; st = n.stat
    return [_os.fspath(root), hashlib.sha256(n.toc).hexdigest(), st.st_size, st.st_mtime_ns]


def saved_heads(root=None):
    """(root, {path in it: [size, first 32 bytes in hex]}) of the package last saved, when it is still the same (and root's); None otherwise"""
    file = _os.environ.get('DM_PREPARE_HEADS')
    if not file: return None
    try:
        with builtins.open(file, encoding='ascii') as f: package, heads = json.load(f)
        if root is not None and package[0] != _os.fspath(root) or package != _package(package[0]): return None
        return package[0], heads
    except (OSError, ValueError, LookupError, TypeError): return None   # none yet, a cut file, a package gone: they are read again


def save_heads(root, heads):
    file = _os.environ.get('DM_PREPARE_HEADS')
    if not file or not (package := _package(root)): return
    try:
        _os.makedirs(_os.path.dirname(file), exist_ok=True)
        with builtins.open(file + '.tmp', 'w', encoding='ascii') as f: json.dump([package, heads], f, separators=(',', ':'))
        _os.replace(file + '.tmp', file)
    except OSError as e: print(f'prepare: the first bytes of the files are not kept: {e}', flush=True)


def _entry_stat(image, k):
    _, b, _, _, t, _ = image.entry(k); s = image.stat
    return SimpleNamespace(st_mode=(_stat.S_IFREG | 0o444) if t else (_stat.S_IFDIR | 0o555), st_size=b if t else 0,
                           st_ino=image.ino(k), st_dev=s.st_dev, st_mtime=s.st_mtime, st_mtime_ns=s.st_mtime_ns,
                           st_ctime=s.st_ctime, st_ctime_ns=s.st_ctime_ns, st_atime=s.st_atime, st_atime_ns=s.st_atime_ns)


def exists(path):
    try: stat(path); return True
    except OSError: return False
def isdir(path):
    try: return _stat.S_ISDIR(stat(path).st_mode)
    except OSError: return False
def isfile(path):
    try: return _stat.S_ISREG(stat(path).st_mode)
    except OSError: return False


class _Entry:   # an image entry as the scan that listed it found it: its type, size and inode come from that image's index, not from the path resolved again
    def __init__(self, parent, name, image, k): self.name, self.path, self._image, self._k = name, _os.path.join(parent, name), image, k
    def stat(self, **kwargs): return _entry_stat(self._image, self._k)
    def is_dir(self, **kwargs): return not self._image.entry(self._k)[4]
    def is_file(self, **kwargs): return bool(self._image.entry(self._k)[4])
    def is_symlink(self): return False
    def inode(self): return self._image.ino(self._k)
    def __fspath__(self): return self.path


class _Scan:
    def __init__(self, entries): self.entries = iter(entries)
    def __iter__(self): return self
    def __next__(self): return next(self.entries)
    def __enter__(self): return self
    def __exit__(self, *args): self.close()
    def close(self): pass


def scandir(path):
    resolved = _resolve(path)
    if not resolved: return _os.scandir(path)
    image, relative = resolved
    return _Scan(_Entry(path, name, image, k) for name, k in image.children(image.find(relative)))


def walk(top, topdown=True, onerror=None, followlinks=False):
    if not _resolve(top):
        yield from _os.walk(top, topdown=topdown, onerror=onerror, followlinks=followlinks); return
    def visit(path):
        try:
            dirs, files = [], []
            with scandir(path) as entries:
                for e in entries: (dirs if e.is_dir() else files).append(e.name)
        except OSError as error:
            if onerror: onerror(error)
            return
        if topdown: yield str(path), dirs, files
        for name in dirs: yield from visit(_os.path.join(path, name))
        if not topdown: yield str(path), dirs, files
    yield from visit(top)


class Path(type(Path())):
    def stat(self, **kwargs): return stat(self, **kwargs)
    def exists(self, **kwargs): return exists(self)
    def is_dir(self, **kwargs): return isdir(self)
    def is_file(self, **kwargs): return isfile(self)
    def read_bytes(self):
        with self.open('rb') as f: return f.read()
    def read_text(self, encoding=None, errors=None, newline=None):
        with self.open('r', encoding=encoding, errors=errors, newline=newline) as f: return f.read()
    def open(self, mode='r', buffering=-1, encoding=None, errors=None, newline=None):
        return open(self, mode, buffering, encoding, errors, newline)
    def iterdir(self):
        with scandir(self) as entries:
            for e in entries: yield self / e.name
    def glob(self, pattern, **kwargs):
        if not _resolve(self): yield from super().glob(pattern, **kwargs); return
        if '/' not in pattern:
            yield from (p for p in self.iterdir() if fnmatch.fnmatchcase(p.name, pattern)); return
        for directory, dirs, files in walk(self):
            for name in dirs + files:
                p = Path(directory) / name; rel = p.relative_to(self).as_posix()
                if fnmatch.fnmatchcase(rel, pattern) or (pattern.startswith('**/') and fnmatch.fnmatchcase(rel, pattern[3:])): yield p
    def rglob(self, pattern, **kwargs):
        if not _resolve(self): yield from super().rglob(pattern, **kwargs); return
        yield from self.glob('**/' + str(pattern))


class _PathOps:
    exists = staticmethod(exists); isdir = staticmethod(isdir); isfile = staticmethod(isfile)
    getsize = staticmethod(lambda path: stat(path).st_size)
    def __getattr__(self, name): return getattr(_os.path, name)
class _OS:
    path = _PathOps()
    stat = staticmethod(stat); scandir = staticmethod(scandir); walk = staticmethod(walk)
    @staticmethod
    def listdir(path):
        with scandir(path) as entries: return [e.name for e in entries]
    def __getattr__(self, name): return getattr(_os, name)
os = _OS()


class _Map:
    """mmap-compatible bounded buffer. Python 3.12's buffer protocol keeps archive parsing zero-copy."""
    def __init__(self, fd, start, length):
        self.length, self.pos = length, 0
        self.delta = start % _mmap.ALLOCATIONGRANULARITY
        self.mapping = _mmap.mmap(fd, length + self.delta, access=_mmap.ACCESS_READ, offset=start - self.delta)
        self.view = memoryview(self.mapping)[self.delta:self.delta + length]
        _keep_file(self, fd, start)
    def __buffer__(self, flags): return self.view
    def __len__(self): return self.length
    def __getitem__(self, key):
        value = self.view[key]
        return value.tobytes() if isinstance(key, slice) else value
    def __contains__(self, value): return self.find(value) >= 0
    def find(self, value, start=0, end=None):
        a, b, _ = slice(start, end).indices(self.length)
        found = self.mapping.find(value, self.delta + a, self.delta + b)
        return found - self.delta if found >= 0 else -1
    def rfind(self, value, start=0, end=None):
        a, b, _ = slice(start, end).indices(self.length)
        found = self.mapping.rfind(value, self.delta + a, self.delta + b)
        return found - self.delta if found >= 0 else -1
    def index(self, value, start=0, end=None):
        found = self.find(value, start, end)
        if found < 0: raise ValueError('subsection not found')
        return found
    def size(self): return self.length
    def tell(self): return self.pos
    def seek(self, offset, whence=0):
        pos = offset + (self.pos if whence == 1 else self.length if whence == 2 else 0)
        if whence not in (0, 1, 2) or not 0 <= pos <= self.length: raise ValueError('invalid mmap seek')
        self.pos = pos
    def read(self, size=-1):
        end = self.length if size < 0 else min(self.length, self.pos + size)
        data = self[self.pos:end]; self.pos = end; return data
    def close(self): self.view.release(); self.mapping.close()
    def __enter__(self): return self
    def __exit__(self, *args): self.close()


class _BytesMap(_mmap.mmap):
    # Match bytes and the virtual _Map for multi-byte shader marker searches.
    def __contains__(self, value): return self.find(value) >= 0
    def index(self, value, *span):
        found = self.find(value, *span)
        if found < 0: raise ValueError('subsection not found')
        return found


def _staged_split_map(raw):
    # A physical partition can span ZIP members or volumes. Keep a single address
    # space for buffer readers without holding the entire partition in Python.
    if _nup._free() < len(raw) + _nup.STAGE_SPARE:
        raise OSError(errno.ENOSPC, 'not enough space to map the split file')
    with tempfile.TemporaryFile(dir=_os.environ.get('DM_TEMP') or None) as tmp:
        pos = raw.tell()
        try:
            raw.seek(0)
            shutil.copyfileobj(raw, tmp, 64 << 10)
        finally:
            raw.seek(pos)
        tmp.flush()
        if tmp.tell() != len(raw): raise OSError('short split read')
        # A stored run can be larger than the current scan window. mapped_part needs this file too.
        return _keep_file(_BytesMap(tmp.fileno(), 0, access=_mmap.ACCESS_READ), tmp.fileno(), 0)


def mapped_bytes(f, *, split_limit=0):
    # Many files in a split ZIP lie entirely in one volume and one stored member.
    # Map just their physical range. Keep the read fallback for a crossing or an
    # interpreter where _Map cannot supply a buffer to struct and re.
    raw = getattr(f, 'raw', f)
    split = sys.modules.get('split_romfs')
    is_split = split and isinstance(raw, split.Reader)
    if is_split and split_limit and len(raw) and (len(raw.parts) > 1 or sys.version_info < (3, 12)):
        if len(raw) > split_limit:
            raise io.UnsupportedOperation('split file exceeds the temporary mapping limit')
        return _staged_split_map(raw)
    if is_split and sys.version_info >= (3, 12):
        fd, start, size = raw.mapping_range()
        try: return _Map(fd, start, size)
        except ValueError:
            if start + size > _os.fstat(fd).st_size:
                raise OSError('short split read') from None
            raise
    fd = f.fileno()
    if fd in _fd_ranges: return mmap.mmap(fd, 0, access=_mmap.ACCESS_READ)
    return _keep_file(_BytesMap(fd, 0, access=_mmap.ACCESS_READ), fd, 0)


def _keep_file(m, fd, start):
    m.file, m.start = _os.dup(fd), start   # mmap keeps a descriptor too, but does not show it
    weakref.finalize(m, _os.close, m.file)
    return m


def mapped_part(m, a, b):
    """[a:b] of a mapping mapped_bytes made, as a mapping of its own"""
    return _Map(m.file, m.start + a, b - a)


def uncache(m, a, b):
    """Take [a:b] of such a mapping out of the system's file cache. A preparation that reads a file of many GB filled the phone's memory with it, and Android ended apps rather than wait
    for the cache to shrink. Pages the process still has mapped stay"""
    if hasattr(m, 'file') and hasattr(_os, 'posix_fadvise'): _os.posix_fadvise(m.file, m.start + a, b - a, _os.POSIX_FADV_DONTNEED)


def byte_ranges(f):
    """For readers using only [offset:end] slices. Keep block and split files seekable without staging a whole file to map."""
    raw = f if isinstance(f, io.RawIOBase) else getattr(f, 'raw', f)
    if isinstance(raw, _nup._Zstd):
        ranges = raw.ranges()
        if ranges is not None: return ranges
    if isinstance(raw, _nup._Lz4b) or ('split_romfs' in sys.modules and isinstance(raw, sys.modules['split_romfs'].Reader)):
        return nullcontext(raw)
    return mmap.mmap(f.fileno(), 0, access=_mmap.ACCESS_READ)


class _Mmap:
    @staticmethod
    def mmap(fd, length, *args, **kwargs):
        if fd not in _fd_ranges: return _mmap.mmap(fd, length, *args, **kwargs)
        if sys.version_info < (3, 12): raise RuntimeError('RomFS image archive scans require Python 3.12 or newer')
        if args or kwargs.get('access', _mmap.ACCESS_READ) != _mmap.ACCESS_READ: raise ValueError('RomFS mappings are read-only')
        start, size = _fd_ranges[fd]; offset = kwargs.get('offset', 0)
        if offset < 0 or offset > size or (length and length > size - offset): raise ValueError('mapping exceeds RomFS file')
        return _Map(fd, start + offset, length or size - offset)
    def __getattr__(self, name): return getattr(_mmap, name)
mmap = _Mmap()


if __name__ == '__main__':
    try:
        root = Path(sys.argv[1]); marker = sys.argv[2] if len(sys.argv) > 2 else ''
        if not root.is_dir() or not (root / marker).exists(): raise FileNotFoundError(f'missing RomFS marker {marker!r} in {root}')
    except (OSError, ValueError, IndexError, struct.error) as error: sys.exit(f'[RED] {error}')
