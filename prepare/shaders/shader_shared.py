"""Shared Unreal libraries, their suppliers and resumable groups."""
import collections, contextlib, hashlib, json, split_config, split_decoder, uepak
from archive_fields import red, unreadable_why
from romfs import open, os
from scan_cache import ScanCache, scan_digest
from scan_errors import Lost, no_format
from shader_key import compute_layout, nvn2_ctl
from shader_program import entry, last_put, skey
from shader_unreal import ue_archive_rows, ue_entries
from split_decoder import DecoderServiceError, restart_decoder
from split_progress import stage


def shared_shaders(romfs, main, files, ued, prefix, uniq, results=None):
    """Prepare's per-root archive view. Libraries override main in name order, and the last
    archive index wins within a library, even when two groups interleave in the shader table."""
    with contextlib.ExitStack() as readers:
        return _shared_shaders(romfs, main, files, ued, prefix, uniq, results, readers)

GROUPS_AHEAD = 1024   # shader groups whose blocks are found together (uepak.Toc.expect)

def _shared_shaders(romfs, main, files, ued, prefix, uniq, results, readers):
    import tempfile
    from romfs import mapped_bytes
    keys, taken = uepak.Keys([main]), set()
    paths = [p for p, _ in files if p.endswith('.pak')]
    toc_paths = [p for p, _ in files if p.endswith('.utoc')]
    if paths or toc_paths: stage('checking Unreal shader archives')
    def broken(path, error):
        taken.add(path)
        results.append((os.path.relpath(path, romfs), {}, set(), ('unreadable', unreadable_why(error, path))))
    bad = None if results is None else broken
    tocs = uepak.read_tocs(toc_paths, strict=True, bad=bad)
    readers.callback(uepak.close_partitions, tocs)
    sources = uepak.mounted_libraries(romfs, tocs, paths, keys, taken, strict=True, readers=readers, bad=bad)
    suppliers = set()
    for t in tocs:
        shader_chunks = t.of_type(uepak.IO_SHADER_CODE) + t.of_type(uepak.IO_SHADER_LIBRARY)
        if shader_chunks:
            suppliers.update([t.path, *t.ucas_paths()])
            if len(shader_chunks) == len(t.ids): taken.update([t.path, *t.ucas_paths()])
    if ued and (sources or not prefix) and os.path.isdir(ued):
        copies = [n for n in os.listdir(ued) if n.lower().endswith('.ushaderbytecode') and not n.startswith('._')]
        stamps = {}
        managed = os.path.isfile(os.path.join(ued, 'stamp')) or os.path.isfile(os.path.join(ued, 'sources.json'))
        if sources and copies:
            try:
                with open(os.path.join(ued, 'sources.json')) as f: stamps = json.load(f)
            except (FileNotFoundError, ValueError): pass
        for name in (sources.keys() & copies if sources or managed else copies):
            path = os.path.join(ued, name)
            if name in sources:
                stamp = stamps.get(name) if isinstance(stamps, dict) else None
                if not isinstance(stamp, dict) or not isinstance(stamp.get('groups'), list): continue
                try: current = uepak.source_digest(romfs, sources[name], stamp['groups'])
                except (TypeError, ValueError): continue
                if not current or current != stamp.get('source'): continue
                with open(path, 'rb') as f:
                    if hashlib.file_digest(f, 'sha256').hexdigest() != stamp.get('decoded'): continue
            sources[name] = (path,)
    def unlock(t):
        if t.encrypted and not t.key:
            path = t.path[:-5] + '.pak'
            if os.path.isfile(path): t.key = keys(path)
        return t

    def unreadable(error, label):
        if results is None or no_format(error): raise error
        if isinstance(error, DecoderServiceError): restart_decoder(error)
        results.append((label, {}, set(), ('unreadable', unreadable_why(error, label))))

    rd = os.environ.get('DM_SPLIT_RESUME')
    if rd and sources:
        # Include the complete mount set: a new group-only patch can change a library
        # without touching its TOC. Virtual inputs include their enclosing package's identity.
        inputs = suppliers.union(paths, [main], (v[0] for v in sources.values() if len(v) == 1))
        digest = scan_digest([romfs, prefix, sorted(sources)], [(p,) for p in sorted(inputs)])
    for name, source in sorted(sources.items()):
        stage(f'reading {name}')
        label = f'{prefix}/ue_shaders/{name}'
        header, latest = None, {}
        def merge(job, result):
            nonlocal header
            if job == 0:
                header = result[1]
                return
            for key, (i, value) in result[1].items():
                if key not in latest or i > latest[key][0]: latest[key] = (i, value)   # noqa: B023  # called within this iteration
        cache = ScanCache(os.path.join(rd, 'shared', hashlib.sha256((romfs + '\0' + name).encode()).hexdigest()),
                          digest, restore=merge) if rd else ScanCache(None)
        def save(job, read, label=label):
            # This is last_entries' precedence with KEEP applied before the next record.
            batch, lost = {}, None if results is None else Lost()
            for i, (where, st, ctl, code) in ue_entries(label, read(lost), lost):
                key = skey(ctl, code)
                slot = (key, compute_layout(ctl) if split_config.GENERIC and st == 'cs' and nvn2_ctl(ctl) else None)
                if i >= batch.get(slot, (-1,))[0]: batch[slot] = i, entry(where, st, ctl, code, key)
            extra = lost and lost.extra()
            if extra: results.append((label, {}, set(), extra))
            result = (label, batch, set(), extra or {})   # an unreadable result is no checkpoint: Retry reads it again
            merge(job, result)
            cache.add(job, [result])   # noqa: B023  # called within this iteration
        try:
            if len(source) < 3:
                if 1 not in cache.have:
                    packed = len(source) == 2
                    with tempfile.TemporaryFile() if packed else open(source[0], 'rb') as src:
                        if packed:
                            source[0].copy_to(source[1], src, decode=split_decoder.oodle)
                            src.flush()
                        with mapped_bytes(src) as tables:
                            save(1, lambda lost: ue_archive_rows(tables, label, split_decoder.oodle if packed else None, src=src, lost=lost))   # noqa: B023  # called at once
            else:
                t, i, lookup = source
                if header is None:
                    header = unlock(t).read(i, split_decoder.oodle)
                    cache.add(0, [(label, header, set(), {})])
                _, _, _, ents, idx, groups = uepak.io_tables(t, i, header)
                def owner(gid):
                    pair = lookup(gid)   # noqa: B023  # called within this iteration
                    return (unlock(pair[0]), pair[1]) if pair else None
                seen = set()
                for g, group in enumerate(groups):
                    if g % GROUPS_AHEAD == 0:
                        near = collections.defaultdict(list)
                        for n, (gid, _) in enumerate(groups[g:g + GROUPS_AHEAD], g + 1):
                            if n not in cache.have and (pair := lookup(gid)): near[pair[0]].append(pair[1])   # (not owner: it raises for a missing key, which costs that group only)
                        for c, chunks in near.items(): c.expect(chunks)
                    first, count = group[1][:2]
                    indices = idx[first:first + count]
                    if any(s >= len(ents) or (ents[s] >> 4) & 0x3fffffff != g for s in indices):
                        red(f'{label}: invalid indices in shader group {g}')
                    seen.update(indices)
                    if g + 1 in cache.have: continue
                    try: save(g + 1, lambda _: uepak.io_group(t, g, group, ents, idx, split_decoder.oodle, owner))   # noqa: B023  # called at once
                    except (Exception, SystemExit) as e: unreadable(e, f'{label} group {g}')
                if len(seen) != len(ents): red(f'{label}: {len(ents) - len(seen)} shaders in no group')
        except (Exception, SystemExit) as e: unreadable(e, label)
        finally:
            cache.flush()
        for (key, _), (_, value) in sorted(latest.items(), key=lambda item: item[1][0]):
            last_put(uniq, key, value)
    return taken
