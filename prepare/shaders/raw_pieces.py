"""Raw deflate and independent LZ4 pieces with exact length words, within the trial allowance."""
import re
import struct

import chunk_tables
import piece_lengths
import unmarked
from decomp import lz4_append
from shader_glslc import glslc_layout, glslc_section
from shader_pieces import GLSLC


def lengths(source, end, left):
    return piece_lengths.Chains(source, end, left, unmarked.FILE_TRIES, unmarked.BLOCK_BYTES, unmarked.STREAM_BYTES)


def possible(prefix, size, stream):
    """Only defer for chains and tables whose lengths account for all bytes up to EOF."""
    source = piece_lengths.Source(prefix, size, stream)
    runs = lengths(source, min(len(prefix), unmarked.BACK), unmarked.FILE_LENGTHS)
    try:
        if len(prefix) == size and not source.possible(GLSLC, len(prefix)): return False
        for blocks in runs.singles():
            if all(header(source, block) for block in blocks): return True
        for blocks in runs.pairs():
            if header(source, blocks[0]): return True
        return next(chunk_tables.tables(source), None) is not None or chunk_tables.plain_run(source, GLSLC) is not None
    except EOFError:
        return True  # a short read must reach the ordinary reader's error handling
    finally:
        stream.seek(len(prefix))


def header(source, block):
    at, stored, raw = block
    if at + stored <= len(source.data):
        if raw is not None: return plausible(source.data, at, stored)
        return maybe_deflate(memoryview(source.data)[at:at + stored])
    # A raw LZ4 token can name literals far beyond the prefix. The chain already
    # reaches EOF. Do not read the literal payload here just to check its offset.
    if raw is not None: return True
    head = source.read(at, min(stored, 24))
    if stored < 5: return maybe_deflate(head)
    return unmarked.deflate_start(head, 0, stored)


def maybe_deflate(block):
    # Fixed Huffman blocks can encode a one-byte piece in three bytes. Never
    # look into the next piece's length words to validate the last literal.
    if len(block) < 5: return len(block) >= 2 and (block[0] >> 1 & 3) == 1
    return unmarked.deflate_start(block, 0)


def plausible(d, start, stored):
    return stored <= unmarked.BLOCK_BYTES and (unmarked.lz4_start(d, start, start + stored)
                                              or maybe_deflate(memoryview(d)[start:start + stored]))


def framed_or_plain(d):
    """Look for both kinds of length prefix once. The raw reader runs after ordinary formats."""
    source = piece_lengths.Source(d)
    if not source.possible(GLSLC, max(unmarked.BACK, chunk_tables.PREFIX)):
        # Only keep an immutable small input, and only until this file's scan returns.
        if type(d) is bytes and len(d) <= unmarked.BLOCK_BYTES: unmarked.current().no_lengths = d
        return None
    return chunk_tables.frame_table(source, GLSLC) or chunk_tables.plain_run(source, GLSLC)


def candidates(d, budget):
    if budget.no_lengths is d: return
    end = min(len(d), unmarked.BACK, budget.look)
    source = piece_lengths.Source(d)
    if not source.possible(GLSLC, max(unmarked.BACK, chunk_tables.PREFIX)): return
    runs = lengths(source, end, budget.lengths)
    single = next((blocks for blocks in runs.singles() if all(header(source, b) for b in blocks)), None)
    for blocks in runs.pairs(single):
        if header(source, blocks[0]):
            budget.marker(end)
            budget.lengths = runs.left
            yield blocks
            return
    if runs.left < budget.lengths:
        blocks = chunk_tables.frame_table(source, GLSLC, plausible)
        if blocks is not None:
            budget.marker(end)
            if len(blocks) > runs.left: raise unmarked.FileLimit('file LZ4 lengths')
            budget.lengths = runs.left - len(blocks)
            yield blocks
            return
    # A raw size alone is meaningful only for a block ending at EOF. The literal
    # GLSLC magic after its token anchors the start, even if there is no stored size.
    for m in re.finditer(GLSLC, memoryview(d)[:end]):
        for at in (m.start() - 1, m.start() - 2):
            if at < 4 or not 0 < len(d) - at <= unmarked.BLOCK_BYTES: continue
            raw = struct.unpack_from('<I', d, at - 4)[0]
            if not len(d) - at < raw <= budget.stream or not unmarked.lz4_start(d, at, len(d)): continue
            if budget.lengths <= 0: raise unmarked.FileLimit('file LZ4 lengths')
            budget.marker(end)
            budget.lengths -= 1
            yield [(at, len(d) - at, raw)]
            return
    if single:
        budget.marker(end)
        budget.lengths = runs.left
        yield single


def decode(d, start, stored, raw, budget):
    block = memoryview(d)[start:start + stored]
    if stored == raw:
        if budget.begin(0, stored) < raw: raise unmarked.Limit('decoded bytes')
        budget.charge(raw)
        return bytes(block)
    if raw is not None and unmarked.lz4_start(d, start, start + stored):
        data = bytearray()
        room = budget.begin(0, stored)
        try: ok = lz4_append(block, data, room, budget)
        finally: budget.charge(len(data))
        if ok and len(data) == raw: return data
    if not maybe_deflate(block): return None
    result = unmarked.inflate(block, 0, budget)
    if result and result[1] == stored and (raw is None or len(result[0]) == raw): return result[0]


def direct(d, frame, where, budget, visit, short, tail):
    """At a proven frame end, follow a split output or an immediately adjacent program."""
    found, label = False, where
    while frame:
        data, past = frame
        complete = False
        for part, origin in tail.feed(data, where):
            if visit(part, origin, True):
                found = True
                complete = part[:4] == GLSLC and glslc_layout(part, 0)[0] == len(part)
        if past >= len(d) or not (tail.pending or complete): break
        where = f'{label}#deflate@{past:#x}'
        frame = unmarked.inflate(d, past, budget)
    for part, origin in tail.finish(short):
        if visit(part, origin): found = True
    return past if found else 0


def run(d, budget, trial, visit, short, tail):
    """Only submit completed ranges. A rejected size breaks continuity."""
    for blocks in candidates(d, budget):
        found = False
        for at, stored, raw in blocks:
            where = trial(at)
            data = decode(d, at, stored, raw, budget)
            if data is None:
                if found or tail.pending: short.append(f'{where}: invalid compressed piece')
                break
            for part, origin in tail.feed(data, where):
                if visit(part, origin, len(blocks) > 1): found = True
        for part, origin in tail.finish(short):
            if visit(part, origin): found = True
        return found
    return False


def paired(data, where, stages):
    """Only label a variation if the charged and checked loose records match its exact section views."""
    if len(stages) < 2 or data[:4] != GLSLC or glslc_layout(data, 0)[0] != len(data): return stages
    sections = glslc_section(data, 0, len(data))
    if not sections or len(sections) != len(stages) or len({s[1] for s in stages}) != len(stages): return stages
    if all((ctl, code) == section for (_, _, ctl, code), section in zip(stages, sections)):
        return [(where + '#GLSLC@0x0#var', st, ctl, code) for _, st, ctl, code in stages]
    return stages
