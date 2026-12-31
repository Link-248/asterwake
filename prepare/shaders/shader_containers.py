"""Readers of complete buffers in the generic scan. A tentative match can decline the file."""
import chunk_tables
from scan_errors import Lost
from shader_generic import gen_add, generic_programs
from shader_pieces import GLSLC


def chunked(d, label, found):
    if d[:4] == b'FZLC' and d[8:12] == bytes(4):
        print(f'[RED] {label}: FZLC prefix without a piece directory', flush=True)
        return
    pieces = chunk_tables.fzlc(d) if d[:4] == b'FZLC' else chunk_tables.frame_table(d, GLSLC) or chunk_tables.plain_run(d, GLSLC)
    if pieces is None: return NotImplemented
    programs, short = generic_programs(d, label, pieces=pieces)
    gen_add(found, programs)
    if short: raise ValueError(short)


def read_container(d, label, found, readers):
    for reader in readers:
        lost = Lost()
        with lost.part(label):
            extra = reader(d, label, found)
            if extra is NotImplemented: continue
            return extra
        return lost.extra()
    return NotImplemented
