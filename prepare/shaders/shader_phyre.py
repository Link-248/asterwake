"""NVN Phyre clusters. Object descriptors name the control blob and the code that follows it."""
import os
import struct

import unmarked
from scan_errors import Lost
from shader_generic import Held, gen_add, gen_stage, gen_why
from shader_key import CTL_MAGIC
from shader_objects import phyre_shaders
from shader_program import GFX_MAGIC
from shader_sections import gen_ctl, gen_header

PROGRAMS = {
    b'PShaderVertexProgram': 'vs', b'PShaderFragmentProgram': 'ps',
    b'PShaderGeometryProgram': 'gs', b'PShaderHullProgram': 'hs',
    b'PShaderDomainProgram': 'ds', b'PShaderComputeProgram': 'cs',
}


class Blocks:
    """Read through a sequence of decoded blocks. Keep only a partial field and the current block."""
    def __init__(self, blocks):
        self.blocks, self.rest = iter(blocks), memoryview(b'')

    def read(self, n, *, optional=False):
        if n > unmarked.FILE_RECORD_BYTES: raise ValueError('Phyre section exceeds record budget')
        buf = bytearray()
        while n:
            if not self.rest:
                chunk = next(self.blocks, None)
                if chunk is None:
                    if optional and not buf: return
                    raise ValueError('truncated Phyre cluster')
                self.rest = memoryview(chunk)
            size = min(n, len(self.rest))
            buf += self.rest[:size]
            self.rest = self.rest[size:]
            n -= size
        return buf


def directories(source, header):
    length, size, platform, count = struct.unpack_from('<II4sI', header, 4)
    if (header[:4] != b'RYHP' or length < 92 or size < 32 or platform != b' NVN'
            or count > unmarked.FILE_LENGTHS):
        raise ValueError('invalid Phyre header')
    source.read(length - len(header))
    ns = source.read(size)
    order, _, types, classes, members, names = struct.unpack_from('<6I', ns)
    first = 32 + types * 4
    strings = first + classes * 36 + members * 24
    if order != 0x01020304 or strings + names > size:
        raise ValueError('invalid Phyre class table')
    table = source.read(36 * count)
    for i in range(count):
        cid, n, total, objects, arrays = struct.unpack_from('<5I', table, 36 * i)
        if not 1 <= cid <= classes or objects + arrays != total:
            raise ValueError(f'invalid Phyre instance list {i}')
        stride, name = struct.unpack_from('<2I', ns, first + (cid - 1) * 36 + 4)
        end = ns.find(b'\0', strings + name, strings + names)
        if end < 0: raise ValueError(f'missing Phyre class name {cid}')
        stage = PROGRAMS.get(bytes(ns[strings + name:end]))
        yield stage, stride & 0xfffffff, n, objects, arrays


def spans(data, stride, n, objects):
    if stride < 9 or n * stride > objects or n > unmarked.FILE_PROGRAMS:
        raise ValueError('invalid Phyre object stride')
    pos = objects
    for i in range(n):
        blob, size = struct.unpack_from('<IxI', data, i * stride)
        code = pos + ((blob + 15) & ~15)
        end = code + ((size + 15) & ~15)
        if blob < 0x760 or size < 8 or end > len(data):
            raise ValueError(f'invalid Phyre object {i}')
        yield pos, blob, code, size
        pos = end
    if pos != len(data): raise ValueError('Phyre data outside the instance array')


def program(data, c, blob, k, n, stage):
    sizes = gen_ctl(data, c, legacy=True)
    if data[c:c + 4] != CTL_MAGIC or not sizes or sizes[0] > blob or sizes[1] != n:
        raise ValueError('Phyre control and object sizes disagree')
    ctl, code = bytes(data[c:c + sizes[0]]), bytes(data[k:k + n])
    if (gen_stage(ctl, code, True) != stage or gen_why(stage, ctl, code, probe=True)
            or stage != 'cs' and not gen_header(ctl, code, stage)):
        raise ValueError('Phyre class and shader disagree')
    return ctl, code


def clusters(blocks, label, found):
    if os.environ.get('DM_SPLIT_NVN') == '2': return
    lost, source, programs = Lost(), Blocks(blocks), Held()
    space, count, index = unmarked.FILE_RECORD_BYTES, unmarked.FILE_PROGRAMS, 0
    with lost.part(label):
        while (header := source.read(20, optional=True)) is not None:
            index += 1
            if index > unmarked.FILE_LENGTHS: raise ValueError('too many Phyre clusters')
            for i, (stage, stride, n, objects, arrays) in enumerate(directories(source, header)):
                size = objects + arrays
                data = source.read(size)
                where = f'{label}#cluster{index}.{i}'
                if not stage or data[objects:objects + 4] == GFX_MAGIC:
                    # Older effects have code first. Restrict their search to this array.
                    old = phyre_shaders(bytes(data[objects:]), where)
                    if stage and n and not old: raise ValueError(f'{where}: missing Phyre control')
                    count -= len(old)
                    space -= sum(len(c) + len(k) for _, _, c, k in old)
                    if count < 0 or space < 0: raise ValueError('Phyre program budget exceeded')
                    programs += old
                    del data
                    continue
                count -= n
                space -= size
                if count < 0 or space < 0: raise ValueError('Phyre program budget exceeded')
                with lost.part(where):
                    ranges = list(spans(data, stride, n, objects))
                    for j, span in enumerate(ranges):
                        part = f'{where}.{j}'
                        with lost.part(part):
                            ctl, code = program(data, *span, stage)
                            programs.append((part, stage, ctl, code))
                del data
        gen_add(found, programs)
    return lost.extra()
