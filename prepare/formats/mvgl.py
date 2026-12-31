#!/usr/bin/env python3
# Media.Vision's MVGL archives (Digimon Story Cyber Sleuth: Complete Edition, RomFS DSDB*.nx64.mvgl): every game file is in one of nine of them.
# Layout, little-endian, no encryption on the Switch:
#   +0x00 'MDB1', u16 tree entries, u16 name entries, u32 data entries, u32 data start, u32 archive size
#   +0x14 tree entries, 8 bytes each: u16 compare bit, u16 data index (0xffff for the root and inner nodes), u16 left, u16 right (a Patricia tree over the names)
#   then name entries, 0x40 bytes each, by tree index: char[4] extension (space-padded), char[0x3c] name ('\'-separated path without extension)
#   then data entries, 12 bytes each: u32 offset (from data start), u32 length, u32 stored length
# A file whose stored length is below its length is doboz-compressed (Attila T. Afra's doboz, version 0): one attributes byte (bits 0-2 version, 3-5 size width - 1,
# bit 7 stored), the length and the stored length in that width, then the stream: a 32-bit control word per 32 items (bit 0 first, 0 = literal byte, 1 = match),
# refilled when only its sentinel bit is left; a match is 1 to 4 bytes by its low 3 bits (offset and length - 3, see MATCH). The last 8 bytes are always literals.
# Usage: mvgl.py list <archive> [ext]   |   mvgl.py get <archive> <name>.<ext> <out file>
import struct, sys
from romfs import open

MATCH = [(0xff, 2, 0, 0, 1), (0xffff, 2, 0, 0, 2), (0xffff, 6, 15, 2, 2), (0xffffff, 8, 31, 3, 3),
         (0xff, 2, 0, 0, 1), (0xffff, 2, 0, 0, 2), (0xffff, 6, 15, 2, 2), (0xffffffff, 11, 255, 3, 4)]   # mask, offset shift, length mask, length shift, size
TAIL = 8


def doboz(b, *, expected=None):
    a = b[0]
    if a & 7: raise ValueError('doboz version %d' % (a & 7))
    w = ((a >> 3) & 7) + 1
    size, csize = int.from_bytes(b[1:1 + w], 'little'), int.from_bytes(b[1 + w:1 + 2 * w], 'little')
    i = 1 + 2 * w
    if expected is not None:
        if size != expected or csize != len(b) or i > csize: raise ValueError('inconsistent Doboz header')
        if a & 0x80 and i + size != csize: raise ValueError('invalid literal size')
    if a & 0x80: return bytes(b[i:i + size])
    out = bytearray(); src = b + b'\0' * 8; ctl = 1
    while len(out) < size:
        if ctl == 1: ctl = int.from_bytes(src[i:i + 4], 'little'); i += 4
        if not ctl & 1:
            if len(out) < size - TAIL: out.append(src[i]); i += 1
            else:   # the tail: every remaining byte is a literal, whatever the control bits say (doboz's decoder does the same)
                while len(out) < size:
                    if ctl == 1: ctl = int.from_bytes(src[i:i + 4], 'little'); i += 4
                    out.append(src[i]); i += 1; ctl >>= 1
                break
        else:
            word = int.from_bytes(src[i:i + 4], 'little'); m = MATCH[word & 7]
            off = (word & m[0]) >> m[1]; n = ((word >> m[3]) & m[2]) + 3; i += m[4]
            if expected is not None and (not 1 <= off <= len(out) or len(out) + n > size):
                raise ValueError('invalid Doboz match')
            s = len(out) - off
            if off >= n: out += out[s:s + n]
            else:
                for k in range(n): out.append(out[s + k])
        ctl >>= 1
    if expected is not None and i != csize: raise ValueError('inconsistent Doboz stream length')
    if i - (1 + 2 * w) > csize + 4: raise ValueError('doboz stream overrun')
    return bytes(out)


# Media.Vision's MVGL archives in their 64-bit layout (Digimon Story Time Stranger, 010062E01FE0C000: 176,835 entries in app_0.nx64.mvgl, 6.2 GB; The Hundred Line -Last Defense Academy-,
# 010093C0215B4000). Read whole, the 6.2 GB archive failed on macOS (one read() of more than 2 GB: OSError EINVAL) and gave no shader. Its shaders are the archive's 'shad' entries (the
# archive's own type field, not a file name): 28,354 vertex and 28,354 pixel shaders, each one LZ4 block holding an NX?S container (nxsh_shader). mvgl.py reads the 32-bit layout of Digimon
# Story Cyber Sleuth (an OpenGL game, its shader table empty), which mvgl_wide refuses, so those archives are scanned as before
MVGL = b'MDB1'

