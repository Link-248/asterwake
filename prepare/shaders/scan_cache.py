"""Checkpoint files, result validation and source and job fingerprints."""
import hashlib, itertools, pickle, split_config, split_decoder, split_progress, time, uepak
from romfs import file_identity, open, os
from shader_key import nvn2_ctl
from shader_program import entry_code, shader_sig, share_bytes
from shader_unreal import UE_IO
from split_reader import native_digest


class ScanCache:
    """The scan's finished jobs kept in a folder (DM_SPLIT_RESUME), so a split stopped part way scans only the jobs it had not finished. The phone's split runs
    for half an hour and is stopped often (thermal and battery pauses, Android ending the app, a reboot); without this, every stop started it over from 0.
    Each flush writes the results finished since the last one as <n>.pkl ({job index: scan_file's result}) to a temporary name, synced, then renamed: a file is
    there whole or not at all, and one that still does not load (a reboot before the rename reached the disk) is dropped and its jobs are scanned again. Files
    are read back with ResultUnpickler, which builds only the types a scan result holds, so a file someone else put there cannot run code. The folder's 'digest'
    names the inputs (scan_digest); another digest empties the folder first. The caller deletes the folder once the split's outputs are in place. With no folder
    (d None), nothing is kept. The cache is a help, never a reason to fail: a folder that cannot be written (full, an I/O error) gives one red line, and the
    split goes on without it"""
    EVERY = 2.0   # seconds between flushes: a kill loses the results finished since the last flush (about 2 s of scanning, plus the batches in progress); an interrupt flushes first
    CHECK_MAX = 64 << 20   # bytes: the allow-list check reads back the first flush at most this large. Metroid Prime 4's DuplicateData.pak gives a 1.3 GB result, and
                           # pickled in memory and read back it was held three times (4.6 GB, ended by Android). A larger flush goes in unchecked; a refused type then
                           # costs only a rescan (_open drops the file with a red line)

    def __init__(self, d, digest='', restore=None, jobs=None):
        # jobs: job_names of the split's jobs, in their order. DM_SPLIT_MISSING=1: a search that left files out is finished by a newer version of these tools. What the older
        # one read stays, told by those names, and only the rest is scanned
        self.jobs = jobs
        # Shared libraries reduce saved groups as each part loads. Keep only their job numbers.
        self.restore = restore
        self.d, self.have, self.new, self.seq, self.last, self.checked = d, {}, {}, 0, time.monotonic(), False
        if not d: return
        try: self._open(d, digest)
        except OSError as e: self._off(e)
        if self.have:
            location = '' if split_config.PREPARE_SCAN else f' ({d})'
            print(f'resuming the split: {len(self.have)} file(s) already scanned{location}', flush=True)

    def _read(self, name):
        # On a low-memory stop the last line distinguishes restoring a large batch from reading the next game file.
        with open(os.path.join(self.d, name), 'rb') as f:
            if split_config.PREPARE_SCAN and (size := os.fstat(f.fileno()).st_size) > split_progress.LARGE:
                print(f'split: restoring batch {int(name[:-4])} ({size >> 20} MiB)', flush=True)
            return ResultUnpickler(f).load()

    def _check_compact(self, part):
        """Rescan a damaged batch before merging any of it. The zlib checksum alone misses the plain input map."""
        def check(v):
            if len(v[4]) > 3 and shader_sig(v[2], entry_code(v)) != v[4][0]: raise ValueError('damaged saved shader')
        for job, result in part.items():
            if self.restore and not job: continue   # the shared library's header
            for item in result[1].values():
                v = item[1] if self.restore else item   # shared entries have a source index
                check(v)
                if len(v) > 5:
                    for layout in v[5].values():
                        if layout is not v: check(layout)

    def _open(self, d, digest):
        os.makedirs(d, exist_ok=True)
        dg = os.path.join(d, 'digest')
        old = None
        if os.path.isfile(dg):
            with open(dg) as f: old = f.read().strip()
        if old != digest:
            moved = self._moved(d) if old and self.jobs and os.environ.get('DM_SPLIT_MISSING') == '1' else None
            for f in os.listdir(d):
                if not (moved and f.endswith('.pkl')): _remove(os.path.join(d, f))
            if moved:
                if os.name == 'posix':   # the old digest is gone from storage before a number changes: a power loss between them drops the results, never mixes them up
                    fd = os.open(d, os.O_RDONLY)
                    try: os.fsync(fd)
                    finally: os.close(fd)
                self._renumber(d, moved)
            if self.jobs: self._write('jobs', '\n'.join(self.jobs).encode())
            self._write('digest', digest.encode())
            if not moved: return
        for f in os.listdir(d):
            stem, ext = os.path.splitext(f)
            if ext != '.pkl' or not stem.isdigit():
                if f not in ('digest', 'jobs'): _remove(os.path.join(d, f))   # a temporary file a stop left
                continue
            try:
                part = self._read(f)
                if not isinstance(part, dict) or not all(isinstance(k, int) for k in part): raise ValueError('not {job index: result}')
                if split_config.PREPARE_SCAN and split_config.KEEP is None: self._check_compact(part)
            except Refused as e:   # a class the allow-list does not know: a planted file, or a result type ResultUnpickler must learn. Said, never silent
                print(f'[RED] {os.path.join(d, f)}: {e}; the file is dropped and its files are scanned again', flush=True)
                _remove(os.path.join(d, f)); continue
            except Exception:   # cut by a reboot: its jobs are scanned again
                _remove(os.path.join(d, f)); continue
            if self.restore:
                for k, result in part.items(): self.restore(k, result)
                self.have.update(dict.fromkeys(part))
            else: share_bytes(part.values()); self.have.update(part)   # each program once, or a resume holds what the scan that wrote it did not
            self.seq = max(self.seq, int(stem) + 1)

    def _moved(self, d):
        """{an earlier search's job number: this one's} for the jobs both have, or None"""
        try:
            with open(os.path.join(d, 'jobs')) as f: old = f.read().split('\n')
        except OSError: return None
        now = {name: i for i, name in enumerate(self.jobs)}
        return {i: now[name] for i, name in enumerate(old) if name in now} or None

    def _renumber(self, d, moved):   # every file, also when no number changed: a job that is gone must not leave its result to the one that has its number now
        # DM_SPLIT_MISSING can carry results across tool changes. Rescan a job
        # whose saved signatures still include the assembly listing.
        def current(result):
            # A new reader may find shaders in an apparently empty file or before a trial limit.
            if not result[1] or isinstance(result[3], tuple) and result[3][0] == 'file-limit': return False
            return all(shader_sig(v[2], entry_code(v)) == v[4][0] for v in result[1].values()
                       if len(v[2]) > 0x880 and not nvn2_ctl(v[2]))
        for f in os.listdir(d):
            try:
                part = self._read(f)
                kept = {moved[i]: result for i, result in part.items() if i in moved and current(result)}
            except Exception: _remove(os.path.join(d, f)); continue   # cut short: its jobs are scanned again
            self._write(f, kept)

    def _off(self, e):
        print(f'[RED] the split cannot keep its results in {self.d} ({e}): it goes on, but a stop will start it over', flush=True)
        self.d, self.new = None, {}

    def _write(self, name, data):   # bytes as they are, anything else pickled straight into the file (no copy in memory) → the file's size
        tmp = os.path.join(self.d, name + '.tmp')
        with open(tmp, 'wb') as f:
            f.write(data) if isinstance(data, bytes) else pickle.dump(data, f, pickle.HIGHEST_PROTOCOL)
            f.flush(); os.fsync(f.fileno()); n = f.tell()
        os.replace(tmp, os.path.join(self.d, name))
        return n

    def add(self, first, results):   # the results of jobs first, first + 1, ...
        if not self.d: return
        for i, r in enumerate(results):
            # A decoder or file read can fail mid-split. Retry needs to run this job again.
            if not (isinstance(r[3], tuple) and r[3][0] == 'unreadable'): self.new[first + i] = r
        if time.monotonic() - self.last >= self.EVERY: self.flush()

    def flush(self):
        if self.d and self.new:
            name = os.path.join(self.d, f'{self.seq}.pkl')
            try: n = self._write(f'{self.seq}.pkl', self.new)
            except OSError as e: self._off(e); return
            if not self.checked and n <= self.CHECK_MAX:   # the first small write: a result type the allow-list refuses would make every kept file useless on reading; say which, keep nothing
                try:
                    with open(name, 'rb') as f: ResultUnpickler(f).load()
                except Refused as e: _remove(name); self._off(f'{e}: ResultUnpickler.ALLOWED must take it'); return
                self.checked = True
            self.have.update(dict.fromkeys(self.new) if self.restore else self.new)
            self.new, self.seq = {}, self.seq + 1
        self.last = time.monotonic()

    def cached(self, first, n):   # the results of jobs first .. first + n - 1 when all of them are kept, else None
        if not all(first + i in self.have for i in range(n)): return None
        return [self.have[first + i] for i in range(n)]

