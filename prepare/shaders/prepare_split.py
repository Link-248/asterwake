"""Full Prepare split. The game's loose files and independent CRI CPK archive ranges are scanned by several worker interpreters; other archives are read in order here, with small independent frames decoded ahead."""
import ast
import collections
import contextlib
import copy
import functools
import concurrent.futures
import hashlib
import io
import os
from pathlib import Path
import pickle
import runpy
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import archive_fields, decomp, romfs, scan_cache, scan_files, scan_pool, scan_watch, shader_archives, shader_split, split_config, split_decoder, unmarked
import nup
from split_reader import native_digest

INPUT_LIMIT = 8 << 20
OUTPUT_LIMIT = 16 << 20
CACHE_LIMIT = 256 << 20
MIN_FILES = 128   # fewer loose files than this do not repay starting the workers

# A new interpreter knows neither the tools' folders nor what the phone's runner set in Python (os.environ, sys.argv)
WORKER_SETUP = '''
import os, pickle, sys
s = pickle.loads(setup)
for k in set(os.environ) - set(s['env']): del os.environ[k]
for k, v in s['env'].items():
    if os.environ.get(k) != v: os.environ[k] = v
sys.argv, sys.path[:] = s['argv'], s['path']
import prepare_split
prepare_split.start_worker(s)
'''


class NoLz4:
    """lz4's C module does not load in a second interpreter: whatever file needs it goes to the main one, before a reader takes the ImportError for a Python without lz4"""
    @staticmethod
    def find_spec(name, path=None, target=None):
        if name.partition('.')[0] == 'lz4': raise split_decoder.ForParent


def start_worker(s):
    split_config.IN_WORKER, split_config.WORKER_LARGEST = True, s['largest']
    sys.meta_path.insert(0, NoLz4)
    split_config.KEEP, split_config.GENERIC = s['keep'], s['generic']
    split_config._pool_init(s['common'], {}, s['zdicts'])
    split_config.PREPARE_SCAN = PrepareScan(scan_pool.InProcess(int, ()), 1, s['cache'], s['share'], s['sources'])


def scan_in_worker(jobs, ahead=False):
    """→ pickled (results with None for a file only the main interpreter may scan, frames decoded, cached results used, what the scan printed, files tried ahead).
    ahead: also try a loose file for unmarked streams → its None goes with {index: (result, what it printed, *Search.spent)}, for the main interpreter to take in file order"""
    scan = split_config.PREPARE_SCAN
    hits, decoded, results, said = scan.hits, scan.decoded, [], io.StringIO()
    tried = {}
    with nup.held():
        for job in jobs:
            if len(job) > 2 and not shader_archives.is_cpk_job(job):
                results.append(None)
                continue
            job_said = io.StringIO()
            try:
                with contextlib.redirect_stdout(job_said), unmarked.search(ahead and len(job) == 2) as own:
                    result, = scan.batch([job])
                    spent = own.spent(job[0])
            except split_decoder.ForParent:
                results.append(None)
            else:
                if spent:
                    tried[len(results)] = result, log_text(job_said), *spent
                    results.append(None)
                    continue
                results.append(result)
                said.write(job_said.getvalue())
    return pickle.dumps((results, scan.decoded - decoded, scan.hits - hits, log_text(said), tried), pickle.HIGHEST_PROTOCOL)


def log_text(said):
    return ''.join(l for l in said.getvalue().splitlines(True) if not l.startswith(('stage:', 'progress')))


RESERVE = 5 << 29           # bytes left to Android and the app beside large files in the workers
LARGE_SHARE = 1 << 30       # and for each such file: its pages, the shaders in it and their way back
SHORT = 3 << 29             # with less than this available one batch goes to the workers at a time, and none tries files ahead


def free_memory():
    """Bytes available on the device now, or None where the system does not say (a Mac or a Windows PC)"""
    try:
        with open('/proc/meminfo') as f: return next(int(l.split()[1]) << 10 for l in f if l.startswith('MemAvailable:'))
    except (OSError, StopIteration): return None


