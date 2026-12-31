"""Reads the Android shader library (dmsh_vk.lib, runtime/gpu/dmsh_abi_vk.h) as the renderer does, and hashes its entries.

An entry's hash covers the 64-byte entry with its places in the file zeroed, its binding records, its c1 bytes and each module's variant, size and SPIR-V words. It leaves out the
header, the codec and the stored bytes, so two libraries give the same hash for a shader that is the same in both, whatever versions and zstd made them."""
import collections, concurrent.futures as cf, functools, hashlib, mmap, os, re, struct
from archive_fields import read_window

HERE = os.path.dirname(os.path.abspath(__file__)); GFX = os.path.join(HERE, '../../runtime')
ABI_VK = os.path.join(GFX, 'gpu/dmsh_abi_vk.h')
_DEFINE = re.compile(r'#define DMSH_VK_([A-Z][A-Z0-9_]*)[ \t]+(0x[0-9A-Fa-f]+|[1-9][0-9]*|0|"[^"\\]*")(?:[ \t]+//.*)?')


def vk_values(path=ABI_VK):
    """{name without DMSH_VK_: int or str} of dmsh_abi_vk.h's #define lines (its structs are for C)"""
    out = {}
    with open(path) as f: lines = f.read().splitlines()
    for line in lines:
        s = line.strip()
        if not s.startswith('#define DMSH_VK_'): continue
        m = _DEFINE.fullmatch(s)
        if not m: raise ValueError(f'{path}: not a definition this tool can read: {s}')
        out[m.group(1)] = m.group(2)[1:-1] if m.group(2).startswith('"') else int(m.group(2), 0)
    return out


VK = vk_values()
HEAD = struct.Struct('<II16s16s16s16sIIIIIIQQHH12s')   # dmsh_vk_header; the last 12 bytes: abi (DM_LIBRARY_VERSION, 12 characters, no NUL)
ENTRY = struct.Struct('<QQBBHIIHH3HBBIIII8x')            # dmsh_vk_entry; the last 8 bytes: c1_off_hi (a position, below) and reserved
MOD = struct.Struct('<IIIBBH')                            # dmsh_vk_module; the last field: off_hi, bits 32-47 of the offset
POS = (20, 24, 44, 56)   # the entry's positions in its file: first module, first binding, c1 offset and its high 32 bits (zeroed in the hash and in a reused entry, set again by write_library)


def mod_off(off, off_hi): return off_hi << 32 | off   # a module record's offset in the blob (dmsh_abi_vk.h: off_hi is 0 unless the blob passes 4 GiB)
def c1_off(entry): return struct.unpack_from('<I', entry, 56)[0] << 32 | struct.unpack_from('<I', entry, 44)[0]   # an entry's c1 offset in the blob
assert HEAD.size == VK['HEADER_SIZE'] and ENTRY.size == VK['ENTRY_SIZE'] and MOD.size == VK['MOD_SIZE']
HASH_LEN = 16   # hex digits of an entry hash: 64 bits, against at most tens of thousands of entries a game


def field(b): return bytes(b).rstrip(b'\0').decode('ascii', 'replace')


def zeroed(entry):
    """An entry's 64 bytes with its positions in the file zeroed"""
    e = bytearray(entry)
    for o in POS: struct.pack_into('<I', e, o, 0)
    return bytes(e)


def entry_hash(entry, binds, c1, modules):
    """One shader's library entry → its hash. entry: the 64 bytes (positions zeroed here), binds: its binding records, c1: its c1 bytes, modules: [(variant, SPIR-V)]
    in the library's order"""
    h = hashlib.sha256(b'DMVKENT1')
    h.update(zeroed(entry)); h.update(struct.pack('<I', len(binds))); h.update(binds); h.update(struct.pack('<I', len(c1))); h.update(c1)
    for variant, spirv in modules: h.update(struct.pack('<II', variant, len(spirv))); h.update(spirv)
    return h.hexdigest()[:HASH_LEN]


def spirv(stored, codec, zstd):
    if codec == VK['CODEC_ZSTD']:
        if zstd is None: raise ValueError('a zstd module and no zstd in this Python')
        try: return zstd.decompress(bytes(stored))
        except Exception as e: raise ValueError(f'zstd: {e}') from e   # a damaged frame (ZstdError is no ValueError): the entry is not reused
    if codec != VK['CODEC_RAW']: raise ValueError(f'codec {codec}')
    return bytes(stored)


class _Blob:
    """Four parts of one read window. Neighbouring entries and shared modules can be in different parts."""
    def __init__(self, f, size, window):
        self.file = os.fdopen(os.dup(f.fileno()), 'rb', buffering=0)
        self.chunk = chunk = window // 4
        fd = self.file.fileno()

        @functools.lru_cache(4)
        def load(base):
            return mmap.mmap(fd, min(chunk, size - base), access=mmap.ACCESS_READ, offset=base)
        self.load = load

    def __getitem__(self, span):
        a, b = span.start, span.stop
        if a == b: return b''
        base = a - a % self.chunk
        if b <= base + self.chunk: return self.load(base)[a - base:b - base]
        # A crossing module is needed whole. Read it once without pinning adjacent mappings.
        data = os.pread(self.file.fileno(), b - a, a)
        if len(data) != b - a: raise ValueError('short shader library read')
        return data

    def close(self):
        self.load.cache_clear()
        self.file.close()


