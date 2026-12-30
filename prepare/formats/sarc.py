"""Nintendo SARC archives and their zstd dictionary members."""
import struct
from archive_fields import field, red


def sarc_members(d, label='SARC'):
    """(name, bytes) of each member of a SARC: the header, SFAT (its entries), SFNT (the names), then the data, where every member lies. A member range outside the data
    (one spanning the whole archive would be scanned as the archive again, without end) is a damaged archive"""
    # NRO collection reads just dictionary payloads. Keep its struct errors and omit the name and bounds checks.
    if label is None:
        hl, _, _, doff = struct.unpack_from('<HHII', d, 4)
        n = struct.unpack_from('<H', d, hl + 6)[0]
    else:
        hl, _, _, doff = field(d, '<HHII', 4, f'{label} SARC header')
        n = field(d, '<H', hl + 6, f'{label} SFAT header')[0]
    names = hl + 12 + 16 * n + 8
    if label is not None and not names <= doff <= len(d): red(f'{label}: SARC data at {doff:#x}, its {n} entries and the names end at {names:#x}, the archive at {len(d):#x}')
    for i in range(n):
        at = hl + 12 + 16 * i
        if label is None:
            s, e = struct.unpack_from('<II', d, at + 8)
            yield None, d[doff + s:doff + e]
            continue
        _, attr, s, e = struct.unpack_from('<IIII', d, at)
        if not s <= e <= len(d) - doff: red(f'{label}: SARC member {i} at {s:#x}..{e:#x} of the data lies outside its {len(d) - doff:#x} bytes')
        if attr >> 24:   # up to the name's own NUL: splitting the rest of the archive per member was quadratic (Fire Emblem Fortune's Weave's Layout/Common.arc.zst: 6 minutes)
            o = names + (attr & 0xffffff) * 4; z = d.find(b'\0', o)
            nm = d[o:z if z >= 0 else len(d)].decode('utf-8', 'replace')
        else: nm = f'#{i}'
        yield nm, d[doff + s:doff + e]