class FileWorkers:
    """n interpreters that scan batches of loose files (the app's process must not fork). A stop drops the batches not begun and waits for those in hand.
    Whatever the workers cannot do, all of it when they cannot start, is scanned here. How many work at once follows the memory available before each batch; the results do not depend on it"""
    def __init__(self, scan, n, setup):
        self.scan_here, self.n, self.setup = scan, n, setup
        self.here, self.completed, self.why = [], 0, None   # (index, job, what a worker tried ahead) for this interpreter; files finished; what stopped the workers
        self.start(n, split_config.WORKER_FILE)

    def start(self, n, largest):
        self.ex = concurrent.futures.InterpreterPoolExecutor(n, initializer=exec, initargs=(WORKER_SETUP, {'setup': pickle.dumps(self.setup | dict(largest=largest))}))

    def __enter__(self): return self

    def __exit__(self, *exc): self.ex.shutdown(cancel_futures=True)

    def scan(self, todo, progress=lambda n, handoff=False: None):
        search = unmarked.split_search()
        self.forecast = copy.copy(search)   # counts the trials as they finish, in any order: once the allowance must be spent, no file is tried in vain
        def batches(running):   # not all at once: results the workers finish before this interpreter takes them would pile up in memory
            return running < (1 if self.short() else 2 * self.n)
        yield from self.spread(todo, progress, batches)
        self.ex.shutdown()   # the workers' memory goes back before the large files
        if large := self.large_files():
            self.start(min(self.n, len(large)), split_config.LARGE_FILE)
            yield from self.spread(large, progress, lambda running: running < self.n and self.room(running + 1))
            self.ex.shutdown()
        if self.why: print(f'split: the file workers stopped ({type(self.why).__name__}: {str(self.why)[:200]}); the rest is scanned by one', flush=True)
        yield from self.finish(search, progress)

    def short(self): return (free := free_memory()) is not None and free < SHORT

    def room(self, n): return (free := free_memory()) is None or free >= RESERVE + n * LARGE_SHARE

    def large_files(self):
        """The files the workers left for their size, the largest first, when there is memory for two at once. They are mapped, not read whole"""
        if self.why or not self.room(2): return []
        sizes = {i: romfs.os.path.getsize(job[0]) for i, job, tried in self.here if len(job) == 2 and not tried}
        large = sorted((h for h in self.here if split_config.WORKER_FILE <= sizes.get(h[0], 0) < split_config.LARGE_FILE), key=lambda h: -sizes[h[0]])
        if len(large) < 2: return []
        taken = {i for i, _, _ in large}
        self.here = [h for h in self.here if h[0] not in taken]
        return [(i, [job]) for i, job, _ in large]

    def spread(self, todo, progress, more):
        """Results from the workers as they finish; what they leave goes to self.here. more(running) → whether another batch may start beside those"""
        futures, todo, pending = {}, collections.deque(todo), set()
        self.scan_here.batches = futures
        while todo or pending:
            while todo and (not pending or more(len(pending))):
                first, jobs = todo.popleft()
                try: f = self.ex.submit(scan_in_worker, jobs, self.forecast.fits({}) and not self.short())
                except concurrent.futures.BrokenExecutor as e:
                    self.why = e
                    self.here.extend((i, job, None) for i, job in enumerate(jobs, first))
                    continue
                futures[f] = first, jobs
                pending.add(f)
            if not pending: break
            finished, pending = concurrent.futures.wait(pending, timeout=0.5, return_when=concurrent.futures.FIRST_COMPLETED)
            for f in finished:
                first, jobs = futures.pop(f)
                yield from self.take(f, first, jobs)
                f = None
            finished = None
            progress(self.completed)

    def take(self, f, first, jobs):
        try: results, decoded, hits, text, tried = pickle.loads(f.result())
        except Exception as e:   # whatever stopped it there: a fault of the files themselves shows again below, in this interpreter
            self.why = e
            results, decoded, hits, text, tried = [None] * len(jobs), 0, 0, '', {}
        if text: print(text, end='', flush=True)
        self.scan_here.decoded += decoded
        self.scan_here.hits += hits
        for _, _, spent, _ in tried.values(): self.forecast.spend(spent)
        deferred = results.count(None)
        self.completed += len(results) - deferred
        if not deferred:
            yield first, results
            return
        for i, result in enumerate(results):
            if result is None: self.here.append((first + i, jobs[i], tried.get(i)))
            else: yield first + i, [result]

    def finish(self, search, progress):
        """What the workers left, in file order: that is how the allowance for unmarked streams is spent"""
        handoff = True   # show the count before the first large file, which can take minutes
        here, self.here = collections.deque(sorted(self.here, key=lambda h: h[0])), []
        while here:
            first, job, tried = here.popleft()
            progress(self.completed, handoff)
            handoff = False
            if tried and search.take(job[0], *tried[2:]):
                if tried[1]: print(tried[1], end='', flush=True)
                yield first, [tried[0]]
            else:
                tried = None
                yield first, self.scan_here.batch([job])
            self.completed += 1
        if not handoff: progress(self.completed)


