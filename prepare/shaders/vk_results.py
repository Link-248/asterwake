"""Persist, validate and recover individual translation results."""
import collections, hashlib, json, os, re, stat, struct, sys
from shader_library import VK
from vk_state import zstd
from vk_tools import load_mismatch


def bind_results():
    global GAME, INPUTS, RAW, RES, STAGE_OF, VAL_ID, VKV, ZSTD_LEVEL, _split_scope, out
    from vk_state import GAME, INPUTS, RAW, RES, STAGE_OF, VAL_ID, VKV, ZSTD_LEVEL, _split_scope, out


RESULT_MAGIC = b'DMVKRES1'


def pack_module(data):
    """(bytes to store, codec): one zstd frame when that is smaller, else the words as they are"""
    if zstd is None or os.environ.get('DMSH_VK_RAW') == '1': return data, VK['CODEC_RAW']
    c = zstd.compress(data, level=ZSTD_LEVEL)
    return (c, VK['CODEC_ZSTD']) if len(c) < len(data) else (data, VK['CODEC_RAW'])


class Stored:
    """A module's stored bytes left in its result file until the library is written (read_result): a large game's modules (Pokemon Pokopia's: 9.8 GB) are never all in
    memory at once"""
    __slots__ = ('path', 'off', 'n')
    def __init__(self, path, off, n): self.path, self.off, self.n = path, off, n
    def __len__(self): return self.n
    def read(self):
        with open(self.path, 'rb') as f:
            f.seek(self.off); d = f.read(self.n)
        if len(d) != self.n: sys.exit(f'[RED] {self.path} changed while the library was written: run again')
        return d


def stored_bytes(s): return s.read() if isinstance(s, Stored) else s


class StoredRefl:
    """A reflection left in its result file's head until it is needed (read_result): Metroid Prime 4's 259,989 reflections took 4.4 GB as dicts, and Android ended the
    phone's library write for memory (2026-11-29). Each use reads the head again"""
    __slots__ = ('path',)
    def __init__(self, path): self.path = path
    def load(self):
        h = result_head(self.path)
        if not h or not h['refl']: sys.exit(f'[RED] {self.path} changed while the library was written: run again')
        return h['refl']


def refl_of(r): return r.load() if isinstance(r, StoredRefl) else r


def result_path(key): return os.path.join(RES, key + '.r')


class ResultCut(Exception):
    """A result file shorter than its head says (read_result)"""


def result_file(path, scope=None):
    """(the JSON head of a result file, cut): RESULT_MAGIC, the head's length, the JSON, then the modules' stored bytes, which must end the file exactly. The head is None
    when the file is not a whole result of this build: another version, profile inputs, codec setting or key (stale results are rebuilt and replaced), or a file shorter
    or longer than its head says (cut is then True: what a stop left on storage that lost the end of a renamed file, #82). Either way the shader is translated again"""
    try:
        with open(path, 'rb') as f:
            d = f.read(12)
            if len(d) != 12 or d[:8] != RESULT_MAGIC: return None, False
            n = struct.unpack('<I', d[8:])[0]; size = os.fstat(f.fileno()).st_size
            if n > size - 12: return None, True
            j = f.read(n)
            if scope:
                # Check the exact original JSON and stored modules before accepting a stopped job's result.
                prefix = b'{"split":"'
                at = len(prefix) + 64
                if not j.startswith(prefix) or j[at:at+2] != b'",': return None, False
                proof = hashlib.sha256(scope.encode() + b'{' + j[at+2:])
                while block := f.read(65536): proof.update(block)
                if proof.hexdigest().encode() != j[len(prefix):at]: return None, False
        if len(j) != n: return None, True
        h = json.loads(j)
        if scope and (h.get('st') != 'ok' or h.get('reused') or not h.get('modules')): return None, False
        if 12 + n + sum(m[2] for m in h['modules']) != size: return None, True
    except (OSError, ValueError, KeyError, TypeError, IndexError): return None, False
    return (h if (h.get('vk'), h.get('inputs'), h.get('raw'), h.get('val'), h.get('key')) == (VKV, INPUTS, RAW, VAL_ID, os.path.basename(path)[:-2]) else None), False


