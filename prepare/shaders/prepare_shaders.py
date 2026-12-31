"""Keep full Prepare translation results in the app cache, keyed by their build inputs."""
import collections
import contextlib
import hashlib
import json
import os
import re
from pathlib import Path
import runpy
import shutil
import stat
import struct
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import dmsh_chain
import shader_job, shader_program, split_config
import versions

BUILD = HERE / 'vk_android_build.py'
PROOF_JSON = json.JSONEncoder(separators=(',', ':'), sort_keys=True)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def signature(items):
    return digest(PROOF_JSON.encode(items).encode())


def stream_hash(f, prefix=b'', copy=None):
    # Most results occupy just a few KiB. Bound the buffer for large modules too.
    h = hashlib.sha256(prefix)
    while block := f.read(64 << 10):
        h.update(block)
        if copy is not None: copy.write(block)
    return h.hexdigest()


def file_hash(path):
    with path.open('rb') as f:
        return stream_hash(f)


def producer():
    """What makes a translation, besides the shader and its profile (the build itself checks the translator against its lock file)"""
    return signature([versions.SHADERS, dmsh_chain.options(), os.environ.get('DMSH_VK_RAW')])


# What 2.0.0 to 2.0.4 and 2.0.5 wrote for the translator behind today's producer(). Their shaders are the same,
# so they are kept. A new DM_SHADERS_VERSION gives another producer() and ends this by itself.
RELEASED = {'9e398f589008cc960592c45d343240f760c412088a821ae684d7d02c94de836f': (
    '4747669bc28b05b92be155f294e3d8f11b8a886c21cfd3bf96f8e2592eb76562',
    'a4f445ca8eba83fc5673ef81bac9b3ef74ee37adeb8ca20a9f851c1be386dff1')}


def record_hashes(pkg, rows):
    # Certify the exact record, including control bytes masked out of the lookup key.
    # If a package is numbered differently, leave location discovery to the normal builder.
    records = {}
    for path in sorted(pkg.glob('*.bin')):
        name, i = path.name, 0
        with path.open('rb') as f:
            fd = f.fileno()
            for _, data, starts in shader_job.record_windows(fd, os.fstat(fd).st_size):
                with memoryview(data) as view:
                    for a, b in zip(starts, starts[1:]):
                        key = rows.get((name, i))
                        i += 1
                        if not key or not 0x38 < b - a <= shader_job.RECORD_LIMIT: continue
                        nc, nb = struct.unpack_from('<II', data, a + 0x28)
                        if nc < 0x24 or 0x38 + nb + nc != b - a: continue
                        code = a + 0x38
                        if shader_program.skey(data[code + nb:b], view[code:code + nb], data[a + 8:a + 12] == b'CSL1') == key:
                            # Ordinal, file name and source path can change when one record is
                            # inserted. Only the stage prefix and the record reach job_for.
                            records[key] = signature([name[:2], digest(view[a:b])])
    return records


def table_lines(path):
    with path.open() as lines:
        for line in lines: yield line.removesuffix('\n')


