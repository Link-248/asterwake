"""Encode verified SPIR-V transformations as instructions copied from the owner's module and optimizer edits."""
import argparse
import difflib
import hashlib
import struct
from pathlib import Path

HEADER = struct.Struct('<4sI')
ENTRY = struct.Struct('<32s32sIIII')
COPY = 1 << 31

def instructions(data):
    words = struct.unpack('<%dI' % (len(data) // 4), data)
    if len(words) < 5 or words[0] != 0x07230203:
        raise ValueError('expected SPIR-V')
    # Each header word is independent, so later changes to bound need no copy of the module header.
    ins = [data[i*4:i*4+4] for i in range(5)]
    i = 5
    while i < len(words):
        size = words[i] >> 16
        if not size or i + size > len(words):
            raise ValueError('invalid instruction')
        ins.append(data[i*4:(i+size)*4])
        i += size
    return ins

def encode(before, after):
    original, target = instructions(before), instructions(after)
    positions, one, at = [], {}, 0
    for instruction in original:
        positions.append(at)
        one.setdefault(instruction, at)
        at += len(instruction) // 4
    result, copied = [], []
    def copy(pos, count):
        if copied and copied[-1][0] + copied[-1][1] == pos:
            copied[-1][1] += count
        else:
            copied.append([pos, count])
    def flush():
        for pos, count in copied:
            result.append(struct.pack('<II', COPY | count, pos))
        copied.clear()
    cursor = 0
    literals = bytearray()
    def literal_done():
        if literals:
            result.extend((struct.pack('<I', len(literals) // 4), bytes(literals)))
            literals.clear()
    for i, j, n in difflib.SequenceMatcher(None, original, target).get_matching_blocks():
        for ins in target[cursor:j]:
            if ins in one:
                literal_done()
                copy(one[ins], len(ins)//4)
            else:
                flush()
                literals.extend(ins)
        literal_done()
        if n:
            copy(positions[i], sum(map(len, original[i:i+n]))//4)
        cursor = j+n
    flush()
    return b''.join(result)

def build(pairs):
    rows, payload = [], bytearray()
    for before, after in pairs:
        out = encode(before, after)
        # Raw edit streams compress together in the APK, but are individually readable on the GPU startup path.
        rows.append((hashlib.sha256(before).digest(), hashlib.sha256(after).digest(),
                     len(before), len(after), len(payload), len(out)))
        payload.extend(out)
    rows.sort(key=lambda r: (r[2], r[0]))
    if len({r[0] for r in rows}) != len(rows):
        raise ValueError('two transformations for the same input')
    return HEADER.pack(b'SED1', len(rows))+b''.join(ENTRY.pack(*r) for r in rows)+payload

if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dest',type=Path)
    parser.add_argument('modules',type=Path,nargs='+',help='alternating original and validated optimized modules')
    args=parser.parse_args()
    if len(args.modules)%2:parser.error('expected pairs')
    args.dest.write_bytes(build((a.read_bytes(),b.read_bytes()) for a,b in zip(args.modules[::2],args.modules[1::2])))
