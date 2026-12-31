"""Compute networks named by an NVN2 extent table or a movie pack's network span."""
import re
import struct

import unmarked
from shader_key import CTL_MAGIC, compute_facts, nvn2_ctl
from shader_program import check, record_problem

CONTROL = re.compile(re.escape(CTL_MAGIC))


def reject(budget, label, at):
    if budget.issue: return
    budget.issue = f'{label}: invalid network program at {at:#x}'
    print(f'[RED] {budget.issue}', flush=True)


def program(d, at, end, lengths, budget):
    """The control section and code follow one another. The table, when present, must agree with both lengths."""
    if at & 3 or at + 0xbc > end or not nvn2_ctl(d[at:at + 0x48]) or d[at + 0x56] != 5: return
    own, n = struct.unpack_from('<Q12xI', d, at + 0x30)
    if lengths and lengths != (own, n): return
    if not (0xbc <= own < 0x10000 and 16 <= n < 1 << 24 and not n & 15 and at + own + n <= end): return
    ctl = d[at:at + own]
    facts = compute_facts(ctl)
    if not all(facts['local']) or facts['shared'] > 0xffffffff: return
    budget.record(own + n)
    code = d[at + own:at + own + n]
    if check(None, 'cs', ctl, code) or record_problem(ctl, code): return
    return bytes(ctl), bytes(code)


def networks(d, start, end, label, tag):
    """In a bounded network section the control gives both lengths. No descriptor may borrow from a neighbour."""
    view, budget, out = memoryview(d), unmarked.current(), []
    used = start
    for m in CONTROL.finditer(view, start, end):
        at = m.start()
        if at < used or at + 0x57 <= end and view[at + 0x56] != 5: continue
        try:
            if pair := program(view, at, end, None, budget):
                out.append((f'{label}#{tag}@{at - start:#x}', 'cs', *pair))
                used = at + len(pair[0]) + len(pair[1])
            else: reject(budget, label, at)
        except unmarked.Limit:
            reject(budget, label, at)
            break
    return out


def table(d, label):
    """Unwrapped network directory. Validate the entire table before publishing any stage."""
    if len(d) < 32 or d[4:8] != b'\1\0\0\0': return []
    count, _, size, reserved = struct.unpack_from('<4I', d)
    if reserved or not 1 <= count <= 64 or size != 16 * (count + 1) or size > len(d): return []
    view, budget, out = memoryview(d), unmarked.current(), []
    last = size
    for at, own, n, zero in struct.iter_unpack('<4I', view[16:size]):
        if zero or at < last or at + own + n > len(d): return []
        try:
            pair = program(view, at, len(d), (own, n), budget)
        except unmarked.Limit:
            reject(budget, label, at)
            return []
        if not pair: return []
        out.append((f'{label}#ROUL@{at:#x}', 'cs', *pair))
        last = at + own + n
    return out