def dependencies(pkg):
    g = split_config.GAME
    rows, seen = {}, set()
    for line in table_lines(g.table('shader_map.tsv')):
        c = line.split('\t', 4)
        if len(c) > 4 and c[0].endswith('.bin') and c[3] not in seen:
            seen.add(c[3])
            rows[c[0], int(c[1])] = c[3]
    records = record_hashes(pkg, rows)
    del rows
    profile = dmsh_chain.profile_rows(g)
    extra = []
    pairs, paired_pixels, mesh = collections.defaultdict(set), set(), collections.defaultdict(set)
    facts, mesh_pairs, dual = {}, {}, set()
    for table in dmsh_chain.INPUT_TABLES:
        if table == 'shader_map.tsv': continue
        p = g.table(table)
        if table == 'pso_pairs.tsv' and not p.exists(): p = pkg.parent / table
        if table == 'shader_facts.tsv' and p.is_file():
            for line in table_lines(p):
                if not line.strip() or line.startswith('#'): continue
                key, data = line.split('\t', 1)
                facts[key] = digest(data.encode())
                fact = json.loads(data)
                if fact.get('mesh'): mesh_pairs[key] = fact.get('pair', ())
                else: mesh_pairs.pop(key, None)
        elif table == 'dual_want.tsv' and p.is_file():
            dual = {line.split()[0] for line in table_lines(p) if line.strip() and not line.lstrip().startswith('#')}
        elif p.is_file() and table in ('shader_pairs.tsv', 'pso_pairs.tsv'):
            for line in table_lines(p):
                if line.strip() and not line.startswith('#'):
                    vs, ps = line.split()
                    pairs[vs].add(ps)
                    paired_pixels.add(ps)
        elif table not in ('shader_map.tsv.conflicts.tsv', 'bf_want.tsv', 'geo_mesh.tsv',
                                     'shader_facts.tsv', 'dual_want.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv'):
            extra.append((table, file_hash(p) if p.is_file() else None))
    for key, partners in mesh_pairs.items():
        for pixel in partners: mesh[pixel].add((key, facts[key]))
    pairs = {v: ps & seen for v, ps in pairs.items()}

    def certify(producer):
        # A single shader_versions label describes the build. It stays in the library
        # stamp. Only the selected records and their dependencies reach translation.
        rows = profile
        if len(g.values('shader_versions')) == 1:
            rows = re.sub(rb'(?m)^shader_versions\tv[0-9]+$', b'shader_versions\tv*', rows)
        common = signature([producer, g.id, digest(rows), *extra])
        hashes = {k: signature([common, rec, facts.get(k), k in dual, sorted(mesh.get(k, ())), k in paired_pixels])
                  for k, rec in records.items()}
        proofs = {}
        for key, record in hashes.items():
            pixels = pairs.get(key)
            if not pixels:
                proofs[key] = signature([record, []])
            elif pixels <= hashes.keys():
                proofs[key] = signature([record, [hashes[p] for p in sorted(pixels)]])
        return proofs
    return certify, pairs


def atomic_write(path, body):
    tmp = path.with_suffix('.tmp')
    with tmp.open('wb') as f:
        f.write(body)
        f.flush()
        os.fsync(f.fileno())
    tmp.replace(path)


def retag_result(path, src, offset, h, inputs, checksums):
    """Rewrite one verified header while it is in memory. Close the source before replacing it."""
    h['inputs'] = inputs
    head = json.dumps(h, separators=(',', ':')).encode()
    tmp = path.with_suffix('.tmp')
    with tmp.open('wb') as dst:
        src.seek(offset)
        prefix = b'DMVKRES1' + struct.pack('<I', len(head)) + head
        dst.write(prefix)
        if h['key'] in checksums: checksums[h['key']] = stream_hash(src, prefix, dst)
        else: shutil.copyfileobj(src, dst)
        dst.flush()
        os.fsync(dst.fileno())
    return tmp


