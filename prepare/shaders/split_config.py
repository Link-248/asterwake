"""The selected profile and the settings installed in each search worker."""
import game as _game, collections, decomp, nup, re
from romfs import open, os


GAME = _game.load()   # the current game profile (DM_GAME, required): source group rules and the table header note
GROUPS, NOTE = GAME.pairs('shader_groups'), GAME.get('shader_note')
KEY_SKIP = tuple(int(x, 0) for x in GAME.get('shader_key_skip', '0+0').split('+'))   # control bytes the keys hash as zeros (key_ctl); prepare/survey/game.py checks the form

def keep_set():
    """DM_SPLIT_SELECTED=1: the keys whose code the package keeps, the profile's shader_seen.tsv (platform/android/SHADERS.md, Selected shaders) and the pixel shaders its shader_pairs.tsv and
    pso_pairs.tsv pair them with (dmsh_build.py build_keys, as vk_android_build.py takes a key list); None (every shader) without it or without a selected set.
    Pokémon Pokopia's 2.38 GiB .fdata holds 203,120 GLSLC outputs (5.9 GiB of control sections and code areas, 125,950 keys); kept whole, the phone's split ran out of memory there"""
    if os.environ.get('DM_SPLIT_SELECTED') != '1' or not os.path.isfile(GAME.table('shader_seen.tsv')): return None
    keys = {m[0] for ln in open(GAME.table('shader_seen.tsv')) if (m := re.match(r'[0-9a-f]{16}\b', ln))}
    pairs = collections.defaultdict(set)
    for t in ('shader_pairs.tsv', 'pso_pairs.tsv'):
        if os.path.isfile(GAME.table(t)):
            for ln in open(GAME.table(t)):
                if ln.strip() and not ln.startswith('#'): v, ps = ln.split()[:2]; pairs[v].add(ps)
    return keys | {ps for v in keys for ps in pairs.get(v, ())}

KEEP = keep_set()

GENERIC = os.environ.get('DM_SPLIT_GENERIC', '1' if GAME.get('provisional', '') == '1' else '0') == '1'

IN_WORKER = False   # this interpreter is one of prepare_split.py's file workers

PREPARE_SCAN = None   # scoped to the full Prepare split

COMMON, TREES = None, {}   # Unity common strings and borrowed type trees (given when the pool starts)

LARGE_FILE = int(os.environ.get('DM_SPLIT_LARGE', 256 << 20))   # bytes: a file no archive reader takes at least this large is scanned by one pool worker at a time (scan_file_in)
WORKER_FILE = 64 << 20   # bytes: from here on a file is mapped, not read whole (scan_whole), and left to the phone's main interpreter or, with enough memory, to a few workers after the others (PackService allows each file worker 512 MiB)
WORKER_LARGEST = WORKER_FILE   # bytes: this worker takes loose files below it (prepare_split.FileWorkers.start)
LARGE_LOCK = None   # the pool's lock for such files; None in this process (InProcess runs one job at a time)

def _pool_init(common, trees, zdicts={}, large_lock=None, generic=None):
    global COMMON, TREES, LARGE_LOCK, GENERIC
    if generic is not None: GENERIC = generic
    COMMON, TREES, decomp.ZDICTS, LARGE_LOCK = common, trees, zdicts, large_lock
    nup.share = large_lock is None

SPILL = int(os.environ.get('DM_SPLIT_SPILL', 32 << 20))   # bytes: a worker's pickled result larger than this comes back through a file (scan_batch_spilled)