@functools.lru_cache(maxsize=8)
def prepared_dictionary(data):
    return decomp.zstd_mod().ZstdDict(data)


def search_tools():
    """A digest of the search itself: shader_split.py, this file and every module of the tools' folders they import, directly or not. A changed reader finds other shaders"""
    folders = (HERE, *(d for d in sorted(HERE.parent.iterdir()) if d.is_dir() and d.name != 'tests'), HERE.parents[1] / 'titles')
    done, todo, h = {}, [Path(__file__).stem, 'shader_split'], hashlib.sha256(sys.version.encode())
    h.update(native_digest())
    while todo:
        name = todo.pop()
        path = next((p for d in folders if (p := d / f'{name}.py').is_file()), None)
        if name in done or path is None: continue
        done[name] = path.read_bytes()
        for n in ast.walk(ast.parse(done[name])):
            if isinstance(n, ast.Import): todo += [a.name.partition('.')[0] for a in n.names]
            elif isinstance(n, ast.ImportFrom) and n.module: todo.append(n.module.partition('.')[0])
            elif isinstance(n, ast.Call) and getattr(n.func, 'id', '') == '__import__' and isinstance(n.args[0], ast.Constant): todo.append(n.args[0].value)
    if not {Path(__file__).stem, 'shader_split'} <= done.keys(): return os.urandom(32)   # no source to go by: nothing is taken as known
    for name in sorted(done): h.update(name.encode() + b'\0' + hashlib.sha256(done[name]).digest())
    return h.digest()