class Library:
    """A dmsh_vk.lib read as the replay reads it (mapped; every range checked when an entry is taken). .version, .game, .inputs, .abi from the header; .index
    {key: entry number}; entry(i) → (key, entry bytes, binding records, c1 bytes, [(variant, size, stored bytes, codec)])"""
    def __init__(self, path):
        self.path = path
        with open(path, 'rb') as f:
            self.size = os.fstat(f.fileno()).st_size
            if self.size < HEAD.size: raise ValueError(f'{path}: shorter than the header')
            (magic, version, _, shaders, game, inputs, self.ne, self.eo, self.nb, self.bo, self.nm, self.mo, self.blob_off, self.blob_size, self.sg, self.sa,
             abi) = HEAD.unpack(f.read(HEAD.size))
            if magic != VK['LIB_MAGIC'] or version != VK['LIB_VERSION']: raise ValueError(f'{path}: magic {magic:#x} version {version}, not a library this tool reads')
            tables = max(HEAD.size, self.eo + self.ne * ENTRY.size, self.bo + self.nb * VK['BIND_SIZE'], self.mo + self.nm * MOD.size)
            if tables > self.size or self.blob_off + self.blob_size > self.size: raise ValueError(f'{path}: a table out of the file')
            window = read_window(default_mib=0)   # outside preparation the library stays directly mapped
            limited = 0 < window < self.blob_size
            self.m = mmap.mmap(f.fileno(), tables if limited else self.size, access=mmap.ACCESS_READ)
            self.blob = _Blob(f, self.size, window) if limited else self.m
        self.version, self.game, self.inputs = field(shaders), field(game), field(inputs)
        self.abi = field(abi) if abi.strip(b'\0') and all(48 <= c < 58 or 97 <= c < 103 for c in abi) else ''

    @functools.cached_property
    def index(self):
        # Only lookup needs a second table of all the keys. Verification reads in file order.
        return {f'{struct.unpack_from("<Q", self.m, self.eo + ENTRY.size * i)[0]:016x}': i for i in range(self.ne)}

    def entry(self, i):
        o = self.eo + ENTRY.size * i
        e = self.m[o:o + ENTRY.size]
        key, _, _, mc, _, m0, b0, bc = struct.unpack_from('<QQBBHIIH', e)
        c1o, c1_len = c1_off(e), struct.unpack_from('<I', e, 48)[0]
        if m0 + mc > self.nm or b0 + bc > self.nb or c1o + c1_len > self.blob_size: raise ValueError(f'{self.path}: entry {key:016x} out of range')
        binds = self.m[self.bo + VK['BIND_SIZE'] * b0:self.bo + VK['BIND_SIZE'] * (b0 + bc)] if bc else b''
        c1 = self.blob[self.blob_off + c1o:self.blob_off + c1o + c1_len] if c1_len else b''
        mods = []
        for j in range(m0, m0 + mc):
            off, size, stored, variant, codec, off_hi = MOD.unpack_from(self.m, self.mo + MOD.size * j)
            off = mod_off(off, off_hi)
            if off + stored > self.blob_size: raise ValueError(f'{self.path}: entry {key:016x}: a module out of the blob')
            mods.append((variant, size, self.blob[self.blob_off + off:self.blob_off + off + stored], codec))
        return f'{key:016x}', e, binds, c1, mods

    def hash_of(self, i, zstd):
        """(key, entry hash, the entry as entry() gives it)"""
        k, e, b, c1, mods = self.entry(i)
        sp = []
        for v, size, st, codec in mods:
            s = spirv(st, codec, zstd)
            if len(s) != size: raise ValueError(f'{self.path}: entry {k}: module {v} is {len(s)} bytes, its record says {size}')
            sp.append((v, s))
        return k, entry_hash(e, b, c1, sp), (k, e, b, c1, mods)

    def close(self):
        if self.blob is not self.m: self.blob.close()
        self.m.close()


def map_entries(fn, items, nj):
    """In file order. Keep workers fed without a future per shader or a whole library of results waiting on the first entry."""
    if nj == 1:
        yield from map(fn, items)
        return
    with cf.ThreadPoolExecutor(nj) as ex:
        width = max(1, min(32, len(items) // (16 * nj)))
        pending = collections.deque()
        def batch(start):
            return [fn(k) for k in items[start:start + width]]
        for start in range(0, len(items), width):
            pending.append(ex.submit(batch, start))
            if len(pending) >= 8 * nj: yield from pending.popleft().result()
        while pending: yield from pending.popleft().result()


def library_hashes(path, zstd, nj=8):
    """(Library, {key: entry hash}) of every entry of a library file"""
    L = Library(path)
    try: return L, dict(map_entries(lambda i: L.hash_of(i, zstd)[:2], range(L.ne), nj))
    except BaseException:
        L.close()
        raise


def restamp(path, version, abi):
    """Sets the version and abi fields of a library's header in place"""
    with open(path, 'r+b') as f:
        for at, size, value in ((24, 16, version), (116, 12, abi)):
            f.seek(at); f.write(value.encode('ascii').ljust(size, b'\0'))
        f.flush(); os.fsync(f.fileno())


def find_entry(key, want, libs, zstd):
    """The entry for key whose hash is want, from the newest library that has it (libs: Library objects, newest first) → (Library, the entry as Library.entry gives it,
    [why an entry could not be read]); (None, None, [...]) when none has it. An entry that cannot be read (damaged zstd, out of range) is passed over"""
    errs = []
    for L in libs:
        i = L.index.get(key)
        if i is None: continue
        try: _, h, ent = L.hash_of(i, zstd)
        except Exception as ex: errs.append(f'{L.version}: {type(ex).__name__}: {ex}'); continue
        if h == want: return L, ent, errs
    return None, None, errs