def mvgl_wide(h):
    """The data entry size (16 or 24) of a 64-bit MVGL archive from its first 0x20 bytes, 0 for any other file. Layout, little-endian: +0x00 'MDB1', u32 tree entries, u32 name entries,
    u32 data entries, u64 data start, u64 archive size; from +0x20 the tree entries (16 bytes: u32 compare bit, u32 data index, 0xffffffff for the root and inner nodes, u32 left, u32 right),
    the name entries by tree index (0x80 bytes: char[4] extension, char[0x7c] name), then the data entries: Digimon Story Time Stranger's 16 bytes (u64 offset from the data start, u32 length,
    u32 stored length), The Hundred Line's 24 (u64 each). The layout and the entry size are told by the tables ending exactly at the data start, 16 tried first, so Digimon's archives read
    as 16 whatever 24 would give; the 32-bit layout (u16 counts, u32 start) does not end its tables at a 64-bit start"""
    if len(h) < 0x20 or h[:4] != MVGL: return 0
    nt, nn, nd, start = struct.unpack_from('<IIIQ', h, 4)
    tables = 0x20 + nt * 16 + nn * 0x80
    return 16 if tables + nd * 16 == start else 24 if tables + nd * 24 == start else 0

def mvgl_index(f):
    """{'name.ext': (archive offset, length, stored length)} of the 64-bit MVGL archive open in f (mvgl_wide); ValueError for tables that do not fit the file. Names are '\\'-separated paths"""
    f.seek(0); h = f.read(0x20); de = mvgl_wide(h)
    if not de: raise ValueError('not a 64-bit MVGL archive')
    nt, nn, nd, start = struct.unpack_from('<IIIQ', h, 4)
    size = f.seek(0, 2)
    if start > size: raise ValueError(f'its tables take {start:#x} bytes, the file has {size:#x}')
    f.seek(0x20); t = f.read(start - 0x20)
    if len(t) != start - 0x20: raise ValueError(f'its tables take {start:#x} bytes, the file has {0x20 + len(t):#x}')
    at_names, at_data, files = nt * 16, nt * 16 + nn * 0x80, {}
    for k in range(nt):
        idx = struct.unpack_from('<I', t, k * 16 + 4)[0]
        if idx == 0xffffffff: continue
        if idx >= nd or k >= nn: raise ValueError(f'tree entry {k}: data entry {idx} of {nd}, name entry {k} of {nn}')
        nm = t[at_names + k * 0x80:at_names + (k + 1) * 0x80]
        off, n, cn = struct.unpack_from('<QII' if de == 16 else '<QQQ', t, at_data + idx * de)
        files[nm[4:].split(b'\0')[0].decode('latin1') + '.' + nm[:4].rstrip(b'\0 ').decode('latin1')] = (start + off, n, cn)
    return files

class Archive:
    def __init__(self, path):
        self.f = open(path, 'rb')
        magic, nt, nn, nd, self.start, self.size = struct.unpack('<4sHHIII', self.f.read(0x14))
        if magic != b'MDB1': raise ValueError('%s: not an MVGL archive' % path)
        tree, names, data = self.f.read(nt * 8), self.f.read(nn * 0x40), self.f.read(nd * 12)
        self.files = {}   # 'name.ext' → (offset, length, stored length)
        for k in range(nt):
            idx = struct.unpack_from('<H', tree, k * 8 + 2)[0]
            if idx == 0xffff: continue
            ext = names[k * 0x40:k * 0x40 + 4].rstrip(b'\0 ').decode('latin1')
            name = names[k * 0x40 + 4:(k + 1) * 0x40].split(b'\0')[0].decode('latin1')
            off, n, cn = struct.unpack_from('<III', data, idx * 12)
            self.files[name + '.' + ext] = (self.start + off, n, cn)

    def read(self, name):
        off, n, cn = self.files[name]
        self.f.seek(off); b = self.f.read(cn)
        return doboz(b) if cn < n else b


if __name__ == '__main__':
    if len(sys.argv) >= 3 and sys.argv[1] == 'list':
        a = Archive(sys.argv[2])
        for nm, (off, n, cn) in sorted(a.files.items()):
            if len(sys.argv) < 4 or nm.endswith('.' + sys.argv[3]): print('%s\t%d\t%d' % (nm, n, cn))
    elif len(sys.argv) == 5 and sys.argv[1] == 'get':
        open(sys.argv[4], 'wb').write(Archive(sys.argv[2]).read(sys.argv[3]))
    else:
        sys.exit(__doc__ or 'usage: mvgl.py list <archive> [ext] | get <archive> <name.ext> <out>')