class PrepareScan:
    def __init__(self, threads, width, cache, share=1, sources=None):
        self.threads, self.width = threads, width
        self.cache = cache
        self.sources = sources
        self.hits = self.decoded = 0
        self.reading, self.batches = None, {}   # for scan_watch: [the job in hand here], the workers' futures → (index, jobs)
        self.known, self.empty = {}, set()
        if cache:
            cache.mkdir(parents=True, exist_ok=True)
            self.used = sum(p.stat().st_size for p in cache.iterdir() if p.is_file())
            self.limit = self.used + (CACHE_LIMIT - self.used) // share   # share: the workers that add to the folder, each its part of the room
            h = hashlib.sha256(repr((sys.version, split_config.KEY_SKIP, sorted(split_config.KEEP) if split_config.KEEP is not None else None)).encode())
            # Cached BNSH variations read the decoded bytes, source label and these two profile settings.
            # Share one source walk with the empty-file cache and every interpreter of this run.
            if self.sources is None: self.sources = search_tools()
            h.update(self.sources)
            self.tools = h.digest()

    def in_hand(self):
        here = self.reading
        return ([here] if here else []) + [jobs for f, (_, jobs) in list(self.batches.items()) if f.running()]

    def decode(self, data, dictionary):
        zstd = decomp.zstd_mod()
        try:
            decoder = zstd.ZstdDecompressor(zstd_dict=prepared_dictionary(dictionary) if dictionary else None,
                                            options={zstd.DecompressionParameter.window_log_max: 24})
            raw = decoder.decompress(data, max_length=OUTPUT_LIMIT + 1)
        except zstd.ZstdError:
            return None
        if decoder.eof and not decoder.unused_data and len(raw) <= OUTPUT_LIMIT:
            return raw

    def submit(self, job):
        # Mounted files and archive jobs belong to the calling thread. Workers receive only bytes.
        if not self.threads or len(job) != 2 or not job[0].lower().endswith(('.zs', '.zst')):
            return None
        try:
            with romfs.open(job[0], 'rb') as f:
                header = f.read(18)
                if header[:4] != decomp.ZSTD_MAGIC or (decomp.frame_size(header) or OUTPUT_LIMIT + 1) > OUTPUT_LIMIT:
                    return None
                dictionary_id = decomp.zs_dict_id(header)
                dictionary = decomp.ZDICTS.get(dictionary_id)
                if dictionary_id and (not dictionary or len(dictionary) > 1 << 20):
                    return None
                if romfs.os.path.getsize(job[0]) > INPUT_LIMIT:
                    return None
                data = header + f.read(INPUT_LIMIT - len(header) + 1)
        except OSError:
            return None
        if len(data) > INPUT_LIMIT: return None
        return self.threads.submit(self.decode, data, dictionary)

    def buffer(self, raw, path, rel, head, found, trees):
        # These BNSH variations are self-contained. A Unity file can borrow type trees.
        cacheable = (self.cache and not split_config.GENERIC and head[:4] == decomp.ZSTD_MAGIC and raw.startswith((b'YB', b'FSHA', b'BNSH'))
                     and (raw[8:11] != bytes(3) or not __import__('unityfs').is_serialized(raw)))
        if cacheable:
            slot = hashlib.sha256(os.fsencode(rel))
            key = hashlib.sha256(self.tools + head[:4] + slot.digest() + hashlib.sha256(raw).digest()).digest()
            dest = self.cache / slot.hexdigest()
            previous = 0
            try:
                with dest.open('rb') as f:
                    previous = os.fstat(f.fileno()).st_size
                    if f.read(32) == key:
                        checksum, body = f.read(32), f.read()
                        if hashlib.sha256(body).digest() == checksum:
                            result = scan_cache.ResultUnpickler(io.BytesIO(body)).load()
                            self.hits += 1
                            return result
            except OSError:
                pass
        result = scan_files.scan_buffer(raw, path, rel, head, found, trees)
        if not cacheable or not result[1] or result[3]: return result
        if not all('#BNSH@' in label and '#var' in label for label, _, _ in found.seen): return result
        room = min(64 << 20, self.limit - self.used + previous)
        if sum(len(v[2]) + len(v[3]) for v in result[1].values()) < room:
            body = pickle.dumps(result, pickle.HIGHEST_PROTOCOL)
            if len(body) + 64 <= room:
                try:
                    tmp = dest.with_suffix('.tmp')   # one file is one worker's
                    with tmp.open('wb') as f:
                        f.write(key)
                        f.write(hashlib.sha256(body).digest())
                        f.write(body)
                        f.flush()
                        os.fsync(f.fileno())
                    os.replace(tmp, dest)
                    self.used += len(body) + 64 - previous
                except OSError as e:
                    print(f'split cache: {e}', flush=True)
                    self.cache = None
        return result

    def _workers(self, width, common, zdicts):
        return FileWorkers(self, width, dict(env=dict(os.environ), argv=sys.argv, path=sys.path, keep=split_config.KEEP, generic=split_config.GENERIC, common=common,
                                             zdicts=zdicts, cache=self.cache, share=width, sources=self.sources))

    def file_workers(self, files, common, zdicts):
        """The workers for the game's loose files, or None: one worker allowed, few files, a split ZIP (each interpreter would check all of it), no interpreters"""
        if self.width < 2 or len(files) < MIN_FILES or (len(sys.argv) > 1 and '.zip.001' in sys.argv[1].lower()) or not hasattr(concurrent.futures, 'InterpreterPoolExecutor'): return None
        return self._workers(self.width, common, zdicts)

    def archive_workers(self, jobs, common, zdicts, cache=None):
        """The workers for self-contained archive ranges (CRI CPK jobs), or None: one worker allowed, fewer than two uncached CPK ranges, a split ZIP, or no interpreters"""
        if self.width < 2 or (len(sys.argv) > 1 and '.zip.001' in sys.argv[1].lower()) or not hasattr(concurrent.futures, 'InterpreterPoolExecutor'): return None
        have = cache.have if cache else ()
        cpk_todo = sum(1 for i, j in enumerate(jobs) if i not in have and shader_archives.is_cpk_job(j))
        if cpk_todo < 2: return None
        return self._workers(min(self.width, cpk_todo), common, zdicts)

    # The loose files an earlier search of this game read to the end without a shader, a type tree or a fault in them: KEY bytes for each, a digest of the file's path
    # in the game and its content, after a digest of the search and what else it goes by. A changed file has another key and is searched; so is every file after a change
    # of the search. The app starts a new version's cache folder with the last one's (ShaderResults.seed), so an update searches only the files it changed.
    EMPTY, KEY = 'files-without-shaders', 12

    def file_key(self, path, rel):
        return hashlib.blake2b(repr((rel, romfs.content_identity(path))).encode('utf-8', 'surrogatepass'), digest_size=self.KEY).digest()

    def may_hold(self, files, common, zdicts):
        """The files left to search: files itself when nothing is known of them"""
        self.known = {}
        if not self.cache: return files
        self.searched = hashlib.sha256(self.sources + repr((split_config.KEY_SKIP, sorted(split_config.KEEP) if split_config.KEEP is not None else None, split_config.GENERIC,
            os.environ.get('DM_SPLIT_NVN'), split_decoder._PROBE_DECODER, common, sorted((k, hashlib.sha256(v).digest()) for k, v in zdicts.items()))).encode()).digest()
        try: data = (self.cache / self.EMPTY).read_bytes()
        except OSError: data = b''
        keys = data[32:] if data[:32] == self.searched else b''
        kept = {keys[i:i + self.KEY] for i in range(0, len(keys), self.KEY)}
        # A Next Level Games index reads the files beside it: no file of such a set stands for itself.
        sets = {rel[:-5] for _, rel in files if rel.endswith('.dict')}
        self.known = {rel: self.file_key(path, rel) for path, rel in files if os.path.splitext(rel)[0] not in sets}
        self.empty = {k for k in self.known.values() if k in kept}
        return [f for f in files if self.known.get(f[1]) not in self.empty] if self.empty else files

    def remember(self, files, results):
        """After the whole search: the results of files, in their order"""
        if not self.cache or not self.known: return
        self.empty |= {self.known[rel] for (_, rel), r in zip(files, results, strict=True) if rel in self.known and r == (rel, {}, set(), {})}
        try:
            tmp = self.cache / (self.EMPTY + '.tmp')
            tmp.write_bytes(self.searched + b''.join(sorted(self.empty)))
            os.replace(tmp, self.cache / self.EMPTY)
        except OSError as e: print(f'split cache: {e}', flush=True)

    def batch(self, jobs, completed=None):
        results = []
        # A batch may contain many more files than workers. Bound outstanding input and output buffers.
        for i in range(0, len(jobs), self.width):
            group = jobs[i:i + self.width]
            pending = collections.deque(self.submit(j) for j in group)
            for job in group:
                self.reading = [job]
                item = pending.popleft()
                raw = item.result() if item else None
                if raw is not None: self.decoded += 1
                results.append(scan_files.scan_file(job, raw))
                del item, raw
                if completed: completed(len(results), results[-1])
        self.reading = None
        return results


