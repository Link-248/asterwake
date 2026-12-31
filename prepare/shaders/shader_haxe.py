"""Haxe serialized byte strings containing one NVN program and optional reflection data."""
import base64
import re
import struct

import unmarked
from scan_windows import finditer
from shader_key import CTL_MAGIC
from shader_sections import gen_ctl, gen_header

# Bytes 3..6 of a serialized stage are the high size byte and the first three
# control bytes. Their six base64 digits also include the top bits of byte 7.
MARK = base64.b64encode(b'\0' + CTL_MAGIC)[:6]
STRING = re.compile(rb's([1-9][0-9]{2,7}):[A-Za-z0-9%:]{4}' + MARK)


def program(text, stage):
    if re.search(rb'[^A-Za-z0-9%:]', text): return None
    raw = base64.b64decode(text + b'=' * (-len(text) % 4), altchars=b'%:', validate=True)
    own, = struct.unpack_from('<I', raw)
    if raw[4:8] != CTL_MAGIC or own + 8 > len(raw): return None
    n, = struct.unpack_from('<I', raw, 4 + own)
    k = 8 + own
    if k + n > len(raw): return None
    ctl, code = raw[4:k - 4], raw[k:k + n]
    if gen_ctl(ctl, 0, legacy=True) != (own, n): return None
    st = stage(ctl, code, False)
    if not st or not ctl[4] and not gen_header(ctl, code, st): return None
    return st, ctl, code


def haxe(d, label, state, stage):
    if label != 'main' and not label.endswith('/main') and not label.startswith('main@'): return
    remaining = min(unmarked.FILE_BYTES, state.left)
    for i, match in enumerate(finditer(STRING, d)):
        where = f'{label}#{match.start():#x}'
        start, length = match.end() - 4 - len(MARK), int(match[1])
        if i >= unmarked.FILE_TRIES or length > min(unmarked.STREAM_BYTES, remaining):
            state.short.append(f'{where}: Haxe byte strings exceed the decode budget')
            return
        remaining -= length
        state.left -= length
        item = None
        if start + length <= len(d) and length % 4 != 1:
            item = program(d[start:start + length], stage)
        if item: yield (where, *item)
        else: state.short.append(f'{where}: invalid Haxe shader string')