def _remove(p):   # a file, or a folder with what is in it
    if os.path.isdir(p) and not os.path.islink(p): __import__('shutil').rmtree(p)
    else: os.unlink(p)

class Refused(pickle.UnpicklingError): pass   # ResultUnpickler: a class not on its allow-list

class ResultUnpickler(pickle.Unpickler):
    """Reads ScanCache's files, which may sit on shared storage (the phone's /storage/emulated/0) where other apps can write: it builds only the types a scan
    result holds (dicts, tuples, sets, bytes, strings and numbers need no class; Unity type trees are unityfs.Node) and refuses any other, so a planted file
    cannot name a function to call"""
    ALLOWED = {('builtins', 'set'), ('builtins', 'frozenset'), ('builtins', 'bytearray'), ('unityfs', 'Node')}
    def find_class(self, module, name):
        if (module, name) not in self.ALLOWED: raise Refused(f'{module}.{name} is not a type a scan result holds')
        return getattr(__import__(module), name)

def digest_sources():
    """The files a scan's results depend on besides the inputs: the Python of prepare's folders and of titles (shader_split.py and every module it can import:
    romfs, unityfs, uepak, cpk, frostbite, smash_arc, profile_guess, game, nso, ...) and what the scan reads of the game's profile: game.tsv (the shader_* keys:
    source groups, key skip; modules) and the profile's Python. Not its other tables: the split writes those (shader_map.tsv ...) or never reads them (README,
    c1_full.tsv, cb_extent.tsv, the shader build's tables); shader_facts_manual.tsv is merged into the outputs after the scan"""
    parts = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = []
    for d in (*(os.path.join(parts, n) for n in sorted(os.listdir(parts)) if n != 'tests'), os.path.join(parts, '../titles')):
        if os.path.isdir(d): out += [os.path.join(d, f) for f in sorted(os.listdir(d)) if f.endswith('.py')]
    prof = str(split_config.GAME.dir)
    out += [os.path.join(prof, f) for f in sorted(os.listdir(prof)) if f == 'game.tsv' or f.endswith('.py')]
    return out