def main():
    workers, cache, tool = sys.argv[1:4]
    sys.argv = [tool, *sys.argv[4:]]
    width = max(1, min(4, int(workers)))
    os.environ['J'] = '1'
    with concurrent.futures.ThreadPoolExecutor(width) as pool, nup.held():
        scan = PrepareScan(pool if width > 1 else None, width, Path(cache) if cache else None)
        split_config.PREPARE_SCAN = scan
        try:
            root, main, pkg = map(Path, sys.argv[1:4])
            marker = pkg / '.split-source'
            marker.unlink(missing_ok=True)
            source = None
            if root.name == 'romfs' and root.parent.name.lower().endswith('.zip.001') and root.parent.is_file():
                import split_romfs
                image = split_romfs.load(root.parent)
                source = split_romfs.shader_source(image, main.parent)
            with scan_watch.watching(scan.in_hand):
                if tool == 'shader_split.py':
                    import nso
                    try: shader_split.main()
                    except nso.Error as e: archive_fields.red(str(e))
                else:
                    runpy.run_path(str(HERE.parent / 'pack/split_android.py'), run_name='__main__')
            if source:
                if source != split_romfs.shader_source(image, main.parent):
                    archive_fields.red('staged modules changed during shader split')
                marker.write_text(source)
        finally:
            split_config.PREPARE_SCAN = None
        print(f'split: {width} workers, {scan.decoded} frames, {scan.hits} scan results kept', flush=True)


if __name__ == '__main__':
    # Not this copy, whose name split_android.py takes in main(): a worker finds scan_in_worker by its module's name (Mario Kart World's Prepare stopped at the first
    # loose files on the Thor, 2026-12-22)
    import prepare_split
    prepare_split.main()
