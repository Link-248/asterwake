#!/usr/bin/env python3
"""A reader of NUP files (github.com/a55uka/nup SPEC.md at commit 92089de3, format 1.0-draft): one file that holds a game's base, its updates and its
add-ons, each an ExeFS and a RomFS tree (platform/android/NUP.md). The file is only ever read.

A package is named as platform/android/NUP.md says: `<file>.nup:<selector>[/<path in the package>]`, the selector being `base`, `program/<n>`, `update/<decimal version>` or
`addon/<16 hex digits>`, and a package standing where a package folder of a folder dump would (`game.nup:update/458752/romfs`,
`game.nup:update/458752/exefs/main`). `<file>.nup:` alone is the container's root, whose folders are `base`, `program` (the application's other programs), `update` and `addon`.

Open() checks the file per SPEC §6.1 before anything is read from it: the superblock, the TOC's SHA-256 (before any TOC value is used), the bounds of every
record, extent and name, the regions not overlapping, the tree (sorted, unique, acyclic), and it refuses an unknown codec, package kind (>= 5) or flags bit.
A file's content is read through its record: codec 0 is a slice of the file (pread), codec 1 one zstd frame of the whole file, codec 2 only the LZ4B extension
(a checked index of independent blocks, read on demand). zstd is compression.zstd
(Python 3.14, as on the Mac's environment and the phone's embedded CPython 3.14), else backports.zstd (the same API); it is imported on the first zstd file,
so a raw-only file needs no zstd module. A small zstd file is decompressed into memory when it is first read, a large one is streamed (a seek back starts the
frame again) and goes to an unlinked temporary file, one for all its readers, when a caller asks for its descriptor (mmap: romfs.py) or it was decoded about twice.
romfs.py's Path / open / os / mmap take these paths as they take paths inside a RomFS image, so tools that read a RomFS folder through romfs.py read a package.

A .nup may also be read through a descriptor in place of its path (platform/android/NUP.md "A .nup used where it is"): DM_NUP_FD=<fd>:<path> names a path that is read
through descriptor fd (duplicated for each reader, read with pread only), whether or not anything is at that path. The phone's packer sets it for a .nup the user
picked with the system file picker, which the app may not open by any path; the tools name the file by its stand-in path as usual.

Usage: nup.py <file>.nup [packages | ls [<name>] | cat <name> | verify [<name>]]   (exit 1 on a bad file; <name> is a selector with a path)
"""
import archive_fields, contextlib, errno, functools, hashlib, io, os, re, shutil, stat as _stat, struct, sys, tempfile, threading, time

MAGIC, TOC_MAGIC = b'NUP\x01', b'TOC\x01'
SB = struct.Struct('<4sHHQQ32sQQII16s32s')     # superblock, 0x80 bytes (SPEC §2)
TOC = struct.Struct('<4sIQQQQQ')               # TOC header, 0x30 bytes (§3)
PKG = struct.Struct('<QIIIIBBHIQI20s')        # package record, 0x40 (§3.1)
DIR = struct.Struct('<IIIIQ')                  # directory record, 0x18 (§3.2)
FILE = struct.Struct('<IIQQQ32sBBH12s')       # file record, 0x50 (§3.4)
NONE = 0xFFFFFFFF
BASE, UPDATE, ADDON = 0, 1, 2
PROGRAM = 5   # another program of the application (a base on disk, _classify_bases): internal only, never accepted as a package kind on disk
KINDS = {BASE: 'base', UPDATE: 'update', ADDON: 'addon', 3: 'addon_update', 4: 'system', PROGRAM: 'program'}   # 3 and 4 are reserved: accepted in a file, never selected
RAW, ZSTD, LZ4B = 0, 1, 2
ZSTD_MAGIC = b'\x28\xb5\x2f\xfd'   # a zstd frame's first four bytes (RFC 8878 §3.1.1)
SMALL = archive_fields.read_window()   # a zstd file up to this size is decompressed into memory at its first read; a larger one is streamed
REPLAY = 64 << 20   # a larger file decoded this many bytes beyond its size, over all its opens, is unpacked once for all of them
STAGE_SPARE = 2 << 30   # what that leaves free: the room the app asks for before it prepares (DumpCheck.NEED_BYTES)
PEEK = 1 << 20     # a read that ends within this many bytes of a file's start, and before its end, decompresses only up to the read's end (_Zstd._prefix)
SELECTOR = re.compile(r'(base|program/[1-9][0-9]*|update/[0-9]+|addon/[0-9a-fA-F]{16})(?:/(.*))?', re.S)


class Error(ValueError): pass


def is_program_of(pid, app):
    """Whether pid is program n > 0 of the application app: the same title with n in the low byte, on its platform or the Switch 2 (04) beside a Switch game (01)"""
    return bool(app and not app & 0xfff and pid & 0xff) and not (pid ^ app) & 0x00ffffffffffff00 and (pid >> 56 == app >> 56 or (pid >> 56, app >> 56) == (4, 1))


# Windows has no os.pread, and os.open there opens in text mode (CR LF read as LF) unless O_BINARY is given: every descriptor of a .nup (and romfs.py's of an
# image) is opened with O_RDONLY | O_BINARY (0 elsewhere) and read with pread, os.pread where there is one, else a seek and reads under a lock (each stream has a
# descriptor of its own; the lock keeps two threads reading one stream from moving its position under each other)
O_RDONLY = os.O_RDONLY | getattr(os, 'O_BINARY', 0)
if hasattr(os, 'pread'): pread = os.pread
else:
    import threading
    _seek_lock = threading.Lock()
    def pread(fd, n, offset):
        out = []
        with _seek_lock:
            os.lseek(fd, offset, os.SEEK_SET)
            while n > 0:
                b = os.read(fd, min(n, 1 << 30))
                if not b: break
                out.append(b); n -= len(b)
        return b''.join(out)


def fd_of(path):
    """The descriptor DM_NUP_FD gives for path (`<fd>:<path>`, the paths compared after realpath), else None. Read at each call: the phone's packer runs the tools
    in one Python, with the environment of each run"""
    v = os.environ.get('DM_NUP_FD', '')
    fd, sep, named = v.partition(':')
    if not sep or not fd.isdigit() or not named: return None
    try: same = os.path.realpath(os.fsdecode(path)) == os.path.realpath(named)
    except (TypeError, ValueError): return None
    return int(fd) if same else None


HOLD = 1.0      # seconds a held .nup goes without a look at whether its path still names the same file
_held = None    # {path: [when it was looked at, its stat, a descriptor of it]} inside held(), else None
_held_lock = threading.Lock()   # a replaced file's descriptor is closed: not while another thread duplicates it
_mount = object()


@contextlib.contextmanager
def held():
    """Keep each .nup open for a step that opens its files by the ten thousand. Every open of a file inside one looked up the .nup's own path several times over (with
    DM_NUP_FD, dozens of lstat calls through the phone's shared storage). A replaced .nup is noticed within HOLD seconds; until then the old one is read whole"""
    global _held
    if _held is not None: yield; return
    _held = {}
    try: yield
    finally:
        kept, _held = _held, None
        for _, _, fd in kept.values(): os.close(fd)
        _forget_members()


