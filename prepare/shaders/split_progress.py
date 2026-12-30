"""File and archive progress reported to Prepare."""
import split_config, time
from romfs import os


def stage(text):
    """'stage: <text>': the phase the split is in, which Prepare's card shows after "Finding the shaders" (PackService, Job.stepNote); its progress lines then count it"""
    if _archive_progress is not None and text.startswith('reading compressed game files ('): return
    print(f'stage: {text}', flush=True)

_archive_progress = None

LARGE = 256 << 20   # InFile: a file larger than this shows its progress as it is read
AT = None   # (files done, files in all) while pooled scans in this process (J=1): InFile's count

class InFile:
    """Progress inside one large file (the phone's card sat still for minutes on Pokopia's 2.38 GiB .fdata): 'progress: <done>/<total> <n>%' at most every 2 s, the files'
    count as pooled prints it and how far into this file; only for a file over LARGE bytes and in this process (AT)"""
    def __init__(self, label, size):
        self.size, self.t = size, time.monotonic()
        if split_config.PREPARE_SCAN and size > LARGE:
            position = f' {AT[0] + 1}/{AT[1]}' if AT else ''
            print(f'split: reading file{position} ({size >> 20} MiB)', flush=True)
    def now(self, pos):
        if AT and self.size > LARGE and time.monotonic() - self.t >= 2:
            print(f'progress: {AT[0]}/{AT[1]} {min(99, pos * 100 // self.size)}%', flush=True); self.t = time.monotonic()

class ArchiveProgress:
    """Logical bytes covered in mounted Unreal members, including skipped spans and cached jobs."""
    def __init__(self, jobs, sizes, kept):
        self.sizes = sizes
        paths = dict.fromkeys(j[0] for j in jobs if id(j) in sizes)
        self.indices = {p: i for i, p in enumerate(paths, 1)}
        self.total = sum(sizes.get(id(j), 0) for j in jobs)
        self.done = sum(sizes.get(id(j), 0) for j in kept)
        self.shown = float('-inf')

    def begin(self, job):
        self.name = os.path.basename(job[0]).replace('\r', ' ').replace('\n', ' ')
        self.index = self.indices[job[0]]
        self.end = self.done + self.sizes[id(job)]
        self.advance(0)

    def advance(self, n):
        self.done = min(self.end, self.done + n)
        now = time.monotonic()
        if now - self.shown >= 0.5:
            print(f'progress {self.done} {self.total} archives {self.index} {len(self.indices)} {self.name}', flush=True)
            self.shown = now
