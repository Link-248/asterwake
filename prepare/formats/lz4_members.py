"""Deliver selected non-overlapping ranges of a single raw LZ4 block in output order."""
from decomp import lz4_append


HISTORY = 1 << 16   # LZ4 offsets have two bytes


class MemberOutput:
    """Append target for lz4_append. Backreferences see only the rolling dictionary."""
    def __init__(self, ranges, visit):
        self.ranges, self.visit = iter(ranges), visit
        self.current = next(self.ranges, None)
        self.total, self.history, self.member = 0, bytearray(), bytearray()

    def __len__(self): return self.total

    def __getitem__(self, span):
        base = self.total - len(self.history)
        return self.history[span.start - base:(span.stop or self.total) - base]

    def __iadd__(self, data):
        if len(data) >= HISTORY: self.history = bytearray(data[-HISTORY:])
        else:
            self.history.extend(data)
            if len(self.history) > 2 * HISTORY: del self.history[:-HISTORY]
        stop = self.total + len(data)
        while self.current and self.current[0] < stop:
            start, end, label = self.current
            self.member.extend(data[max(start - self.total, 0):end - self.total])
            if end > stop: break
            self.visit(label, self.member)
            self.member = bytearray()
            self.current = next(self.ranges, None)
        self.total = stop
        return self


def lz4_members(src, size, ranges, visit, budget):
    """Ranges must be sorted by start. The caller publishes results only after the final extent checks."""
    output = MemberOutput(ranges, visit)
    if not lz4_append(src, output, size, budget) or len(output) != size or output.current:
        raise ValueError('LZ4 block does not match its directory')