def retained_results(folder, proofs, pairs, inputs):
    marker = folder / 'proofs.json'
    try: old = json.loads(marker.read_bytes())
    except (FileNotFoundError, ValueError): old = {}
    if not isinstance(old, dict) or not isinstance(old.get('keys'), dict): old = {}
    kept, retag = set(), old.get('inputs') != inputs
    # Drop the duplicate proof table before collecting the saved paths on Resume.
    same = not retag and old.get('keys') == proofs
    if same: old['keys'] = proofs
    paths = {p.stem: p for p in folder.glob('*.r')}
    # A completed build certifies every result. An interrupted build can also have
    # new results from the builder, but must still check all hashes it inherited.
    complete = 'results' in old
    checksums = old.get('results', old.get('retained', {}))
    if not isinstance(checksums, dict): complete, checksums = True, {}
    # On an update check pixels first, so a failed pixel costs no write for its vertices.
    # Keeping every decoded reflection until the last pixel check can take several GiB.
    for key in sorted(paths, key=pairs.__contains__) if retag and pairs else paths:
        if key not in proofs: continue
        if not same and old.get('keys', {}).get(key) != proofs[key]: continue
        if complete and key not in checksums: continue
        path = paths[key]
        with path.open('rb') as f:
            pre = f.read(12)
            if len(pre) != 12 or pre[:8] != b'DMVKRES1': continue
            n = int.from_bytes(pre[8:], 'little')
            if n > 1 << 20: continue
            head = f.read(n)
            if len(head) != n: continue
            offset = 12 + n
            # Verify the exact header we parse and every stored module in one pass.
            if key in checksums and stream_hash(f, pre + head) != checksums[key]: continue
            try:
                h = json.loads(head)
                if not (h['inputs'] == old.get('inputs') and h['key'] == key and h['st'] == 'ok' and not h.get('reused')
                        and offset + sum(m[2] for m in h['modules']) == os.fstat(f.fileno()).st_size): continue
            except (ValueError, KeyError, TypeError, IndexError): continue
            kept.add(key)
            if not retag or any(p not in kept and p not in pairs for p in pairs.get(key, ())): continue
            tmp = retag_result(path, f, offset, h, inputs, checksums)
        tmp.replace(path)
    # A previous failed pixel shader may succeed on Retry and change vertex output padding.
    kept = {k for k in kept if k not in pairs or pairs[k] <= kept}
    # If the builder stops during an unchanged warm run, its last completed checksums
    # must still protect the next retry. Nothing has changed that needs publishing.
    if complete and same and len(kept) == len(paths) == len(proofs) == len(checksums):
        return len(kept)
    for k in paths.keys() - kept: paths[k].unlink()
    retained = {k: checksums[k] for k in kept if k in checksums}
    # Old results are gone before the new generation can publish its first .r by rename.
    pending = {'inputs': inputs, 'keys': proofs}
    if retained: pending['retained'] = retained
    if not same or old != pending:
        del old, paths, checksums
        atomic_write(marker, json.dumps(pending, separators=(',', ':')).encode())
    fd = os.open(folder, os.O_RDONLY)
    try: os.fsync(fd)
    finally: os.close(fd)
    return len(kept)


def indexed_hashes(folder, proofs):
    """Compact private receipts from earlier builds. The builder verifies each actual
    entry against the expected hash, including bindings, constants and every module."""
    expected = {}
    for path in folder.glob('*.tsv'):
        try:
            with path.open('rb') as f:
                for line in f:
                    if not re.fullmatch(rb'[0-9a-f]{16}\t[0-9a-f]{64}\t[0-9a-f]{16}\n', line): continue
                    key, proof, entry = line[:-1].decode('ascii').split('\t')
                    if proofs.get(key) == proof: expected[key] = entry
        except FileNotFoundError: continue
    return expected


def known_hashes(folder, proofs, certify):
    """The receipts for these proofs, and those the released versions wrote for the same inputs"""
    expected = indexed_hashes(folder, proofs)
    for released in RELEASED.get(producer(), ()):
        if len(expected) < len(proofs) and any(folder.glob('*.tsv')):
            expected = indexed_hashes(folder, certify(released)) | expected
    return expected


def save_index(path, proofs, pairs, hashes):
    # A vertex padded without a failed pixel shader is not evidence for the next Retry.
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix('.tmp')
    with tmp.open('w', encoding='ascii') as f:
        for key, entry in hashes.items():
            if key in proofs and all(p in hashes for p in pairs.get(key, ())):
                f.write(f'{key}\t{proofs[key]}\t{entry}\n')
        f.flush()
        os.fsync(f.fileno())
    tmp.replace(path)