def look_again():
    # Even the same provider stat and directory can hide damage to a frame.
    with _held_lock:
        if _held is not None:
            for _, _, fd in _held.values(): os.close(fd)
            _held.clear()
    _forget_members()


def _forget_members():
    global _mount, _ranges
    with _members_lock:
        _mount, _ranges = object(), None
        for m in list(_members.values()): m.drop_idle()


def _identity(st):
    return st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns


def _hold(path):
    path = os.fsdecode(path); k = _held.get(path); now = time.monotonic()
    if k and now - k[0] < HOLD: return k
    given = fd_of(path); st = os.fstat(given) if given is not None else os.stat(path)
    if k and _identity(k[1]) == _identity(st):
        k[0] = now; return k
    fd = os.dup(given) if given is not None else os.open(path, O_RDONLY)
    if k: os.close(k[2])
    _held[path] = k = [now, os.fstat(fd), fd]
    return k


def open_fd(path):
    """A read descriptor of a .nup: a duplicate of DM_NUP_FD's for its path, else the file opened (O_RDONLY | O_BINARY). The caller closes it. Read it with pread
    only: a duplicate shares its file position with the descriptor it came from"""
    if _held is not None:
        with _held_lock: return os.dup(_hold(path)[2])
    fd = fd_of(path)
    return os.dup(fd) if fd is not None else os.open(path, O_RDONLY)


def stat(path):
    """os.stat of a .nup, or fstat of DM_NUP_FD's descriptor for its path"""
    if _held is not None:
        with _held_lock: return _hold(path)[1]
    fd = fd_of(path)
    return os.fstat(fd) if fd is not None else os.stat(path)


def zstd():
    """The zstd module: compression.zstd (Python 3.14), else backports.zstd (the same API)"""
    try: from compression import zstd as z
    except ImportError:
        try: from backports import zstd as z
        except ImportError: raise Error(f'Python {sys.version_info[0]}.{sys.version_info[1]} has no compression.zstd (3.14+): a .nup with zstd files needs it, '
                                        'or pip install backports.zstd') from None
    return z


def read_program_id(f, length, name):
    """Read the ACI0 ID from a main.npdm stream, either loose or in a package."""
    header = f.read(0x80)
    if len(header) != 0x80 or header[:4] != b'META': raise Error(f'{name}: not a complete NPDM header')
    off, size = struct.unpack_from('<II', header, 0x70)
    if off < len(header) or size < 0x18 or off + size > length: raise Error(f'{name}: invalid ACI0 section bounds')
    f.seek(off); aci = f.read(0x18)
    if len(aci) != 0x18 or aci[:4] != b'ACI0': raise Error(f'{name}: no ACI0 section')
    return struct.unpack_from('<Q', aci, 0x10)[0]


def _meta_fields(block):
    """Keep just the numbering marker and possible DisplayVersion fields from a NUP meta block."""
    fields = {}
    pos = 0
    while pos + 8 <= len(block):
        tag, _, size = struct.unpack_from('<HHI', block, pos)
        pos += 8
        if size > len(block) - pos: return {}
        if tag == 0: fields[0] = b''
        if tag in (3, 4): fields[tag] = block[pos:pos + size] if size <= 16 else b''
        pos += size
    return fields if pos == len(block) else {}


def _meta_version(block, shifted=False):
    fields = _meta_fields(block)
    value = fields.get(3 if shifted or 0 in fields else 4, b'').rstrip(b'\0').strip(b' ')
    if not 0 < len(value) < 16: return None   # nn::oe::DisplayVersion includes the terminator
    try: text = value.decode('utf-8')
    except UnicodeDecodeError: return None
    return text if text.isprintable() else None


class Package:
    def __init__(self, i, title_id, root, exefs, romfs, version, kind, flags):
        self.index, self.title_id, self.root, self.exefs, self.romfs, self.version, self.kind, self.flags = i, title_id, root, exefs, romfs, version, kind, flags

    @property
    def selector(self):
        if self.kind == PROGRAM: return f'program/{self.title_id & 0xff}'
        return 'base' if self.kind == BASE else f'update/{self.version}' if self.kind == UPDATE else f'addon/{self.title_id:016x}' if self.kind == ADDON else None

    def __repr__(self): return f'<{KINDS.get(self.kind, self.kind)} {self.title_id:016X} v{self.version}>'


