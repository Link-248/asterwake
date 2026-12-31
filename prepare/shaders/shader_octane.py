"""ZIP with an eight-byte index per member before the first local header."""
import struct

from shader_generic import gen_stage, gen_why
from shader_key import CTL_MAGIC
from shader_program import CS_MAGIC, GFX_MAGIC

OCTANE = b'PK\xff\xff'


def check_prefix(source, infos):
    if not infos or not infos[0].header_offset: return
    source.seek(0)
    prefix = source.read(8)
    if prefix[:4] != OCTANE: return
    count = int.from_bytes(prefix[4:], 'little')
    if count != len(infos) or 8 + count * 8 != min(i.header_offset for i in infos):
        raise ValueError('inconsistent indexed ZIP prefix')


def octane(data, label):
    """Both the directory and the repeated control length fix the exact code interval."""
    if data[8:12] != CTL_MAGIC: return
    own, = struct.unpack_from('<Q', data)
    start = 8 + own
    if not 0x760 <= own < 0x10000 or start >= len(data):
        raise ValueError('invalid indexed ZIP control length')
    ctl, code = data[8:start], data[start:]
    if struct.unpack_from('<I', ctl, 4)[0] not in (0, 1) or struct.unpack_from('<I', ctl, 32)[0] != own:
        raise ValueError('inconsistent indexed ZIP control')
    stage = gen_stage(ctl, code, True)
    if not stage or gen_why(stage, ctl, code): raise ValueError('inconsistent indexed ZIP shader')
    if code[:4] == GFX_MAGIC:
        word, = struct.unpack_from('<I', code, 0x30)
        if word >> 5 & 31 != 3: raise ValueError('invalid indexed ZIP graphics header')
    elif code[:4] != CS_MAGIC and not any(code):
        raise ValueError('empty indexed ZIP compute program')
    return label, stage, ctl, code