def job_names(jobs, identities):
    """One name for each job, from the job and its file's identity (scan_digest's): ScanCache tells by it a job an older version of these tools finished"""
    kind = (split_config.GENERIC, os.environ.get('DM_SPLIT_NVN'), split_config.KEEP is not None and sorted(split_config.KEEP))   # what a result holds of a file
    if split_config.PREPARE_SCAN and split_config.KEEP is None: kind += ('compact-code',)
    return [hashlib.blake2b(repr((kind, j, identities[j[0]])).encode('utf-8', 'surrogatepass'), digest_size=16).hexdigest() for j in jobs]

def scan_digest(argv, jobs, sources=None, identities=None):
    """ScanCache's digest: the split's arguments and environment (with DM_PACKER_COMMIT, the app's commit on the phone), every job with its
    supplier identity and the content of the tools and the profile (digest_sources)"""
    h = hashlib.sha256(native_digest())
    if split_decoder._OOZ: h.update(b'ooz\0' + os.fsencode(split_decoder._OOZ.library))
    h.update(repr((argv, [os.environ.get(k) for k in ('DM_GAME', 'DM_GLSLC_CAPTURE', 'DM_UE_SHADERS', 'DM_PACKER_COMMIT', 'DM_NRO_DIR')])).encode())
    if split_config.GENERIC: h.update(f'\0generic\0{os.environ.get("DM_SPLIT_NVN", "")}'.encode())   # the generic program finder's results, and the NVN generation it keeps
    inline_tocs = {j[0] for j in jobs if len(j) > 2 and j[2][0] == UE_IO}
    partitions = [(p,) for toc in sorted(inline_tocs) for p in uepak.Toc(toc).ucas_paths()]
    identities = {} if identities is None else identities   # filled here: {path: file_identity}
    for j in itertools.chain(jobs, partitions):
        path = j[0]
        if path not in identities:
            try: identities[path] = file_identity(path)
            except FileNotFoundError: identities[path] = None
        h.update(repr((j, identities[path])).encode())
    if split_config.KEEP is not None: h.update(('\0keep\0' + ','.join(sorted(split_config.KEEP))).encode())   # DM_SPLIT_SELECTED: which shaders' code the results hold
    for p in digest_sources() if sources is None else sources:
        h.update(f'\0{os.path.basename(p)}\0'.encode())
        with open(p, 'rb') as f: h.update(hashlib.sha256(f.read()).digest())
    return h.hexdigest()
