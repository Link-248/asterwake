"""Partial scan failures and decoder retry policy."""
import contextlib, errno
from archive_fields import unreadable_why
from split_decoder import DecoderServiceError, restart_decoder


def no_format(e):
    """No memory, files or storage left: no file's fault, so nothing is left out for it"""
    return isinstance(e, MemoryError) or isinstance(e, OSError) and e.errno in (errno.ENOSPC, errno.EDQUOT, errno.EMFILE, errno.ENOMEM)

class Lost:
    """The parts of one job that do not read (packages, archive entries, single shaders): each costs itself, not the rest of its job, and only the first few get a line.
    extra(): scan_file's result, ('unreadable', the first reason, how many), or None"""
    def __init__(self, shown=8): self.first, self.n, self.shown = '', 0, shown

    @contextlib.contextmanager
    def part(self, label):
        try: yield
        except (Exception, SystemExit) as e:   # red() is a SystemExit
            if no_format(e): raise
            if isinstance(e, DecoderServiceError): restart_decoder(e)
            why = unreadable_why(e, label); self.first = self.first or why; self.n += 1
            if self.n <= self.shown: print(f'[RED] {why} (its shaders are left out)', flush=True)

    def extra(self): return ('unreadable', self.first, self.n) if self.n else None
