"""Keep only the unfinished compiler output between consecutive decoded blocks."""
import struct

from shader_glslc import glslc_layout
from shader_key import CTL_MAGIC
from shader_sections import control_header_size
from unmarked import STREAM_BYTES


GLSLC = b'\x91\x68\x86\x19'
PREFIXES = tuple(magic[:n] for n in (3, 2, 1) for magic in (GLSLC, CTL_MAGIC))


def adjacent(data, end, start, stored, decoded):
    """Permit only the exact size words of the following block in the gap."""
    if start == end: return True
    if start - end == 4: return struct.unpack_from('<I', data, end)[0] == stored
    if start - end == 8:
        sizes = struct.unpack_from('<II', data, end)
        return sizes == (stored, decoded) or sizes == (decoded, stored)
    return False


def target(data, pos):
    """Bytes required to decide the layout, then the declared size. Zero rejects a chance prefix."""
    if data[pos:pos + 4] != GLSLC: return 0
    if len(data) - pos < 0x68: return 0x68
    size, count, first, stride = glslc_layout(data, pos)
    return size if 1 <= count <= 16 and first + stride * count <= size <= STREAM_BYTES else 0


class ProgramTail:
    """A single possible output. Loose control-first records require independent stage validation."""
    def __init__(self, control=None, stage=None):
        self.pending = bytearray()
        self.origin = None
        self.control, self.stage = control, stage

    def required(self, data, remaining=0):
        """Zero rejects the prefix. Check a loose control's declared layout only at a piece boundary."""
        if len(data) < 4: return 4 if data in PREFIXES else 0
        if data[:4] == GLSLC: return target(data, 0)
        if not self.control or data[:4] != CTL_MAGIC: return 0
        if len(data) < 8: return 8
        version = int.from_bytes(data[4:8], 'little')
        header = control_header_size(version, legacy=True)
        if not header or len(data) < header: return header
        sizes = self.control(data, 0, partial=True, legacy=True)
        if not sizes: return 0
        size = sum(sizes)
        if size > STREAM_BYTES: return 0
        # Only submit an unversioned record ending at the piece boundary to gen_legacy.
        # It checks the program header and reports damage. A suffix could claim the same code.
        if version == 0: return size if size >= len(data) + remaining else 0
        if len(data) == size:
            view = memoryview(data)
            if not self.stage(view[:sizes[0]], view[sizes[0]:], False): return 0
        return size

    def finish(self, short):
        """An interrupted program can still contain complete stages. Keep their normal scan."""
        if not self.pending: return
        data, self.pending = self.pending, bytearray()
        if len(data) >= 0x68 and self.required(data):
            short.append(f'{self.origin}: incomplete shader output')
        if len(data) >= 4: yield bytes(data), self.origin

    def continue_program(self, data):
        """Extend incrementally, rechecking as header fields become available. Roll back a false start."""
        part = self.pending
        used = 0
        while True:
            need = self.required(part, len(data) - used)
            if need <= len(part): break
            n = min(need - len(part), len(data) - used)
            part.extend(memoryview(data)[used:used + n])
            used += n
            if len(part) < need: return None, len(data)
        self.pending = bytearray()
        if need: return bytes(part), used
        del part[len(part) - used:]
        return (bytes(part) if len(part) >= 4 else None), 0

    def feed(self, data, where):
        """Yield complete ranges, leaving a possible last program for the next call."""
        if self.pending:
            finished, used = self.continue_program(data)
            if finished: yield finished, self.origin
            if used: data = data[used:]
        if not data: return
        pos = data.rfind(GLSLC)
        if pos >= 0 and target(data, pos) > len(data) - pos:
            pass
        elif self.control and data[:4] == CTL_MAGIC and self.required(data) > len(data):
            pos = 0
        elif data.endswith(PREFIXES):
            n = next(len(p) for p in PREFIXES if data.endswith(p))
            # A final byte of a complete shader may itself look like a magic prefix.
            if pos >= 0 and pos + target(data, pos) != len(data) - n or pos < 0 and CTL_MAGIC in data:
                yield data, where
                return
            pos = len(data) - n
        else:
            yield data, where
            return
        self.pending = bytearray(memoryview(data)[pos:])
        self.origin = f'{where}+{pos:#x}'
        if pos: yield data[:pos], where