class SplitEntries:
    """Use complete library entries only. Results in strict-split stay bound to one source."""
    def __init__(self, index):
        self.index = Path(index)
        self.proofs = self.expected = {}

    def prepare(self, pkg):
        game = split_config.GAME
        if (os.environ.get('DM_GAMES_FIRST') != '1' or os.environ.get('DM_SPLIT_SELECTED') != '0' or
                os.environ.get('DM_SPLIT_TARGETED') != '0' or os.environ.get('DMSH_VK_RAW') == '1' or
                not self.index.is_absolute() or
                self.index.parent.name != game.id or self.index.parent.parent.name != 'shader-index' or
                not re.fullmatch(re.escape(game.id) + r'-[0-9]+-[0-9a-f]{64}\.tsv', self.index.name)):
            return
        certify, self.pairs = dependencies(pkg)
        self.proofs = certify(signature(['strict-entry-v1', producer()]))
        roots = os.environ.get('DMSH_VK_DELTA_FROM', '').split(os.pathsep)
        if all(os.path.isabs(r) and r != os.devnull for r in roots):
            try: self.expected = indexed_hashes(self.index.parent, self.proofs)
            except OSError as e: print(f'Prepare: cannot read split index ({e}), translating', flush=True)

    def commit(self, built):
        if not self.proofs or built['RAW']: return
        hashes = built['_hashes']
        if hashes.keys() != set(built['keys']) - built['FAILED'] or any(
                k not in self.expected or hashes[k] != self.expected[k] for k in built['REUSED']):
            sys.exit('[RED] incomplete or inconsistent split library')
        try: save_index(self.index, self.proofs, self.pairs, hashes)
        except OSError as e: print(f'Prepare: could not save split index ({e})', flush=True)


def split_resume(cache, marker, source, entries=None):
    """A stopped full build can continue in the job's result folder. Never seed a different split."""
    root = os.environ.get('DMSH_VK_RESULTS')
    if (not cache or not root or not os.path.isabs(root) or len(sys.argv) != 5 or
            os.environ.get('DMSH_VK_REQUIRE_ALL') != '1' or os.environ.get('DMSH_VK_LOOSE') == '1' or
            not re.fullmatch('[0-9a-f]{64}', source)):
        return None, None
    pkg, game = marker.parent, split_config.GAME
    contents = [[p.name, file_hash(p)] for p in sorted(pkg.glob('*.bin'))]
    for name in dmsh_chain.INPUT_TABLES:
        path = game.table(name)
        if name == 'pso_pairs.tsv' and not path.is_file(): path = pkg.parent / name
        contents.append([name, file_hash(path) if path.is_file() else None])
    scope = signature([source, producer(), game.id, digest(dmsh_chain.profile_rows(game)), contents])
    results = Path(root) / 'strict-split'
    if Path(root).is_symlink() or results.is_symlink():
        raise ValueError('unexpected split result directory link')
    results.mkdir(parents=True, exist_ok=True)
    if entries: entries.prepare(pkg)
    return str(results), scope


class SplitLibrary:
    """A strict job may stop after consuming every result, before recording completion."""
    def __init__(self, results, scope):
        self.path = Path(results) / 'written'
        self.scope = scope
        self.expected = None

    def start(self, identity):
        self.stamp = signature([self.scope, identity])

    def matches(self, library):
        if not self.path.exists() or not Path(library).exists(): return False
        for path in (self.path, Path(library)):
            info = path.lstat()
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                raise ValueError('unexpected split library link')
        with self.path.open('rb') as f: proof = f.read(130)
        if not re.fullmatch(rb'[0-9a-f]{64} [0-9a-f]{64}', proof): return False
        stamp, expected = proof.decode().split()
        if stamp != self.stamp or file_hash(Path(library)) != expected: return False
        self.expected = expected
        return True

    def seal(self, checksum):
        self.expected = checksum
        with tempfile.NamedTemporaryFile(dir=self.path.parent, suffix='.tmp', delete=False) as f:
            f.write((self.stamp + ' ' + checksum).encode())
            f.flush()
            os.fsync(f.fileno())
        os.replace(f.name, self.path)


