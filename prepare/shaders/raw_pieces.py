"""Raw deflate and independent LZ4 pieces with exact length words, within the trial allowance."""
import re
import struct

import chunk_tables
import unmarked
from decomp import lz4_append
from shader_glslc import glslc_layout, glslc_section
from shader_pieces import GLSLC


# The high byte of two nonzero sizes, up to 16 MiB. Look only in the prefix.
_PAIR = re.compile(rb'(?s)\0(?<!\0{4})(?=...\0)(?!\0{4})')
_SIZE = re.compile(rb'\0(?<=[\0-\x3f]\0)(?<!\0{4})')


def possible(prefix, size):
    """After a failed mapping, defer possible runs to the bounded trial reader."""
    for match in _PAIR.finditer(prefix, 3, unmarked.BACK):
        a, b = struct.unpack_from('<II', prefix, match.start() - 3)
        if a != b and min(a, b) <= min(unmarked.BLOCK_BYTES, size - match.end() - 4): return True
    for match in _SIZE.finditer(prefix, 3, unmarked.BACK):
        start = match.end()
        stored = struct.unpack_from('<I', prefix, start - 4)[0]
        if start + stored > size: continue
        if start + min(stored, 24) > len(prefix): return True
        if maybe_deflate(memoryview(prefix)[start:start + stored]): return True
    return False


def maybe_deflate(block):
    # Fixed Huffman blocks can encode a one-byte piece in three bytes. Never
    # look into the next piece's length words to validate the last literal.
    if len(block) < 5: return len(block) >= 2 and (block[0] >> 1 & 3) == 1
    return unmarked.deflate_start(block, 0)


def plausible(d, start, stored):
    return stored <= unmarked.BLOCK_BYTES and (unmarked.lz4_start(d, start, start + stored)
                                              or maybe_deflate(memoryview(d)[start:start + stored]))


def spans(d, start, reverse, remaining):
    """Validate a whole run before trying a codec, including both possible size orders."""
    blocks = []
    while start + 8 < len(d) and len(blocks) < min(remaining, unmarked.FILE_TRIES):
        raw, stored = struct.unpack_from('<II', d, start)
        if reverse: raw, stored = stored, raw
        start += 8
        if not 0 < stored <= unmarked.BLOCK_BYTES or not 0 < raw <= unmarked.STREAM_BYTES: break
        if start + stored > len(d) or not blocks and raw == stored: break
        if not blocks and not plausible(d, start, stored): break
        blocks.append((start, stored, raw))
        start += stored
        if start == len(d): return blocks, len(blocks)
    return None, len(blocks) + 1


def deflate_spans(d, end, left):
    """No expanded sizes. Validate every stored extent before the first decode."""
    for match in _SIZE.finditer(d, 3, end):
        pos = match.end() - 4
        blocks = []
        while pos + 4 < len(d) and len(blocks) < unmarked.FILE_TRIES:
            if left <= 0: return None, left
            left -= 1
            size = struct.unpack_from('<I', d, pos)[0]
            pos += 4
            if not 0 < size <= unmarked.BLOCK_BYTES or pos + size > len(d): break
            if not maybe_deflate(memoryview(d)[pos:pos + size]): break
            blocks.append((pos, size, None))
            pos += size
            if pos == len(d): return blocks, left
    return None, left


def candidates(d, budget):
    end = min(len(d), unmarked.BACK, budget.look)
    single, left = deflate_spans(d, end, budget.lengths)
    for match in _PAIR.finditer(d, 3, end):
        pos = match.start() - 3
        # A deflate block often ends with a zero. Its last bytes are not
        # an expanded length for the next member of a one-word run.
        if single and pos + 8 > single[0][0]: break
        for reverse in (False, True):
            if left <= 0: return
            blocks, spent = spans(d, pos, reverse, left)
            left -= spent
            if not blocks: continue
            budget.marker(end)
            budget.lengths = left
            yield blocks
            return
    if left < budget.lengths:
        table = chunk_tables.frame_table(d, GLSLC, plausible)
        if table is not None:
            budget.marker(end)
            blocks = list(table)
            if len(blocks) > left: raise unmarked.FileLimit('file LZ4 lengths')
            budget.lengths = left - len(blocks)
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
        budget.lengths = left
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