def report_failures(failed):
    """Local diagnostics for this strict build only. Never part of a library."""
    stages = dict(zip('cs ps vs gs hs ds ms ts'.split(), 'compute pixel vertex geometry hull domain mesh task'.split()))
    mismatches = collections.Counter()
    name = os.path.join(out, 'last-failed-' + INPUTS + '.jsonl')
    tmp = name + '.tmp'
    try:
        with open(tmp, 'w', encoding='utf-8') as f:
            for key, status, error, _ in failed:
                h = result_head(result_path(key))
                if not h or h.get('err') != error or h.get('st') != status or h.get('stage') != STAGE_OF[key]: h = {}
                arch = h.get('failure_arch', '?')
                trans, val = {'translation failed': ('fail', '?'), 'spirv-val failed': ('pass', 'fail')}.get(status, ('?', '?'))
                msg = next((s.strip() for s in (error or '').splitlines() if s.strip()), '?')
                msg = re.sub(r'(?<!\w)/[^\s]+', '<path>', msg)[:240]
                row = dict(title=GAME.id, key=key, build=VKV, inputs=INPUTS, architecture=arch,
                           stage=stages.get(STAGE_OF[key], '?'), status=status, translation=trans,
                           validation=val, target='vulkan1.3' if val == 'fail' else '?', diagnostic=msg)
                if status == 'spirv-val failed':
                    info = h.get('validation_failure')
                    if isinstance(info, dict):
                        if type(info.get('vk_module')) is int: row['vk_module'] = info['vk_module']
                        if info.get('raw_validation') in ('pass', 'load mismatch', 'other failure', '?'):
                            row['raw_validation'] = info['raw_validation']
                    if load_mismatch(msg):
                        row['diagnostic'] = 'OpLoad type mismatch'
                        mismatches[row['stage'], str(row.get('vk_module', '?')), row.get('raw_validation', '?')] += 1
                elif status == 'translation failed' and 'mesh program without a mesh layout' in msg:
                    row['diagnostic'] = 'missing mesh layout'
                f.write(json.dumps(row) + '\n')
        os.replace(tmp, name)
        for (stage, module, raw), count in sorted(mismatches.items()):
            print(f'OpLoad type mismatch: {stage}, Vulkan module {module}, raw validation {raw}: {count}', flush=True)
    except OSError as e:
        print(f'Shader failure report unavailable (errno {e.errno})', flush=True)


def result_head(path):
    """The JSON head of a whole result file of this build, else None (result_file)"""
    return result_file(path)[0]


def write_result(key, st, err, r, ps_in, sync=True, arch=None):
    """One shader's result, as fin() gives it, to <RES>/<key>.r: written to a temporary name, flushed to storage, then renamed, so a killed build or a phone that stops
    leaves a whole file or none (without the fsync a rename on the phone's shared storage can outlive the data: a file cut short under its full name, #82). A result reused
    from an older library (delta) has 'reused': that library's version in its head and its reflection. sync False: neither flushed nor renamed; → the temporary file's
    path, which the caller makes whole on storage and renames (sync_results: the delta's kept shaders, one storage flush for all of them)"""
    # fin returns details instead of a library payload for a validation failure.
    failure = r if st == 'spirv-val failed' else None
    refl, modules = r if st == 'ok' and r else (None, [])
    h = {'vk': VKV, 'inputs': INPUTS, 'raw': RAW, 'val': VAL_ID, 'key': key, 'stage': STAGE_OF[key], 'st': st, 'err': err, 'ps_inputs': sorted(ps_in) if ps_in is not None else None,
         'refl': refl, 'modules': [[variant, size, len(stored), codec] for variant, size, stored, codec, _ in modules]}
    if failure: h['validation_failure'] = failure
    if st != 'ok' and arch:
        h['failure_arch'] = arch
    if refl and refl.get('reused'): h['reused'] = refl['reused']
    j = json.dumps(h, separators=(',', ':')).encode()
    if scope := _split_scope:
        proof = hashlib.sha256(scope.encode() + j)
        for m in modules: proof.update(m[2])
        j = b'{"split":"' + proof.hexdigest().encode() + b'",' + j[1:]
    tmp = result_path(key) + f'.{os.getpid()}.tmp'
    with open(tmp, 'wb') as f:
        f.write(RESULT_MAGIC + struct.pack('<I', len(j)) + j)
        for m in modules: f.write(m[2])
        if not sync: return tmp
        f.flush(); os.fsync(f.fileno())
    os.replace(tmp, result_path(key))