def build_split(results, scope=None, expected=None):
    """Release a strict result once its last module is in the library."""
    if os.environ.get('DMSH_VK_REQUIRE_ALL') != '1':
        return runpy.run_path(str(BUILD), run_name='__main__')
    directory = os.open(results, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        def release(path):
            parent, name = os.path.split(path)
            if parent != results or not re.fullmatch(r'[0-9a-f]{16}\.r', name):
                raise ValueError('unexpected temporary shader result')
            info = os.stat(name, dir_fd=directory, follow_symlinks=False)
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                raise ValueError('unexpected temporary shader result link')
            os.unlink(name, dir_fd=directory)
        return runpy.run_path(str(BUILD), run_name='__main__', init_globals={'PREPARE_HASHES': expected,
                       '_release_split_result': release, '_split_scope': scope,
                       '_split_library': SplitLibrary(results, scope) if scope else None})
    finally:
        os.close(directory)


def main():
    cache = sys.argv[1]
    sys.argv = [str(BUILD), *sys.argv[2:]]
    marker = Path(sys.argv[3]) / '.split-source'
    if marker.is_file():
        # Never promote a profile-only delta across a volume replacement.
        source = marker.read_text()
        saved = {k: os.environ.get(k) for k in ('DMSH_VK_DELTA_FROM', 'DMSH_VK_RESULTS')}
        try:
            index = os.environ.get('DMSH_VK_PREPARE_INDEX')
            entries = SplitEntries(index) if cache and index else None
            folder, scope = split_resume(cache, marker, source, entries)
            expected = entries.expected if entries else None
            with (contextlib.nullcontext(folder) if folder else tempfile.TemporaryDirectory()) as results:
                if not expected: os.environ['DMSH_VK_DELTA_FROM'] = os.devnull
                os.environ['DMSH_VK_RESULTS'] = results
                built = build_split(results, scope, expected)
        finally:
            for key, value in saved.items():
                if value is None: os.environ.pop(key, None)
                else: os.environ[key] = value
        if marker.read_text() != source:
            sys.exit('[RED] split package changed during translation')
        folder = Path(built['out'])
        checksum = file_hash(folder / 'dmsh_vk.lib')
        receipt = built.get('_split_library')
        if receipt and receipt.expected and checksum != receipt.expected:
            sys.exit('[RED] split library changed during verification')
        if entries: entries.commit(built)
        atomic_write(folder / '.split-source', (source + ' ' + checksum).encode())
        return
    if not cache:
        os.environ['DMSH_VK_DELTA_FROM'] = os.devnull
        runpy.run_path(str(BUILD), run_name='__main__')
        return
    folder = Path(cache)
    folder.mkdir(parents=True, exist_ok=True)
    pkg = Path(sys.argv[3])
    certify, pairs = dependencies(pkg)
    proofs = certify(producer())
    index = Path(os.environ.get('DMSH_VK_PREPARE_INDEX') or folder / 'entries.tsv')
    expected = known_hashes(index.parent, proofs, certify)
    del certify   # release the per-record hashes and facts before starting workers
    inputs = dmsh_chain.inputs(split_config.GAME)
    n = retained_results(folder, proofs, pairs, inputs)
    print(f'Prepare: {n} translation results with matching inputs', flush=True)
    os.environ['DMSH_VK_RESULTS'] = str(folder)
    built = runpy.run_path(str(BUILD), run_name='__main__', init_globals={'PREPARE_HASHES': expected})
    if not built['RAW']:
        save_index(index, proofs, pairs, built['_hashes'])
    if folder.exists():
        checksums = {}
        for p in folder.glob('*.r'):
            key = p.stem
            if key not in proofs or key not in built['_hashes'] or key in built['REUSED']:
                p.unlink()
            else: checksums[key] = file_hash(p)
        atomic_write(folder / 'proofs.json', json.dumps({'inputs': inputs, 'keys': proofs, 'results': checksums},
                                                       separators=(',', ':')).encode())


if __name__ == '__main__':
    main()