# Nodes: a directory or file record's node id (SPEC §3.3: < dir_count a directory, else a file), or a str for the container's virtual folders:
# '' the root, 'update' and 'addon' (their children are the packages), and ('pkg', i) a package's root (its exefs and romfs from the package record)
class Nup:
    def __init__(self, path):
        self.path = os.path.abspath(path)
        fd = open_fd(self.path)
        try:
            st = os.fstat(fd); self.stat = st
            if not _stat.S_ISREG(st.st_mode): raise Error(f'{path}: not a file')
            head = pread(fd, SB.size, 0)
            self.synthetic = head[:4] == b'PFS0'   # a plaintext NSP (prepare/formats/nsp.py): its files are the extents of a TOC made from it, read where they are
            if self.synthetic:
                import nsp
                try:
                    with nsp.open_fd(fd, st.st_size, self.path) as n: toc, recs = nsp.nup_toc(n.packages)
                except nsp.Error as e: raise Error(str(e)) from None
                toc_off, toc_size, blob, fsize, npk, self.uuid, toc_sha = SB.size, len(toc), 0, st.st_size, len(recs), bytes(16), None
            else:
                if len(head) < SB.size: raise Error(f'{path}: not a NUP file (shorter than its superblock)')
                magic, hsize, hver, toc_off, toc_size, toc_sha, blob, fsize, npk, flags, self.uuid, _ = SB.unpack(head)
                if magic[:3] != MAGIC[:3]: raise Error(f'{path}: not a NUP file')
                if magic != MAGIC: raise Error(f'{path}: NUP format {magic[3]}, this reader knows format 1')
                if hsize < SB.size: raise Error(f'{path}: header size {hsize:#x} is below 0x80')
                if flags: raise Error(f'{path}: unknown superblock flags {flags:#x}')
                if fsize != st.st_size: raise Error(f'{path}: {st.st_size} bytes, the superblock says {fsize} (a copy cut off, or not a whole NUP file)')
                if not hsize <= toc_off <= fsize - toc_size or blob % 16 or not hsize <= blob <= fsize or toc_size < TOC.size: raise Error(f'{path}: bad region bounds in the superblock')
                if not npk: raise Error(f'{path}: no packages')
                toc = pread(fd, toc_size, toc_off)
        finally: os.close(fd)
        if len(toc) != toc_size: raise Error(f'{path}: TOC cut off')
        if toc_sha is not None and hashlib.sha256(toc).digest() != toc_sha: raise Error(f'{path}: the TOC does not match its SHA-256 (damaged)')
        self.toc, self.blob, self.size = toc, blob, fsize
        tm, tpk, nd, nf, pool, pool_size, _ = TOC.unpack_from(toc, 0)
        if tm != TOC_MAGIC: raise Error(f'{path}: bad TOC magic')
        if tpk != npk: raise Error(f'{path}: {npk} packages in the superblock, {tpk} in the TOC')
        self.nd, self.nf = nd, nf
        self.o_pkg = TOC.size; self.o_dir = self.o_pkg + PKG.size * npk; self.o_file = self.o_dir + DIR.size * nd; self.o_kids = self.o_file + FILE.size * nf
        if nd >= NONE or self.o_kids > toc_size or pool < self.o_kids or pool + pool_size > toc_size: raise Error(f'{path}: TOC records out of bounds')
        self.pool = pool; self.pool_end = pool + pool_size
        nkids = sum(DIR.unpack_from(toc, self.o_dir + DIR.size * d)[3] for d in range(nd))
        if self.o_kids + 4 * nkids > pool: raise Error(f'{path}: the children array runs into the string pool')
        self.kids = struct.unpack_from(f'<{nkids}I', toc, self.o_kids)
        self.packages = []
        for i in range(npk):
            tid, root, exe, rom, ver, kind, pflags, r1, r2, moff, msize, r3 = PKG.unpack_from(toc, self.o_pkg + PKG.size * i)
            if kind >= 5: raise Error(f'{path}: package {i} has unknown kind {kind}')
            if pflags & ~1: raise Error(f'{path}: package {i} has unknown flags {pflags:#x}')
            if root >= nd or any(d != NONE and d >= nd for d in (exe, rom)): raise Error(f'{path}: package {i} names a directory out of range')
            if moff and (moff < SB.size or moff + msize > fsize or moff < toc_off + toc_size and toc_off < moff + msize): raise Error(f'{path}: package {i} meta block out of bounds')
            self.packages.append(Package(i, tid, root, exe, rom, ver, kind, pflags))
        self._check_dirs(); self._check_files((toc_off, toc_size)); self._check_tree()
        self._data_beside()
        self._classify_bases()

    def _classify_bases(self):
        """Name the programs of an application that has more than one (a collection's games, a Switch 2 Edition beside the Switch game). Each is a base package on
        disk, and its record may name the application for all of them, so each program is identified from its own code: its ID is the application's with the
        program's index in the low byte. Program 0 stays base (or it is only in an update), program n becomes program/<n> (Nup.classifyBases is the launcher's)"""
        bases = [p for p in self.packages if p.kind == BASE]
        if not bases or (len(bases) == 1 and not bases[0].title_id & 0xff): return
        app = next((i for p in self.packages if p.kind == UPDATE and (i := self._code_id(p)) and not i & 0xfff), 0)
        if len(bases) == 1 and not app: return   # program n with no program 0: a dump of that program alone, which stays base
        ids = [self._base_id(p) for p in bases]
        app = next((i for i in ids if not i & 0xfff), app)
        for i in ids:
            if ids.count(i) > 1: raise Error(f'{self.path}: {len(bases)} base packages, two with the same program ID {i:016X}')
            if i != app and not is_program_of(i, app): raise Error(f'{self.path}: base packages with unrelated program IDs: {i:016X}' + (f' and {app:016X}' if app else ''))
        for p, i in zip(bases, ids):
            p.title_id = i
            if i != app: p.kind = PROGRAM
        if any(p.kind == UPDATE and p.title_id not in (app, app | 0x800) for p in self.packages):
            raise Error(f'{self.path}: update does not belong to the application {app:016X}')
        for p in bases:
            if p.kind == PROGRAM and p.romfs == NONE: raise Error(f'{self.path}: program {p.title_id:016X} has no matching RomFS')

    def _data_beside(self):
        """A record may name only its package's code and leave out its data, in a base, an update or another program alike. The data is then the romfs/ beside exactly
        the exefs/ the record names: in the package's root, or in its program/<n>/ (Nup.dataBeside is the launcher's, nup_data_beside the host's)"""
        for p in self.packages:
            if p.kind not in (BASE, UPDATE, PROGRAM) or p.romfs != NONE or p.exefs == NONE: continue
            programs = self.lookup(p.root, 'program')
            for root in [p.root, *(self._dir_kids(programs) if programs is not None and programs < self.nd else ())]:
                rom = self.lookup(root, 'romfs') if root < self.nd and self.lookup(root, 'exefs') == p.exefs else None
                if rom is not None and rom < self.nd: p.romfs = rom; break

    def _base_id(self, p):
        """A base package's program ID from its main.npdm, checked against its record"""
        where = f'{self.path}: base package {p.index + 1} ({p.title_id:016X})'
        if p.exefs == NONE or not self.file_size(self.lookup(p.exefs, 'main')):
            raise Error(f'{where} has no exefs/main')
        meta = self.lookup(p.exefs, 'main.npdm')
        if not 0 < self.file_size(meta) <= 4 << 20 or self.record(meta)[2] > 4 << 20:
            raise Error(f'{where} has no usable exefs/main.npdm')
        data = self.read(meta)
        if not self.synthetic and hashlib.sha256(data).digest() != self.record(meta)[3]:
            raise Error(f'{where}: main.npdm does not match its SHA-256')
        pid = read_program_id(io.BytesIO(data), len(data), f'{where} exefs/main.npdm')
        if p.title_id and (p.title_id ^ pid) & 0x00ffffffffffff00:
            raise Error(f'{where} belongs to a different title than program ID {pid:016X}')
        return pid

    def _code_id(self, p):
        """The program ID in a package's main.npdm, 0 when it has none"""
        meta = None if p.exefs == NONE else self.lookup(p.exefs, 'main.npdm')
        if meta is None or not 0 < self.file_size(meta) <= 4 << 20: return 0
        data = self.read(meta)
        return read_program_id(io.BytesIO(data), len(data), f'{self.path}: {p.selector}/exefs/main.npdm')

    # ---- checks (SPEC §6.1) ----
    def _name_ok(self, off, ln):
        return off + ln <= self.pool_end - self.pool

    def _check_dirs(self):
        nk, total = len(self.kids), self.nd + self.nf
        for d in range(self.nd):
            no, nl, first, count, _ = DIR.unpack_from(self.toc, self.o_dir + DIR.size * d)
            if not self._name_ok(no, nl) or first + count > nk: raise Error(f'{self.path}: directory {d} out of bounds')
            prev = None
            for s in range(first, first + count):
                k = self.kids[s]
                if k >= total: raise Error(f'{self.path}: directory {d} has a child out of range')
                n = self.name(k)
                if not n or b'/' in n or n in (b'.', b'..') or b'\0' in n: raise Error(f'{self.path}: bad name {n!r} in directory {d}')
                if prev is not None and prev >= n: raise Error(f'{self.path}: directory {d}: children unsorted or not unique ({prev!r}, {n!r})')
                prev = n

    def _check_files(self, toc):   # toc: where it stands, anywhere after the header (a gap before it, or last) but in no file's extent
        ext = set() if self.synthetic else {toc}
        blocks = {}
        for i in range(self.nf):
            no, nl, size, off, stored, _, codec, cflags, r1, _ = FILE.unpack_from(self.toc, self.o_file + FILE.size * i)
            if not self._name_ok(no, nl): raise Error(f'{self.path}: file {i} name out of bounds')
            if codec not in (RAW, ZSTD, LZ4B): raise Error(f'{self.path}: file {self.name(self.nd + i)!r} has unknown codec {codec}')
            if cflags: raise Error(f'{self.path}: file {self.name(self.nd + i)!r} has unknown codec flags {cflags:#x}. Make a raw or Zstandard .nup and retry')
            if not size:
                if stored or codec: raise Error(f'{self.path}: empty file {i} with an extent')
                continue
            if codec == RAW and stored != size: raise Error(f'{self.path}: raw file {i}: extent {stored} bytes, size {size}')
            if not stored or (off % 16 and not self.synthetic) or off < self.blob or off + stored > self.size: raise Error(f'{self.path}: file {i} extent out of the blob region')
            ext.add((off, stored))
            if codec == LZ4B:
                if off in blocks and blocks[off][0] != size: raise Error(f'{self.path}: conflicting LZ4B sizes at {off:#x}')
                blocks[off] = size, stored, i
        end = 0   # extents may be shared (dedup) but never overlap otherwise
        for off, stored in sorted(ext):
            if off < end: raise Error(f'{self.path}: overlapping extents at {off:#x}')
            end = off + stored
        self.blocks = {}
        if blocks:
            fd = open_fd(self.path)
            try:
                for off, (size, stored, i) in blocks.items():
                    where = f'{self.path}: file {self.name(self.nd + i)!r}'
                    self.blocks[off] = _lz4b_index(fd, off, stored, size, where)
            finally: os.close(fd)

    def _check_tree(self):   # no directory is its own descendant (a walk ends)
        state = bytearray(self.nd)   # 0 unseen, 1 on the path, 2 done
        for p in self.packages:
            for r in (p.root, p.exefs, p.romfs):
                if r == NONE or state[r]: continue
                stack = [(r, iter(self._dir_kids(r)))]; state[r] = 1
                while stack:
                    d, it = stack[-1]
                    k = next((k for k in it if k < self.nd), None)
                    if k is None: state[d] = 2; stack.pop(); continue
                    if state[k] == 1: raise Error(f'{self.path}: directory {k} contains itself')
                    if not state[k]: state[k] = 1; stack.append((k, iter(self._dir_kids(k))))

    # ---- records ----
    def _dir_kids(self, d):
        _, _, first, count, _ = DIR.unpack_from(self.toc, self.o_dir + DIR.size * d)
        return self.kids[first:first + count]

    def name(self, k):
        o = self.o_dir + DIR.size * k if k < self.nd else self.o_file + FILE.size * (k - self.nd)
        no, nl = struct.unpack_from('<II', self.toc, o)
        return self.toc[self.pool + no:self.pool + no + nl]

    def record(self, k):
        """(size, extent offset, extent size, sha256, codec) of a file node"""
        no, nl, size, off, stored, sha, codec, _, _, _ = FILE.unpack_from(self.toc, self.o_file + FILE.size * (k - self.nd))
        return size, off, stored, sha, codec

    def is_dir(self, k): return not isinstance(k, int) or k < self.nd

    def file_size(self, k): return 0 if self.is_dir(k) else self.record(k)[0]

    # ---- packages ----
    def default(self):
        """The package a bare `<file>.nup` names: the highest-version update, else the base"""
        ups = [p for p in self.packages if p.kind == UPDATE]
        if ups: return max(ups, key=lambda p: p.version)
        base = [p for p in self.packages if p.kind == BASE]
        if not base: raise Error(f'{self.path}: no update and no base package')
        return base[0]

    def display_version(self, selector):
        """Read only the selected package's version. Nup.java also checks the base and newest update for the old numbering."""
        pkg = self.select(selector)
        def block(p):
            offset, size = PKG.unpack_from(self.toc, self.o_pkg + p.index * PKG.size)[9:11]
            if not offset or not 0 < size <= 8 << 20: return b''
            fd = open_fd(self.path)
            try: data = pread(fd, size, offset)
            finally: os.close(fd)
            return data if len(data) == size else b''
        try:
            selected = block(pkg)
            if not selected: return None
            base = next((p for p in self.packages if p.kind == BASE), None)
            latest = max((p for p in self.packages if p.kind == UPDATE), key=lambda p: p.version, default=None)
            shifted = any(0 in _meta_fields(block(p)) for p in (base, latest) if p and p is not pkg)
            return _meta_version(selected, shifted)
        except OSError: return None   # unavailable optional metadata leaves the display version unknown

    def select(self, selector):
        """The package of a selector (`base`, `program/<n>`, `update/<version>`, `addon/<title id>`; None or '' = default())"""
        if not selector: return self.default()
        m = re.fullmatch(r'base|program/([1-9][0-9]*)|update/([0-9]+)|addon/([0-9a-fA-F]{16})', selector)
        if not m: raise Error(f'{selector!r} is not a package selector (base, program/<n>, update/<version>, addon/<16 hex digits>)')
        if selector == 'base': hits = [p for p in self.packages if p.kind == BASE]
        elif m.group(1) is not None: hits = [p for p in self.packages if p.kind == PROGRAM and p.selector == selector]
        elif m.group(2) is not None: hits = [p for p in self.packages if p.kind == UPDATE and p.version == int(m.group(2))]
        else: hits = [p for p in self.packages if p.kind == ADDON and p.title_id == int(m.group(3), 16)]
        if not hits:
            raise Error(f'{self.path}: no package {selector} (has: {", ".join(p.selector for p in self.packages if p.selector) or "none"})')
        if len(hits) > 1: raise Error(f'{self.path}: {len(hits)} packages {selector}')
        return hits[0]

    # ---- the tree ----
    def children(self, k):
        """[(name str, node)] of a directory node, sorted by name bytes"""
        if k == '':
            base = [p for p in self.packages if p.kind == BASE]
            return ([('addon', 'addon')] if any(p.kind == ADDON for p in self.packages) else []) + ([('base', ('pkg', base[0].index))] if base else []) + \
                   ([('program', 'program')] if any(p.kind == PROGRAM for p in self.packages) else []) + \
                   ([('update', 'update')] if any(p.kind == UPDATE for p in self.packages) else [])
        if k in ('program', 'update', 'addon'):
            ps = [p for p in self.packages if p.kind == {'program': PROGRAM, 'update': UPDATE, 'addon': ADDON}[k]]
            return sorted(((p.selector.split('/')[1], ('pkg', p.index)) for p in ps), key=lambda c: c[0].encode())
        if isinstance(k, tuple):
            p = self.packages[k[1]]
            own = {'exefs': p.exefs, 'romfs': p.romfs}   # resolved through the record fields (SPEC §3.1.3), the root's other folders as they are
            kids = {os.fsdecode(self.name(c)): c for c in self._dir_kids(p.root)}
            for n, d in own.items():
                if d == NONE: kids.pop(n, None)
                else: kids[n] = d
            return sorted(kids.items(), key=lambda c: c[0].encode())
        if k >= self.nd: raise NotADirectoryError(errno.ENOTDIR, 'not a directory', self.path)
        return [(os.fsdecode(self.name(c)), c) for c in self._dir_kids(k)]

    def lookup(self, k, name):
        """The child of directory node k named name, or None"""
        if not isinstance(k, int): return dict(self.children(k)).get(name)
        if k >= self.nd: raise NotADirectoryError(errno.ENOTDIR, 'not a directory', self.path)
        want = os.fsencode(name); kids = self._dir_kids(k)
        lo, hi = 0, len(kids)
        while lo < hi:
            mid = (lo + hi) // 2
            if self.name(kids[mid]) < want: lo = mid + 1
            else: hi = mid
        return kids[lo] if lo < len(kids) and self.name(kids[lo]) == want else None

    def find(self, inner, start=''):
        """The node of a path inside the container ('' its root; 'update/458752/romfs/a/b', 'base/exefs/main'); FileNotFoundError when there is none"""
        k = start
        for part in inner.split('/'):
            if not part or part == '.': continue
            c = self.lookup(k, part)
            if c is None: raise FileNotFoundError(errno.ENOENT, 'no such file in the NUP', f'{self.path}:{inner}')
            k = c
        return k

    def node(self, rest):
        """The node `<file>.nup:<rest>` names: rest is '' (the root), a selector, or a selector and a path"""
        if not rest: return ''
        m = SELECTOR.fullmatch(rest)
        if not m:
            k = self.find(rest)   # a virtual folder ('update', 'addon') or a mistyped selector
            if isinstance(k, str): return k
            raise FileNotFoundError(errno.ENOENT, 'not a package selector', f'{self.path}:{rest}')
        try: p = self.select(m.group(1))
        except Error as e: raise FileNotFoundError(errno.ENOENT, str(e), f'{self.path}:{rest}') from None   # a path naming no package is missing, as a missing folder is
        return self.find(m.group(2) or '', ('pkg', p.index))

    def walk(self, k=''):
        """(relative path, dirs, files) of every directory under node k, top down"""
        stack = [('', k)]
        while stack:
            rel, d = stack.pop()
            kids = self.children(d)
            dirs = [n for n, c in kids if self.is_dir(c)]
            yield rel, dirs, [n for n, c in kids if not self.is_dir(c)]
            stack.extend((f'{rel}/{n}' if rel else n, c) for n, c in reversed(kids) if self.is_dir(c))

    # ---- content ----
    def open(self, k, regions=None):
        """A read-only, seekable raw stream of file node k. regions: a dict that gets {fd: (start, length)} for the stream's descriptor while it is open (romfs.py's mmap)"""
        if self.is_dir(k): raise IsADirectoryError(errno.EISDIR, 'is a directory', self.path)
        size, off, stored, sha, codec = self.record(k)
        if codec == RAW or not size: return _Raw(self.path, off, size, regions)
        if codec == LZ4B: return _Lz4b(self.path, off, stored, size, self.blocks[off], regions)
        return _Zstd(self.path, off, stored, size, regions, os.fsdecode(self.name(k)), (_identity(self.stat), sha))

    def read(self, k):
        with self.open(k) as f: return f.read()

    def verify(self, k):
        """True when file node k's content matches its SHA-256 (an NSP's files have none: its NCAs' own hashes, nsp.Nsp(verify=True), cover them)"""
        if self.synthetic: return True
        h = hashlib.sha256()
        with self.open(k) as f:
            while b := f.read(8 << 20): h.update(b)
        return h.digest() == self.record(k)[3]


