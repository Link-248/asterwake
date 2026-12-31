"""An MT sidecar orders sibling files belonging to one plain or raw deflate stream."""
from itertools import chain
import posixpath
import zlib

from romfs import open, os
from shader_phyre import clusters
from split_decoder import ForParent
import split_config
import unmarked

MT = b'mt.index'
STEP = 64 << 10


def parts(path, rel, files):
    folder = posixpath.dirname(rel)
    with open(path, 'rb') as stream:
        data = stream.read(256 * unmarked.FILE_LENGTHS + 1)
    used, paths, at = set(), [], 0
    while at < len(data):
        end = at + 1 + data[at]
        if end > len(data) or len(paths) >= unmarked.FILE_LENGTHS: raise ValueError('invalid MT index size')
        name = data[at + 1:end].decode('ascii')
        if not name.endswith('.mt') or any(ch in name for ch in '/\\:\0'):
            raise ValueError('invalid MT sibling name')
        part = files.get(posixpath.join(folder, name))
        if not part or part in used: raise ValueError(f'missing or repeated MT part {name}')
        used.add(part)
        paths.append(part)
        at = end
    if not paths: raise ValueError('empty MT index')
    return tuple(paths)


def mt_jobs(files):
    """Resolve only paths already in the scan. A bad index must not claim unrelated siblings."""
    lookup = {rel: p for p, rel in files}
    jobs, taken = [], set()
    for p, rel in files:
        if not rel.endswith('.mt.index'): continue
        try:
            paths = parts(p, rel, lookup)
            if not taken.isdisjoint(paths): raise ValueError('MT part belongs to another index')
            taken.update(paths)
            job = MT, paths, None
        except ValueError as e:
            job = MT, (), str(e)
        jobs.append((p, rel, job))
        taken.add(p)
    return jobs, taken


def chunks(stream):
    while data := stream.read(STEP): yield data


def volumes(paths):
    for path in paths:
        with open(path, 'rb') as part:
            yield from chunks(part)


def inflate(blocks):
    decoder, left = zlib.decompressobj(-15), min(unmarked.STREAM_BYTES, unmarked.FILE_BYTES)
    for data in blocks:
        while data:
            raw = decoder.decompress(data, min(STEP, left + 1))
            if decoder.unused_data: raise ValueError('trailing MT data')
            left -= len(raw)
            if left < 0: raise ValueError('MT stream exceeds decode budget')
            if raw: yield raw
            data = decoder.unconsumed_tail
    if not decoder.eof: raise ValueError('unfinished MT deflate stream')


def ordered(paths, error):
    if error: raise ValueError(error)
    sizes = [os.path.getsize(p) for p in paths]
    if min(sizes) <= 0 or sum(sizes) > unmarked.FILE_INPUT: raise ValueError('invalid MT part sizes')
    if split_config.IN_WORKER and sum(sizes) >= min(split_config.LARGE_FILE, split_config.WORKER_LARGEST):
        raise ForParent
    blocks, head = volumes(paths), bytearray()
    while len(head) < 4:
        block = next(blocks, None)
        if not block: raise ValueError('short MT stream')
        head += block
    source = chain((head,), blocks)
    yield from source if head[:4] == b'RYHP' else inflate(source)


def mt_file(stream, start, size, label, found):
    """A loose .mt can also be an ordinary material. Require a decoded NVN cluster before claiming it."""
    prefix = start + stream.read(256 - len(start))
    try:
        head = zlib.decompressobj(-15).decompress(prefix, 16)
    except zlib.error:
        head = b''
    if head[:4] != b'RYHP' or head[12:16] != b' NVN':
        stream.seek(16)
        return NotImplemented
    return clusters(loose(stream, prefix, size), label, found)


def loose(stream, prefix, size):
    if size > unmarked.FILE_INPUT: raise ValueError('MT file exceeds input budget')
    yield from inflate(chain((prefix,), chunks(stream)))