def sync_results(done):
    """[(temporary file, key)] of write_result(sync=False) made whole on storage, then renamed to their result files: what write_result does for each, with one os.sync
    for all of them in place of an fsync each. A delta update of Ocarina of Time keeps 42,800 shaders: an fsync each on the phone's shared storage (FUSE) took many
    minutes before the first progress line, and Prepare's card stood at "Translating shaders: 0 of 42,848" (docs/reference/packing.md, A delta update writes its kept
    shaders with an fsync each). Without os.sync (Windows): an fsync each, as before"""
    if not done: return
    if hasattr(os, 'sync'): os.sync()
    else:
        for tmp, _ in done:
            with open(tmp, 'r+b') as f: os.fsync(f.fileno())
    for tmp, k in done: os.replace(tmp, result_path(k))


def read_result(key, in_memory=False):
    """→ (key, status, error, (reflection, [(variant, size, stored, codec, SPIR-V or None)]) or None), as fin() returns it. The reflection has been through JSON, as index.json
    writes it, so a result read back and a result just made write the same library. A full build leaves the stored bytes in the file (Stored); a live layer keeps them in
    memory for its later publishes. Only DMSH_VK_LOOSE needs the decompressed SPIR-V"""
    p = result_path(key)
    with open(p, 'rb') as f:
        d = f.read(12); n = struct.unpack_from('<I', d, 8)[0]; h = json.loads(f.read(n)); o = 12 + n
        end = os.fstat(f.fileno()).st_size
        if not h['refl']: return key, h['st'], h['err'], None
        mods, loose = [], os.environ.get('DMSH_VK_LOOSE') == '1'
        for variant, size, ln, codec in h['modules']:
            if o + ln > end: raise ResultCut(p)   # cut after this run's check (result_file): the caller translates it again
            if loose or in_memory:
                f.seek(o); stored = f.read(ln)
                if len(stored) != ln: raise ResultCut(p)
            else: stored = Stored(p, o, ln)
            data = None
            if loose: data = zstd.decompress(stored) if codec == VK['CODEC_ZSTD'] else stored
            mods.append((variant, size, stored, codec, data))
            o += ln
    return key, h['st'], h['err'], (h['refl'] if loose or in_memory else StoredRefl(p), mods)


def _tmp_owner_gone(name):
    """Whether a result's temporary file (<key>.r.<pid>.tmp, write_result) is no running build's: its process is this one (the phone runs one build at a time in its
    own process, so it is a stopped run's) or has ended"""
    try: pid = int(name.rsplit('.', 2)[-2])
    except (ValueError, IndexError): return True
    if pid == os.getpid(): return True
    if os.name == 'nt': return False   # os.kill there ends the process (TerminateProcess) whatever the signal: no way to ask, so the file stays
    try: os.kill(pid, 0)
    except (ProcessLookupError, OverflowError): return True   # no such process (a number no pid can be)
    except (OSError, ValueError): return False
    return False


def split_files(results, output, checkpoint=None):
    """Recover space before the retry translates results released by an interrupted library write."""
    def regular(path):
        info = os.stat(path, follow_symlinks=False)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError('unexpected split build file link')
    partial = os.path.join(output, VK['LIB_FILE'] + '.tmp')
    if os.path.lexists(partial):
        regular(partial)
        if checkpoint and checkpoint.matches(partial):
            with open(partial, 'r+b') as f: os.fsync(f.fileno())
            os.replace(partial, os.path.join(output, VK['LIB_FILE']))
        else:
            os.unlink(partial)
    saved = set()
    for name in os.listdir(results):
        if re.fullmatch(r'[0-9a-f]{16}\.r', name):
            regular(os.path.join(results, name))
            saved.add(name[:-2])
    return saved