class _Reader(io.RawIOBase):
    def readable(self): return True
    def seekable(self): return True
    def tell(self): return self.pos
    def seek(self, offset, whence=0):
        pos = offset + (self.pos if whence == 1 else self.length if whence == 2 else 0)
        if whence not in (0, 1, 2) or pos < 0: raise ValueError('invalid seek')
        self.pos = pos; return pos


class _Raw(_Reader):
    """A file's bytes as a slice of the .nup (codec 0); fileno() is the .nup's descriptor and the slice is in regions"""
    def __init__(self, path, start, length, regions=None):
        self.fd = open_fd(path)
        self.start, self.length, self.pos, self.regions = start, length, 0, regions
        if regions is not None: regions[self.fd] = (start, length)
    def fileno(self): return self.fd
    def readinto(self, buffer):
        size = min(len(buffer), max(0, self.length - self.pos))
        data = pread(self.fd, size, self.start + self.pos) if size else b''
        buffer[:len(data)] = data; self.pos += len(data)
        return len(data)
    def readall(self):
        data = pread(self.fd, max(0, self.length - self.pos), self.start + self.pos) if self.pos < self.length else b''
        self.pos += len(data); return data
    def close(self):
        if not self.closed:
            if self.regions is not None: self.regions.pop(self.fd, None)
            os.close(self.fd)
        super().close()


