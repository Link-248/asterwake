"""KPK archives in files or executable images. Each aPLib block starts a fresh dictionary."""
import re
import struct

from scan_windows import finditer
import unmarked


class Bits:
    """MSB-first tags interleaved with whole bytes at the current input position."""
    def __init__(self, data):
        self.data, self.pos, self.tag, self.left = data, 0, 0, 0

    def byte(self):
        if self.pos == len(self.data): raise ValueError('short aPLib block')
        self.pos += 1
        return self.data[self.pos - 1]

    def bit(self):
        if not self.left: self.tag, self.left = self.byte(), 8
        self.left -= 1
        return self.tag >> self.left & 1

    def gamma(self):
        value = 1
        while True:
            value = value * 2 + self.bit()
            if value > unmarked.STREAM_BYTES: raise ValueError('oversize aPLib integer')
            if not self.bit(): return value


def unpack(data, size):
    src = Bits(data)
    out = bytearray([src.byte()])
    matched, previous = False, 0
    while True:
        if not src.bit():
            out.append(src.byte())
            matched = False
        elif not src.bit():
            high = src.gamma()
            if high == 2 and not matched:
                distance, length = previous, src.gamma()
            else:
                distance = (high - (2 if matched else 3)) * 256 + src.byte()
                length = src.gamma() + (distance >= 32000) + (distance >= 1280) + 2 * (distance < 128)
            matched = True
        elif not src.bit():
            token = src.byte()
            distance, length = token >> 1, 2 + (token & 1)
            if not distance: break
            matched = True
        else:
            distance = (src.bit() * 2 + src.bit()) * 4 + src.bit() * 2 + src.bit()
            if distance > len(out): raise ValueError('invalid aPLib byte reference')
            out.append(out[-distance] if distance else 0)
            matched = False
        if matched:
            if not 0 < distance <= len(out) or length > size - len(out): raise ValueError('invalid aPLib match')
            previous = distance
            start = len(out) - distance
            while length:
                n = min(length, len(out) - start)
                out += out[start:start + n]
                length -= n
        if len(out) > size: raise ValueError('oversize aPLib block')
    if src.pos != len(data) or len(out) != size: raise ValueError('wrong aPLib block size')
    return out


def directory(read, base, table, size, order, align, chunk):
    count, = struct.unpack(order + 'I', read(table, 4))
    if not 0 < count <= unmarked.FILE_LENGTHS or table + 4 + 8 * count > size:
        raise ValueError('invalid KPK directory')
    rows = struct.iter_unpack(order + 'II', read(table + 4, 8 * count))
    starts = sorted(base + units * align for _, units in rows)
    entries, left = [], unmarked.FILE_LENGTHS - count
    for start, limit in zip(starts, starts[1:] + [table]):
        if start < base + 32 or start + 8 > limit: raise ValueError('invalid KPK entry offset')
        raw, n = struct.unpack(order + 'II', read(start, 8))
        payload = start + 8 + n * 4
        if n > left or payload > limit or n and n != (raw + chunk - 1) // chunk:
            raise ValueError('invalid KPK block count')
        left -= n
        blocks = struct.unpack(order + f'{n}I', read(start + 8, n * 4)) if n else ()
        # A final uncompressed name table can include the entry header in its length.
        if not n and start + raw == table: raw -= 8
        if 0 in blocks or payload + (sum(blocks) if n else raw) > limit:
            raise ValueError('invalid KPK member span')
        if raw: entries.append((payload, raw, blocks))
    return entries


def member(read, entry, chunk, state):
    start, raw, blocks = entry
    if raw > min(unmarked.STREAM_BYTES, state.left) or sum(blocks) > unmarked.STREAM_BYTES:
        raise ValueError('KPK member exceeds decode budget')
    state.left -= raw
    if not blocks: return read(start, raw)
    data = bytearray()
    for n in blocks:
        data += unpack(read(start, n), min(chunk, raw - len(data)))
        start += n
    return bytes(data)


def contents(read, size, label, state, base=0, embedded=False):
    if base + 32 > size:
        if embedded: return
        raise ValueError('short KPK header')
    header = read(base, 32)
    order = '<' if header[:4] == b'KPKl' else '>'
    flags, align, chunk, offset = struct.unpack_from(order + 'IIIQ', header, 4)
    if flags or not 0 < align <= 65536 or align & (align - 1) or not 256 <= chunk <= 1 << 24:
        if embedded: return
        raise ValueError('invalid KPK header')
    where = f'{label}#KPK@{base:#x}'
    try:
        if not 32 <= offset <= size - base - 4: raise ValueError('invalid KPK directory offset')
        entries = directory(read, base, base + offset, size, order, align, chunk)
    except ValueError as e:
        state.short.append(f'{where}: {e}')
        return
    for entry in entries:
        place = f'{where}#{entry[0]:#x}'
        try: yield member(read, entry, chunk, state), place
        except ValueError as e: state.short.append(f'{place}: {e}')


MAGIC = re.compile(rb'KPKl|bKPK')


def executable(d, label, state):
    for i, match in enumerate(finditer(MAGIC, d)):
        if i == unmarked.FILE_TRIES:
            state.short.append(f'{label}: KPK search exceeds archive limit')
            return
        yield from contents(lambda at, n: d[at:at + n], len(d), label, state, match.start(), True)
