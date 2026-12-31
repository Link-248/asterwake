"""IoStore tables and block selection. A shader search can have every container open at once."""
import itertools, struct


class ChunkIds:
    def __init__(self, table): self.table = table
    def __len__(self): return len(self.table) // 12

    def __getitem__(self, i):
        if i < 0: i += len(self)
        if not 0 <= i < len(self): raise IndexError(i)
        return self.table[12 * i:12 * i + 12]

    def of_type(self, kind):
        return [i for i, t in enumerate(self.table[11::12]) if t == kind]


class ChunkRanges:
    """Two big-endian 40-bit fields per chunk."""
    def __init__(self, table): self.table = table
    def __len__(self): return len(self.table) // 10

    def __getitem__(self, i):
        if i < 0: i += len(self)
        if not 0 <= i < len(self): raise IndexError(i)
        hi, mid, lo = struct.unpack_from('>IHI', self.table, i * 10)
        return hi << 8 | mid >> 8, (mid & 255) << 32 | lo


class Blocks:
    """The search may read only a few of a million compression blocks."""
    def __init__(self, table): self.table = table
    def __len__(self): return len(self.table) // 12

    def __getitem__(self, i):
        if i < 0: i += len(self)
        if not 0 <= i < len(self): raise IndexError(i)
        # 40-bit offset, 24-bit stored size, 24-bit raw size, 8-bit method.
        first, last = struct.unpack_from('<QI', self.table, i * 12)
        return first & 0xffffffffff, first >> 40, last & 0xffffff, last >> 24

    def stored(self, part, size):
        """Discard compressed blocks and other partitions before sorting by physical offset."""
        start = part * size
        for first, last in struct.iter_unpack('<QI', self.table):
            if last >> 24: continue
            at = (first & 0xffffffffff) - start
            if 0 <= at < size: yield at, first >> 40

    def partitions(self, indices, size):
        """Read-ahead in file order. A block can belong to several adjacent chunks."""
        order = sorted(set(indices), key=lambda k: self[k][0])
        return itertools.groupby(order, key=lambda k: self[k][0] // size)

    def extent(self, k, encrypted):
        at, size, _, _ = self[k]
        return at, (size + 15) & ~15 if encrypted else size