def _lz4b_index(fd, start, stored, size, where):
    """Check every relative offset, retaining only the block size. The index of a large file can itself be many MiB."""
    head = pread(fd, min(stored, 16), start)
    if head[:4] != b'LZ4B':
        raise Error(f'{where} has unsupported codec 2 data. Make a raw or Zstandard .nup and retry')
    bad = Error(f'{where}: damaged LZ4B index. Copy the .nup again or remake it and retry')
    if len(head) != 16: raise bad
    shift, count, flags = struct.unpack_from('<III', head, 4)
    if not 12 <= shift <= 16 or flags or count != ((size - 1) >> shift) + 1: raise bad
    block, first = 1 << shift, 16 + 8 * (count + 1)
    if not first + count <= stored <= first + size: raise bad
    prev = 0
    for base in range(0, count + 1, 8192):
        n = min(8192, count + 1 - base) * 8
        page = pread(fd, n, start + 16 + 8 * base)
        if len(page) != n: raise bad
        for i, (end,) in enumerate(struct.iter_unpack('<Q', page), base):
            if i == 0:
                if end != first: raise bad
            elif not 0 < end - prev <= min(block, size - (i - 1) * block): raise bad
            prev = end
    if prev != stored: raise bad
    return block


def _lz4_valid_offsets(data):
    """Some LZ4 decoders accept offset zero. Check token boundaries only when the two zero bytes occur."""
    if b'\0\0' not in data: return True
    pos = 0
    while pos < len(data):
        token = data[pos]; pos += 1
        literals = token >> 4
        if literals == 15:
            while pos < len(data):
                extra = data[pos]; pos += 1; literals += extra
                if extra != 255: break
        pos += literals
        if pos == len(data): return True
        if pos + 2 > len(data) or not (data[pos] or data[pos + 1]): return False
        pos += 2
        if token & 15 == 15:
            while pos < len(data):
                pos += 1
                if data[pos - 1] != 255: break
    return False


