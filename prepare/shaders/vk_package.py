"""Find records by shader key and read them from the open package descriptors."""
import functools, os, struct, sys
import shader_job, shader_key


def bind_package():
    global GAME, ORDER, TOTAL, dm_dir, loc
    from vk_state import GAME, ORDER, TOTAL, dm_dir, loc
    MISSING.clear()


def record_key(rec, skey):
    """The key of one package record ('BTCDBTCD', +0x28 control length, +0x2c code length, from +0x38 the code area then the control section: shader_split.py), or None
    when the record is not one, or holds no shader: a selected split's empty record (shader_program.py EMPTY_RECORD, DM_SPLIT_SELECTED) has no control section, and a
    section shorter than 0x24 bytes does not hold its own length (+0x20), which the key reads"""
    if len(rec) < 0x38 or rec[:8] != b'BTCDBTCD': return None
    tl, cl = struct.unpack_from('<2I', rec, 0x28)
    if tl < 0x24 or 0x38 + cl + tl > len(rec): return None
    return skey(rec[0x38 + cl:0x38 + cl + tl], rec[0x38:0x38 + cl], rec[8:12] == b'CSL1')


def locate(keys, loc, files, skey):
    """Each key's record in the package, found by its hash. The map's (file, record) is where the split that made the profile's shader_map.tsv put it, and another split
    numbers its records otherwise: the map depends on what was scanned (base, update and DLC RomFS), so a package from another split gives every shader another shader's
    code when read by the map's numbers. files: {file name: [records]} of the package (a record = bytes, or a callable giving them). → ({key: (file, record)}, [problems]):
    a key whose record is at the map's place is kept there; otherwise it is taken from any package file of its stage that holds it; a key no file of its stage holds is a problem"""
    def key_at(name, i):
        r = files[name][i]
        return record_key(r() if callable(r) else r, skey)

    found = dict.fromkeys(keys)   # keep request order, including when a scan finds the keys in a different order
    for k in found:
        name, i = loc[k]
        if name not in files or not 0 <= i < len(files[name]) or key_at(name, i) != k: break
        found[k] = loc[k]
    else:
        return found, []

    # Another split. Scan once for the remaining keys, preferring the map's copy when a key occurs twice.
    checked = {pos for pos in found.values() if pos is not None}
    for n in sorted(files):
        for j in range(len(files[n])):
            if (n, j) in checked: continue
            rk = key_at(n, j)
            if rk not in found or loc[rk][0][:2] != n[:2]: continue
            if found[rk] is None or loc[rk] == (n, j): found[rk] = (n, j)
    bad = []
    for k in [key for key, pos in found.items() if pos is None]:
        name, i = loc[k]
        bad.append(f'{k}: not in the package (the map has it as {name}#{i})')
        del found[k]
    return found, bad


packs = {}


def index_packs():
    """The shader package's files opened, once: (descriptor, record offsets) each; a record is read when its job is made, no package kept in memory (dmsh_build.py record_index)"""
    if not packs:
        try: _bins = sorted(n for n in os.listdir(dm_dir) if n.endswith('.bin'))
        except OSError as e: sys.exit(f'[RED] shader package {dm_dir}: {e}')
        for _name in _bins: packs[_name] = shader_job.record_index(os.path.join(dm_dir, _name))


def _rec(name, k):
    fd, offs = packs[name]
    return os.pread(fd, offs[k + 1] - offs[k], offs[k])


MISSING = set()   # keys the package does not hold, left out of this build (DMSH_VK_REQUIRE_ALL=0: open_packs)


def open_packs(ks):
    """The shader package opened (once) and the records of the shaders ks found: each record checked against its key, and found by it when the package is not the one
    the map was made from (locate). → the keys of ks found. A key the package does not hold stops the build, except with DMSH_VK_REQUIRE_ALL=0 (the phone's Try anyway:
    a game version the profile's map was not made from, which the player was warned may not draw everything): it is left out of this build, as a shader that did not
    build is left out of the library, and counted in one [RED] line"""
    index_packs()
    # A partial build can need just one record. Keep one view per file instead of a closure per record.
    class Records:
        def __init__(self, name): self.name = name
        def __len__(self): return len(packs[self.name][1]) - 1
        def __getitem__(self, i): return _rec(self.name, i)

    _files = {n: Records(n) for n in packs}
    _found, _bad = locate(ks, loc, _files, functools.partial(shader_key.skey, skip=tuple(int(x, 0) for x in GAME.get('shader_key_skip', '0+0').split('+'))))
    if _bad and os.environ.get('DMSH_VK_REQUIRE_ALL') != '0':
        close_packs()
        sys.exit(f'[RED] {len(_bad)} of the {len(ks)} shaders to build are not in the package {dm_dir}: it is not a split of the game version the profile\'s shader_map.tsv was made from '
                 '(split the dump again: pack_android.py does it when the package is missing). ' + '; '.join(_bad[:5]))
    if _bad:
        _gone = {k for k in ks if k not in _found}
        MISSING.update(_gone); ORDER[:] = [k for k in ORDER if k not in MISSING]; TOTAL[0] -= len(_gone)
        print(f'[RED] {len(_gone)} of the {len(ks)} shaders to build are not in the package {dm_dir} (a game version the profile\'s shader_map.tsv was not made from): '
              'the library is written without them (DMSH_VK_REQUIRE_ALL=0). ' + '; '.join(_bad[:5]), flush=True)
    _moved = sum(1 for k in _found if _found[k] != loc[k])
    if _moved: print(f'{_moved} of the {len(ks)} shaders are at other places in this package than in the profile\'s shader_map.tsv (another split of the game): each is read from where its key is', flush=True)
    loc.update(_found)
    return [k for k in ks if k in _found]


def close_packs():
    for _fd, _ in packs.values(): os.close(_fd)
    packs.clear()
