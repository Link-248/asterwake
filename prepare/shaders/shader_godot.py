"""Pair full GLSLC frames within one indexed NVN shader cache variant."""
import bisect
import struct

import unmarked
from decomp import ZSTD_MAGIC
from shader_generic import gen_add, generic_programs
from shader_pieces import GLSLC


def word(d, pos, end):
    if pos + 4 > end: raise ValueError('short cache directory')
    return struct.unpack_from('<I', d, pos)[0]


def caches(d):
    if len(d) < 40: raise ValueError('short PCK header')
    flags, base, index = struct.unpack_from('<IQQ', d, 20)
    if flags != 2 or not 40 <= base <= index <= len(d) - 4:
        raise ValueError('invalid PCK directory')
    count, at = word(d, index, len(d)), index + 4
    if count > (len(d) - at) // 40: raise ValueError('invalid PCK member count')
    entries = []
    for _ in range(count):
        size = word(d, at, len(d))
        at += 4
        if not 0 < size <= 65536 or at + size + 36 > len(d): raise ValueError('invalid PCK name length')
        name = d[at:at + size].rstrip(b'\0').removeprefix(b'res://')
        at += size
        off, length, flags = struct.unpack_from('<QQ16xI', d, at)
        at += 36
        if name.startswith(b'.godot/shader_cache/') and name.endswith(b'.nvn.cache'):
            start = base + off
            if flags or length < 12 or start + length > index: raise ValueError('invalid PCK cache range')
            if len(entries) >= unmarked.FILE_LENGTHS: raise ValueError('too many PCK caches')
            entries.append((start, start + length))
    entries.sort()
    if any(a[1] > b[0] for a, b in zip(entries, entries[1:])): raise ValueError('overlapping PCK caches')
    return entries


def variants(d):
    spans = []
    for start, end in caches(d):
        if d[start:start + 8] != b'GDSC\x04\0\0\0': raise ValueError('unsupported PCK shader cache')
        count = word(d, start + 8, end)
        at = start + 12
        if count > (end - at) // 4: raise ValueError('invalid variant count')
        for _ in range(count):
            size = word(d, at, end)
            at += 4
            if not size: continue
            if size < 16 or at + size > end or d[at:at + 16] != b'GRSC\x02\0\0\0NVNC\x02\0\0\0':
                raise ValueError('invalid PCK shader variant')
            if len(spans) >= unmarked.FILE_LENGTHS: raise ValueError('too many shader variants')
            spans.append((at, at + size))
            at += size
        if at != end: raise ValueError('unexpected PCK shader data')
    return spans


class Specializations:
    """Observe the normal scan once. Independent stages survive an ambiguous or invalid pairing."""
    def __init__(self, data, spans):
        self.data, self.spans, self.seen, self.bad = data, spans, {}, set()
        self.start = [a for a, _ in spans]
        self.issue = None

    def observe(self, at, length, raw, programs):
        if not self.spans or not raw.startswith(GLSLC) or self.data[at:at + 4] != ZSTD_MAGIC: return
        index = bisect.bisect_right(self.start, at) - 1
        if index < 0: return
        base, end = self.spans[index]
        if at >= end or at - base < 32 or (at - base) % 4: return
        key, stored, codec, size = struct.unpack_from('<4I', self.data, at - 16)
        if len(self.seen) + len(self.bad) >= unmarked.FILE_LENGTHS:
            self.issue = 'too many PCK specializations'
            self.spans = ()
            self.seen.clear()
            return
        group = (base, key)
        if (length != stored or at + length > end or codec != 1 or len(raw) != size or size < 80
                or word(raw, 68, size) != size or len(programs) != 1):
            self.issue = f'invalid PCK specialization at {at:#x}'
        else:
            where, stage, _, _ = programs[0]
            if stage not in ('vs', 'ps'): return
            members = self.seen.setdefault(group, {})
            if stage not in members:
                members[stage] = where
                return
            self.issue = f'ambiguous PCK specialization at {at:#x}'
        self.bad.add(group)

    def paired(self, label, programs):
        names = {}
        for (base, key), members in self.seen.items():
            if (base, key) in self.bad or len(members) != 2: continue
            for origin in members.values(): names[origin] = f'{label}#var{base:x}.{key:x}'
        for source, st, ctl, code in programs:
            yield names.get(source, source), st, ctl, code


def godot(d, label, found):
    if d[:8] != b'GDPC\x03\0\0\0': return NotImplemented
    try: groups = Specializations(d, variants(d))
    except ValueError as error:
        groups = Specializations(d, [])
        groups.issue = str(error)
    if not groups.spans and not groups.issue: return NotImplemented
    programs, short = generic_programs(d, label, readers=False, frame=groups.observe)
    gen_add(found, groups.paired(label, programs))
    if short or groups.issue: raise ValueError(short or groups.issue)