class _Lz4b(_Reader):
    """One decoded block per reader. Only a caller requesting a descriptor (mmap) needs the whole file unpacked."""
    def __init__(self, path, start, stored, size, block, regions):
        self.start, self.stored, self.length, self.block, self.regions = start, stored, size, block, regions
        self.first = 16 + 8 * ((size - 1) // block + 2)
        self.pos, self.index, self.tmp = 0, None, None
        self.fd = None
        self.fd = open_fd(path)
    def _load(self, i):
        bad = Error(f'Damaged LZ4B block {i} at extent {self.start:#x}. Copy the .nup again or remake it and retry')
        size = min(self.block, self.length - i * self.block)
        pair = pread(self.fd, 16, self.start + 16 + 8 * i)
        if len(pair) != 16: raise bad
        begin, end = struct.unpack('<QQ', pair)
        if not self.first <= begin < end <= self.stored or end - begin > size: raise bad
        data = pread(self.fd, end - begin, self.start + begin)
        if len(data) != end - begin: raise bad
        if len(data) < size:
            try:
                import lz4.block
            except ImportError: raise Error('Reading LZ4B files needs the lz4 package (pip install lz4)') from None
            if not _lz4_valid_offsets(data): raise bad
            try: data = lz4.block.decompress(data, uncompressed_size=size)
            except lz4.block.LZ4BlockError: raise bad from None
            if len(data) != size: raise bad
        self.index, self.data = i, data
    def readinto(self, buffer):
        want = min(len(buffer), max(0, self.length - self.pos))
        done = 0
        while done < want:
            i, at = divmod(self.pos + done, self.block)
            if i != self.index: self._load(i)
            n = min(want - done, len(self.data) - at)
            buffer[done:done + n] = self.data[at:at + n]
            done += n
        self.pos += done
        return done
    def __getitem__(self, key):
        # romfs.byte_ranges: a sparse archive scan can ask for a few slices without unpacking the whole file for mmap.
        if not isinstance(key, slice) or key.step not in (None, 1): raise ValueError('expected a byte range')
        start, end, _ = key.indices(self.length)
        saved, self.pos = self.pos, start
        try: return self.read(max(0, end - start))
        finally: self.pos = saved
    def fileno(self):
        if self.tmp is None:
            tmp = tempfile.TemporaryFile(dir=os.environ.get('DM_TEMP') or None)
            pos, self.pos = self.pos, 0
            try:
                shutil.copyfileobj(self, tmp, self.block)
                tmp.flush()
            except BaseException:
                tmp.close()
                raise
            finally: self.pos = pos
            self.tmp = tmp
            if self.regions is not None: self.regions[tmp.fileno()] = (0, self.length)
        return self.tmp.fileno()
    def close(self):
        if not self.closed:
            if self.tmp is not None:
                if self.regions is not None: self.regions.pop(self.tmp.fileno(), None)
                self.tmp.close()
            if self.fd is not None: os.close(self.fd)
        super().close()


share = True   # False in the desktop pool's workers (split_config.py _pool_init): each process would unpack the same file
_members = {}   # {_Zstd.key: _Member}, the one opened last at the end
_ranges = None   # one paused, descriptor-free range reader during held()
def _free(): return shutil.disk_usage(os.environ.get('DM_TEMP') or tempfile.gettempdir()).free


_members_lock = threading.RLock()   # held while a file is unpacked: its other readers wait for that copy


class _Member:
    """What all opens of a streamed zstd file or archive share: the bytes decoded so far and, once unpacked, the unlinked temporary file. Archive readers open a file once for each
    entry or job and read it in the archive's order, not the file's, and each open and each step back starts the frame again: a phone searched a 7.9 GB container for
    34 minutes for its first 3 % (27 December 2026)"""
    def __init__(self, key):
        self.key, self.users, self.decoded, self.told, self.tmp, self.full, self.failed = key, 0, 0, 0, None, False, False
        self.checked, self.check_lock = False, threading.Lock()
    def drop_idle(self):
        if self.users: return
        if self.tmp is not None: self.tmp.close()
        _members.pop(self.key, None)


class _Frame:
    """One forward pass over the extent, shared by prefix reads, normal reads and staging."""
    def __init__(self, raw):
        # A range view and an ordinary read may use the descriptor in turn. Each pass owns its input offset.
        self.raw, self.decoder, self.at, self.pos = raw, zstd().ZstdDecompressor(), 0, 0


class _Ranges:
    """Slices of one streamed extent. A probe for an entry's signature is usually followed by a read from the same offset."""
    KEEP = 1 << 20
    def __init__(self, reader, paused):
        self.reader = reader
        # Check the whole frame before even a prefix. A second reader may need its own cursor, but the same mounted member needs only one check.
        with reader.member.check_lock:
            if not reader.member.checked:
                check = _Frame(reader.raw)
                while check.pos < reader.length: reader._read_frame(check, min(1 << 20, reader.length - check.pos))
                reader.member.checked = True
                paused = None
        if paused is None:
            self.frame, self.tail = _Frame(reader.raw), b''
        else:
            self.frame, self.tail = paused
            self.frame.raw = reader.raw
    def pause(self):
        if self.frame is None or self.reader.member.tmp is not None: return None
        self.frame.raw = None
        frame, self.frame = self.frame, None
        return frame, self.tail
    def __len__(self):
        if self.reader.closed: raise ValueError('closed range reader')
        return self.reader.length
    def __getitem__(self, key):
        if not isinstance(key, slice) or key.step not in (None, 1): raise ValueError('expected a byte range')
        start, end, _ = key.indices(len(self))
        if start >= end: return b''
        # Another read may have made the copy since the last slice. This open pins it.
        tmp = self.reader.tmp or self.reader.member.tmp
        if tmp is not None:
            out = bytearray()
            while start < end:
                data = pread(tmp.fileno(), min(1 << 20, end - start), start)
                if not data: raise OSError(errno.EIO, 'short read from unpacked file')
                if not out and len(data) == end - start: return data
                out.extend(data)
                start += len(data)
            return bytes(out)
        frame = self.frame
        if frame is None or start < frame.pos - len(self.tail):
            frame = _Frame(self.reader.raw)
            self.tail = b''
        first = frame.pos - len(self.tail)
        prefix = self.tail[start - first:end - first] if start < frame.pos else b''
        if end <= frame.pos: return prefix
        self.frame = None   # a failed entry may have advanced the decoder only partway
        if start > frame.pos: self.tail = b''
        try:
            while frame.pos < start: self.reader._read_frame(frame, min(1 << 20, start - frame.pos))
            data = self.reader._read_frame(frame, end - frame.pos)
        except BaseException:
            with self.reader.member.check_lock: self.reader.member.checked = False
            raise
        result = prefix + data
        # Keep the latest payload for aliases. Many consecutive tiny probes must not copy a MiB apiece.
        self.tail = result[-self.KEEP:] if len(result) >= 64 << 10 else self.tail[-(64 << 10):] + data
        self.frame = frame
        return result


class _Zstd(_Reader):
    """A zstd file (codec 1: one frame of the whole file). Up to SMALL: decompressed into memory at the first read. Larger: streamed with ZstdDecompressor
    over the extent (a seek back starts the frame again). fileno(), stage() and too many bytes decoded again (REPLAY) decompress it into an unlinked temporary file
    ($DM_TEMP, else the system's) and read from there from then on, a larger file's one for all its opens (_Member). A read that ends within PEEK of the start and
    before the end (a tool reading a file's magic: shader_zip.py zip_jobs opens every RomFS file for 4 bytes) decompresses only up to its end, not the whole file
    (docs/reference/packing.md, A magic read of a .nup file decompressed all of it).
    An extent zstd refuses is an Error that says what the extent holds (_refused)"""
    def __init__(self, path, start, stored, size, regions=None, name=None, identity=None):
        self.path, self.start, self.stored, self.length, self.regions, self.name = path, start, stored, size, regions, name
        self.pos, self.data, self.stream, self.tmp, self.head, self.member = 0, None, None, None, None, None
        self.raw = None
        zstd()   # fails here, at open, when there is no zstd module
        # Rewinds and delayed reads must follow this open even if the path is replaced.
        self.raw = _Raw(path, start, stored)
        self.mount, self.identity = _mount, identity
        if size > SMALL: self._register()
    def _register(self):
        key = self.mount, self.identity or _identity(os.fstat(self.raw.fd)), self.start, self.stored, self.length
        with _members_lock:
            self.member = _members[key] = _members.pop(key, None) or _Member(key)
            self.member.users += 1
    def streamed(self): return self.member is not None and self.tmp is None and self.member.tmp is None   # a seek back starts the frame again
    def _bad(self, got): return Error(f'{self.path}: zstd extent at {self.start:#x} gives {got} bytes, its record says {self.length}')
    def _refused(self, raw, e):
        """The Error for an extent zstd refuses, saying what the extent holds, as the file's TOC (checked by its SHA-256) records it as one zstd frame: zeros
        (a copy that did not finish writing the file, its size still right), other bytes (not a frame: written raw while recorded as zstd, or overwritten), or a frame
        damaged after its start (docs/reference/packing.md, A .nup whose zstd extent is not a zstd frame)"""
        try: head = pread(raw.fd, min(self.stored, 16), self.start)
        except OSError: head = b''
        if head[:4] == ZSTD_MAGIC: held = 'a zstd frame damaged after its start'
        elif head and not head.strip(b'\0'): held = 'zeros, not a zstd frame'
        else: held = f'bytes that are not a zstd frame ({head.hex(" ")})'
        what = f'{self.name!r}, ' if self.name else ''
        return Error(f'{self.path}: {what}zstd extent at {self.start:#x} ({self.stored} bytes): {e}: the extent holds {held}. The .nup is damaged: '
                     'copy it again from the computer that made it (check it there with `nup verify`), or make it again')
    def _load(self):
        self.data = self._prefix(self.length)
        self.head = None
    def _prefix(self, n):
        """The file's first n bytes, decompressed from as much of the extent as they need"""
        return self._read_frame(_Frame(self.raw), n)
    def _read_frame(self, frame, n):
        """At the final byte drain the trailer and require exactly one complete frame of the declared length."""
        d, raw, end, out = frame.decoder, frame.raw, frame.pos + n, []
        final = end == self.length
        try:
            while not d.eof and (frame.pos < end or final):
                chunk = b''
                if d.needs_input:
                    raw.seek(frame.at)
                    chunk = raw.read(64 << 10)
                    frame.at += len(chunk)
                    if not chunk: raise EOFError('the zstd frame ends early')
                b = d.decompress(chunk, min(1 << 20, end - frame.pos + int(final)))
                if not b and not chunk and not d.needs_input and not d.eof: raise EOFError('zstd made no progress')
                frame.pos += len(b)
                if frame.pos > self.length: raise self._bad(frame.pos)
                if b: out.append(b)
        except (zstd().ZstdError, EOFError) as e: raise self._refused(raw, e) from None
        if d.eof:
            if frame.pos != self.length: raise self._bad(frame.pos)
            if d.unused_data or frame.at != self.stored: raise self._refused(raw, 'extra data after the frame')
        return b''.join(out)
    def readinto(self, buffer):
        want = min(len(buffer), max(0, self.length - self.pos))
        if not want: return 0
        m = self.member
        if m is not None and self.tmp is None:
            back = self.stream is None or self.stream.pos > self.pos
            if back: self._stop()
            if m.tmp is not None or m.decoded + self.pos + want > self.length + REPLAY and (back or not m.full): self.stage()
        if self.tmp is not None: data = pread(self.tmp.fileno(), want, self.pos)
        elif self.length <= SMALL and self.data is None and self.pos + want <= PEEK and self.pos + want < self.length:
            if self.head is None or len(self.head) < self.pos + want: self.head = self._prefix(self.pos + want)
            data = self.head[self.pos:self.pos + want]
        elif self.length <= SMALL:
            if self.data is None: self._load()
            data = self.data[self.pos:self.pos + want]
        else:
            if self.stream is None: self.stream = _Frame(self.raw)
            while self.stream.pos < self.pos: self._read_frame(self.stream, min(1 << 20, self.pos - self.stream.pos))
            data = self._read_frame(self.stream, want)
        buffer[:len(data)] = data; self.pos += len(data)
        return len(data)
    def readall(self):
        if self.tmp is None and self.length <= SMALL:
            if self.data is None: self._load()
            data = self.data[self.pos:]; self.pos = max(self.pos, self.length); return bytes(data)
        return super().readall()
    def _stop(self):
        if self.stream is None: return
        m = self.member; m.decoded += self.stream.pos
        self.stream = None
        if m.decoded > max(4 * self.length, m.told):   # the record of a search that hardly moves
            m.told = 2 * m.decoded
            print(f'{self.name}: {m.decoded:,} bytes unpacked so far of a file of {self.length:,}, which is read again and again'
                  f'{" (no room to keep it unpacked)" if m.full else ""}', file=sys.stderr, flush=True)
    def _unpack(self):
        self._stop()   # unpacking rewinds the same extent, even if the copy fails
        tmp = tempfile.TemporaryFile(dir=os.environ.get('DM_TEMP') or None)
        try:
            frame = _Frame(self.raw)
            while frame.pos < self.length: tmp.write(self._read_frame(frame, min(1 << 20, self.length - frame.pos)))
            tmp.flush()
            if tmp.tell() != self.length: raise self._bad(tmp.tell())
        except BaseException:
            tmp.close()
            raise
        return tmp
    def _use(self, tmp):
        self._stop(); self.raw.close()
        self.tmp, self.data = tmp, None
        if self.regions is not None: self.regions[tmp.fileno()] = (0, self.length)
    def _shared(self, spare):
        """→ this open's own descriptor of the member's one unpacked copy, which is made first when there is none; None where that would leave less than spare free"""
        m = self.member
        with _members_lock:
            if m.tmp is None:
                room = lambda: _free() >= self.length + spare
                idle = [x for x in _members.values() if x.tmp is not None and not x.users]
                # Keep one idle copy where there is room. Prefer the last large file, as before small archives shared this cache.
                idle.sort(key=lambda x: x.key[-1] > SMALL)
                for x in idle[:-1]: x.drop_idle()
                if idle and not room(): idle[-1].drop_idle()
                m.full = not room()
                if m.full and spare: return None
                m.tmp = self._unpack()
            return open(os.dup(m.tmp.fileno()), 'rb', buffering=0)
    def stage(self):
        """Read from the unpacked copy from now on. False: a pool's worker, or no room for one"""
        if self.tmp is None and self.member is not None and (share and not self.member.failed or self.member.tmp is not None):
            try: tmp = self._shared(STAGE_SPARE)
            except OSError as e:
                if e.errno not in (errno.ENOSPC, errno.EDQUOT): raise
                self.member.failed = self.member.full = True; tmp = None   # filled up on the way: not a whole pass for nothing again
            if tmp is not None: self._use(tmp)
        return self.tmp is not None
    def fileno(self):
        if self.tmp is None and self.member is not None and share: self._use(self._shared(0))
        elif self.tmp is None:
            self._use(self._unpack())
        return self.tmp.fileno()
    def ranges(self):
        """None for a normal mapping. A PAK opens once per range of entries, including ones below SMALL."""
        if self.closed: raise ValueError('closed range reader')
        if _held is None or not share or self.tmp is not None: return None
        if self.member is None: self._register()
        if self.stage(): return None
        return self._stream_ranges()
    @contextlib.contextmanager
    def _stream_ranges(self):
        global _ranges
        # Lend the decoder to one open at a time. It can resume only on the same member of the same mounted package.
        if self.closed: raise ValueError('closed range reader')
        with _members_lock:
            paused = _ranges[1] if _ranges and _ranges[0] is self.member else None
            _ranges = None
        view = _Ranges(self, paused)
        yield view
        with _members_lock:
            if _held is not None and self.mount is _mount: _ranges = self.member, view.pause()
    def close(self):
        if not self.closed:
            self._stop()
            if self.raw is not None: self.raw.close()
            if self.tmp is not None:
                if self.regions is not None: self.regions.pop(self.tmp.fileno(), None)
                self.tmp.close()
            self.data = self.head = None
            if self.member is not None:
                with _members_lock:
                    self.member.users -= 1
                    # Inside held() the next open of the file may follow. A mapping's copy may have taken the spare room: that one goes, the search writes its results there
                    if _held is None or self.mount is not _mount or self.member.tmp is not None and _free() < STAGE_SPARE: self.member.drop_idle()
        super().close()


@functools.lru_cache(maxsize=8)
def _open(path, identity): return Nup(path)


def open_nup(path):
    """The Nup of a .nup file, kept while the file is unchanged"""
    path = os.path.abspath(os.fsdecode(path))
    st = stat(path)
    return _open(path, _identity(st))


def split(path):
    """(the .nup (or .nsp) file's path, the rest) of `<file>.nup:<rest>`, split at the last '.nup:' or '.nsp:', or None for any other path. The rest is always written with '/':
    on Windows a path joined to a package (pathlib, os.path.join) has '\\' after the colon (`C:\\games\\game.nup:update\\458752\\romfs`), read the same as '/'
    (a drive letter's colon is not '.nup:')"""
    p = os.fsdecode(path)
    i = max(p.rfind('.nup:'), p.rfind('.nsp:'))   # a plaintext NSP is read as a NUP file (nsp.py): `<file>.nsp:update/<version>/romfs`
    if i < 0: return None
    rest = p[i + 5:]
    if os.sep != '/': rest = rest.replace(os.sep, '/')
    return p[:i + 4], rest.strip('/')


def is_nup(path):
    """Whether path is a NUP file itself (no selector), or a plaintext NSP, which is read as one: its magic, whatever its name"""
    try:
        fd = open_fd(path)
        try: return _stat.S_ISREG(os.fstat(fd).st_mode) and pread(fd, 4, 0) in (MAGIC, b'PFS0')
        finally: os.close(fd)
    except (OSError, TypeError, ValueError): return False


def resolve(path):
    """(Nup, node) of `<file>.nup:<rest>`, or None when path names no NUP (FileNotFoundError when it names one but no node in it)"""
    s = split(path)
    if not s: return None
    f, rest = s
    try: st = stat(f)
    except OSError: return None
    if not _stat.S_ISREG(st.st_mode): return None
    nup = open_nup(f)   # Error when the file is not a NUP file
    return nup, nup.node(rest)


def default_romfs(path):
    """A RomFS argument as platform/android/NUP.md names a package's RomFS: a bare `<file>.nup` or `<file>.nup:<selector>` → `<file>.nup:<selector>/romfs`
    (the default package for a bare one); anything else as it is"""
    p = os.fsdecode(path)
    s = split(p)
    if s is None:
        if p.endswith(('.nup', '.nsp')) and is_nup(p): return f'{p}:{open_nup(p).default().selector}/romfs'
        return p
    f, rest = s
    m = SELECTOR.fullmatch(rest)
    if m and not m.group(2) and is_nup(f): return f'{f}:{m.group(1)}/romfs'
    if not rest and is_nup(f): return f'{f}:{open_nup(f).default().selector}/romfs'
    return p


def main():
    args = sys.argv[1:]
    if not args or args[0] in ('-h', '--help'): print(__doc__); return
    try:
        nup = open_nup(args[0]); cmd = args[1] if len(args) > 1 else 'packages'
        if cmd == 'packages':
            for p in nup.packages:
                print(f'{p.selector or KINDS[p.kind]}\t{p.title_id:016X}\tv{p.version}\texefs={"yes" if p.exefs != NONE else "no"}\tromfs={"yes" if p.romfs != NONE else "no"}'
                      + ('\tstandalone' if p.flags & 1 else ''))
        elif cmd == 'ls':
            k = nup.node(args[2] if len(args) > 2 else '')
            for n, c in nup.children(k): print(f'{n}/' if nup.is_dir(c) else f'{n}\t{nup.file_size(c)}')
        elif cmd == 'cat': sys.stdout.buffer.write(nup.read(nup.node(args[2])))
        elif cmd == 'verify':
            top = nup.node(args[2] if len(args) > 2 else ''); bad = n = 0
            nodes = [top] if not nup.is_dir(top) else []
            if nup.is_dir(top):
                stack = [top]
                while stack:
                    for _, c in nup.children(stack.pop()): (stack if nup.is_dir(c) else nodes).append(c)
            for k in nodes:
                n += 1
                try: ok = nup.verify(k)
                except Error as e: ok = False; print(f'[RED] {nup.name(k).decode(errors="replace")}: {e}')   # a zeroed or cut extent does not decode: count it, go on to the rest
                if not ok: bad += 1; print(f'[RED] {nup.name(k).decode(errors="replace")}: content does not match its SHA-256')
            print(f'{n} files, {bad} bad')
            if bad: sys.exit(1)
        else: sys.exit(f'unknown command {cmd}')
    except (Error, OSError) as e: sys.exit(f'[RED] {e}')


if __name__ == '__main__':
    main()
