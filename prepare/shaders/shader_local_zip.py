"""Independent ZIP entries in an executable or a numbered store with no usable central directory."""
import re
import struct
import zlib

import split_config
import split_decoder
import unmarked
from romfs import open, os
from scan_windows import finditer
from shader_key import CTL_MAGIC, compute_facts
from shader_program import STAGES, record_problem
from shader_sections import gen_header

LOCAL = b'local-zip'
SIGNATURE = b'PK\x03\x04'
HEADER = struct.Struct('<4sHHH4xIIIHH')
# A stage and a 16-digit identifier. The wrapper inside must independently identify the stage.
NAME = re.compile(rb'([VHDGPC]S)\.[\da-fA-F]{16}\.shader')
ENTRY = re.compile(rb'PK\x03\x04.{26}' + NAME.pattern, re.DOTALL)
WRAPPER = struct.pack('<I', 0xc69e1ce8)
OVERLAP = HEADER.size + 26 - 1
WINDOW = 4 << 20


def store(label):
    if len(label) > 2 and label[-3] not in '/\\': return False
    name = label[-2:]
    return len(name) == 2 and name.isascii() and name.isalnum() and name.upper() == name


def ranges(path, rel, size):
    step = split_config.WORKER_FILE
    for start in range(0, size, step):
        yield path, rel, (LOCAL, start, min(step, size - start), size)


def starts_with_entry(source):
    source.seek(0)
    return ENTRY.match(source.read(OVERLAP + 1))


def local_jobs(files, *, want):
    # Only a store family with its own index can take a whole file away from the general scan.
    # A lone matching entry can share its file with ordinary programs.
    roots = set()
    for path, rel in files:
        if not (rel == '0A' or rel.endswith('/0A')): continue
        with open(path, 'rb') as stream:
            if stream.read(4) == b'\xbf\xb3\x00\xaa': roots.add(rel.rpartition('/')[0])
    jobs, taken = [], set()
    step = split_config.WORKER_FILE
    for path, rel in files:
        if rel.rpartition('/')[0] not in roots or want is not None and rel not in want: continue
        size = os.path.getsize(path)
        if size <= step: continue
        jobs.extend(ranges(path, rel, size))
        taken.add(path)
    return jobs, taken


def unpack(payload, method, length):
    if method == 27:
        try: return split_decoder.oodle(payload, length)
        except SystemExit as e: raise ValueError(str(e).removeprefix('[RED] ')) from e
    if method != 8: raise ValueError(f'unsupported ZIP method {method}')
    inflater = zlib.decompressobj(-15)
    raw = inflater.decompress(payload, length + 1)
    if not inflater.eof or inflater.unused_data: raise ValueError('inconsistent deflate extent')
    return raw


def program(raw, name, stage):
    if len(raw) < 24: raise ValueError('short local shader wrapper')
    slot, own, n = struct.unpack_from('<3I', raw, 4)
    if raw[:4] != WRAPPER or slot >= len(STAGES) or 24 + own + n != len(raw):
        raise ValueError('invalid local shader wrapper')
    if not 0x760 <= own < 0x10000 or not 0x90 <= n < 1 << 24:
        raise ValueError('short or oversized local shader')
    ctl, code = raw[24:24 + own], raw[24 + own:]
    if (ctl[:4] != CTL_MAGIC or ctl[4:8] not in (bytes(4), b'\1\0\0\0')
            or struct.unpack_from('<I', ctl, 32)[0] != own or record_problem(ctl, code)):
        raise ValueError('invalid local shader control')
    kind = STAGES[slot]
    if (kind != name.decode('ascii').lower() or stage(ctl, code, False) != kind
            or not gen_header(ctl, code, kind) or kind == 'cs' and (n < 0x110 or compute_facts(ctl)['shared'] > 0xffffffff)):
        raise ValueError('inconsistent local shader stage')
    return kind, ctl, code


def entries(data, base, owned, tail, label, state, stage):
    # An unindexed scan has the same extra work limit as any other loose search.
    # Indexed stores use the range's running allowance across windows.
    left = state.left if tail else min(unmarked.FILE_BYTES, state.left)
    for i, m in enumerate(finditer(ENTRY, data)):
        if m.start() >= owned: break
        where = f'{label}#ZIP@{base + m.start():#x}'
        if not tail and i >= unmarked.FILE_TRIES:
            state.short.append(f'{where}: local ZIP entry limit')
            state.invalid += 1
            return
        _, version, flags, method, crc, stored, size, length, extra = HEADER.unpack_from(data, m.start())
        try:
            if version != 20 or flags or length != 26: raise ValueError('invalid local ZIP header')
            if not 0 < stored <= unmarked.FILE_RECORD_BYTES or not 24 <= size <= min(unmarked.FILE_RECORD_BYTES, left):
                raise ValueError('local ZIP extent exceeds budget')
            start = m.end() + extra
            if start + stored <= len(data): payload = data[start:start + stored]
            elif tail: payload = tail(base + start, stored)
            else: raise ValueError('truncated local ZIP payload')
            if len(payload) != stored: raise ValueError('short local ZIP payload')
            left -= size
            state.left -= size
            raw = unpack(payload, method, size)
            if len(raw) != size or zlib.crc32(raw) != crc: raise ValueError('local ZIP size or CRC mismatch')
            item = program(raw, m[1], stage)
            del payload, raw
            yield where, *item
        except (ValueError, zlib.error) as error:
            state.short.append(f'{where}: {error}')
            state.invalid += 1
            if state.invalid >= unmarked.FILE_TRIES: return


def scan_range(path, rel, job, state, stage):
    _, offset, size, limit = job
    with open(path, 'rb') as source:
        def read_at(start, length):
            if start >= limit: return b''
            source.seek(start)
            return source.read(min(length, limit - start))
        for start in range(offset, offset + size, WINDOW):
            owned = min(WINDOW, offset + size - start)
            data = read_at(start, owned + OVERLAP)
            if len(data) < owned: raise ValueError(f'short local ZIP range at {start:#x}')
            yield from entries(data, start, owned, read_at, '/' + rel, state, stage)
            if state.invalid >= unmarked.FILE_TRIES: break
