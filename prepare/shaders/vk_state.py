"""One build per interpreter. Set up the profile, job tables and options on each run.
The bind functions take references once, before any batch starts. A second runpy run
in this interpreter must bind the new tables even when its imports are cached."""
import collections, json, os, shutil, sys, threading, time
import dmsh_chain, shader_job, versions
from shader_library import VK
from vk_tools import XlateLib, check_translator, is_lib, spirv_validator


try: from compression import zstd   # Python 3.14; before it, pip install backports.zstd (shader_split.py needs it too)
except ImportError:
    try: from backports import zstd   # pyright: ignore[reportMissingImports]
    except ImportError: zstd = None


# The device answers only this build gives the translator (Program.cs; dmsh_abi_vk.h): Adreno's 64-lane subgroups, storage buffers bound at an aligned-down address, and
# geometry passthrough the shader does itself (no SPV_NV_geometry_shader_passthrough).
# Bits of the gather coordinate bias (Program.cs QueryHostGatherBiasPrecision; Ryujinx TexturePass): the translator moves each gather coordinate by
# 1 / (size x 2^(bits + 1)) texel, 1 / 512 at 8. Adreno's texture unit (the hardware, so Qualcomm's driver and Turnip alike) rounds a gather coordinate that lies just below a
# texel edge to the footprint before it, where Maxwell takes the next one: dark 16x16 tile boxes in Tears of the Kingdom's tiled lighting (Eden #4565, which applies the same
# 1 / 512 on Qualcomm and Turnip; nx2android 44eca7e, a constant 8 in its Android chain). A constant of this target, not a probe of the machine that builds: a library's
# version is the same whether a computer or a phone made it, so both must translate alike. It also holds where it is not
# needed: 8 is Vulkan's usual subTexelPrecisionBits (Adreno, Mali, Turnip), the nudge is half of one such step, so a coordinate on the edge or past it keeps its footprint;
# only one less than half a step below an edge moves to the next footprint, the one Maxwell takes. A GPU that ever needs another value is a new
# target with its own version, not a switch
GATHER_BIAS = 8


ANSWERS = {'subgroup_size': VK['SUBGROUP_SIZE'], 'ssbo_align': VK['SSBO_ALIGN'], 'gs_passthrough': False, 'shared_max': VK['SHARED_MAX'], 'gather_bias': GATHER_BIAS}


def mesh_inputs(FACTS, PAIRS):
    # NVN2 mesh programs' per-primitive outputs (shader_program.py mesh_facts: "mesh" after -1, codes 4 + 4 g + c) → their pixel shaders' inputs at those locations
    # (spv_io.py per_primitive_inputs). For a pixel shader also paired with a vertex shader, only the native mesh copies get these decorations.
    MESH_PRIM = collections.defaultdict(set); _prim_of = collections.defaultdict(dict)
    for _k, _f in FACTS.items():
        _l = _f.get('mesh') or []
        if not _l or not _l[0]: continue   # a task program
        _s = set()
        if -1 in _l[3:]:
            _e = _l.index(-2, _l.index(-1, 3)) if -2 in _l[_l.index(-1, 3):] else len(_l)
            _s = {(c - 4) // 4 for c in _l[_l.index(-1, 3) + 1:_e] if c >= 4}
        for _p in _f.get('pair', ()): MESH_PRIM[_p] |= _s; _prim_of[_p][_k] = _s
    # Only mesh partners need to know whether a vertex shader also uses them. Avoid a reverse index of every pair in every interpreter.
    _mesh_with_vs = {p for pixels in PAIRS.values() for p in pixels if p in _prim_of} if _prim_of else set()
    for _p, _m in _prim_of.items():   # every mesh program drawn with one pixel shader must write the same inputs per primitive, or one of them mismatches its decorations
        if _p not in _mesh_with_vs and len({frozenset(s) for s in _m.values()}) > 1: print(f'[RED] pixel shader {_p}: its mesh programs write different inputs per primitive ' + ', '.join(f'{k} {sorted(s)}' for k, s in sorted(_m.items())), flush=True)
    MESH_PRIM = collections.defaultdict(set, {p: s for p, s in MESH_PRIM.items() if s})
    MESH_SHARED = {p: _prim_of[p] for p in MESH_PRIM if p in _mesh_with_vs}
    for _p in MESH_SHARED: del MESH_PRIM[_p]
    return MESH_PRIM, MESH_SHARED


def setup(package, cache, selection, WORKER, scope):
    global dm_dir, cache_root, want, _split_scope
    global VKV, VALIDATE, VAL_ID, XLATE, XLATE_LIB, GAME, INPUTS, FACTS, out
    global pc_of, loc, PAIRS, DUAL_WANT, MESH_PRIM, MESH_SHARED, PS_INPUTS, TWINS
    global XLATE_J, XLATE_GATE, ZSTD_LEVEL, keys, NJ, BATCH, STAGE_OF, ORDER, RAW, RES
    global PROGRESS, DONE, TOTAL, _stage_at, _plock
    dm_dir, cache_root, want = package, cache, selection
    _split_scope = WORKER.get('split_scope') if WORKER else scope
    VKV = versions.SHADERS
    SPIRV_VAL = os.environ.get('SPIRV_VAL') or shutil.which('spirv-val')
    if not SPIRV_VAL: sys.exit('[RED] no spirv-val (SPIRV-Tools: brew install spirv-tools, or micromamba install -c conda-forge spirv-tools)')
    VALIDATE = spirv_validator(SPIRV_VAL); VAL_ID = VALIDATE.version   # in each result's stamp: another validator builds the results again
    XLATE = os.environ.get('XLATE', os.path.join(dmsh_chain.XLATE_DIR, 'dmsh_xlate'))
    XLATE_LIB = XlateLib(XLATE) if is_lib(XLATE) else None
    _bad = [] if WORKER else check_translator(XLATE_LIB)   # (the parent checked the same translator)
    if _bad: sys.exit('\n'.join('[RED] translator does not match the lock file: ' + b for b in _bad))
    GAME = dmsh_chain.load_game(); INPUTS = dmsh_chain.inputs(GAME)
    import dmsh_facts
    FACTS = dmsh_facts.load()
    out = os.path.join(cache_root, VK['DIR_PREFIX'] + VKV); os.makedirs(out, exist_ok=True)
    _g = dmsh_chain.read_stamp(out).get('game')
    if _g and _g != GAME.id: sys.exit(f'[RED] {out} holds the shader library of game {_g}, not {GAME.id}: give each game its own output directory')

    pc_of, loc = {}, {}
    if not WORKER:   # Pool.submit sends each worker the map entries for its batch, including twins
        with open(GAME.table('shader_map.tsv')) as rows:
            for ln in rows:
                c = ln.rstrip('\n').split('\t')
                if len(c) > 4 and c[0].endswith('.bin'): pc_of.setdefault(c[3], c[4]); loc.setdefault(c[3], (c[0], int(c[1])))
    PAIRS = shader_job.load_pairs(GAME, dm_dir)
    _dw = GAME.table('dual_want.tsv')   # pixel shaders a pipeline blends with output 1 as the second source
    DUAL_WANT = {l.split()[0] for l in open(_dw) if l.strip() and not l.lstrip().startswith('#')} if _dw.exists() else set()
    MESH_PRIM, MESH_SHARED = mesh_inputs(FACTS, PAIRS)
    # Translator calls at once: DMSH_VK_XLATE_J, default 1 for the library form (on the phone threads of one process made the translator slower, not faster:
    # the translator on the phone; the other J threads still validate, compress and run the Python half), J for the program form. With worker
    # interpreters (DMSH_VK_PROCS) the limit holds for the whole process: the workers share one gate (QueueGate)
    XLATE_J = max(1, int(os.environ.get('DMSH_VK_XLATE_J') or (1 if XLATE_LIB else int(os.environ.get('J', '8')))))
    XLATE_GATE = threading.Semaphore(XLATE_J)   # (a worker's is its QueueGate in vk_workers.py)
    PS_INPUTS = {}   # pixel shader key → the input locations it reads (for its vertex shaders' padding)
    TWINS = {}   # shader → the shaders of this run whose translation is the same but for their names (share_twins): run_batch writes their results with its own
    ZSTD_LEVEL = int(os.environ.get('DMSH_VK_ZSTD') or 19)   # SPIR-V of this translator compresses about 5:1 at 19 (3.5:1 at 3); a trained dictionary gained 1-7 % more and is not used
    keys = shader_job.build_keys(want, loc, PAIRS) if want and not WORKER else sorted(loc)
    NJ = int(os.environ.get('J', '8')); BATCH = max(1, int(os.environ.get('DMSH_VK_BATCH', '64')))
    STAGE_OF = {k: loc[k][0][:2] for k in keys}   # the package file's name gives the stage (shader_job.py job_for)
    ORDER = [k for k in keys if STAGE_OF[k] != 'vs'] + [k for k in keys if STAGE_OF[k] == 'vs']   # pixel shaders first: their inputs pad their vertex shaders' outputs
    RAW = zstd is None or os.environ.get('DMSH_VK_RAW') == '1'
    RES = os.environ.get('DMSH_VK_RESULTS') or os.path.join(out, 'results'); os.makedirs(RES, exist_ok=True)
    _plock = threading.Lock()
    PROGRESS = os.environ.get('DMSH_VK_PROGRESS'); DONE = [0]; TOTAL = [len(keys)]   # TOTAL: the shaders this version translates (all, less those a delta reuses)
    _stage_at = [0.0]


def stage(text, every=0.0):
    """'stage: <text>': what the step does between or inside its counted phases, which Prepare's card shows (PackService, Job.stepNote). every: at most once in that
    many seconds (a count inside a long phase); 0: always (a new phase)"""
    with _plock:
        now = time.monotonic()
        if every and now - _stage_at[0] < every: return
        _stage_at[0] = now
        print(f'stage: {text}', flush=True)


def progress(stage, add=0):
    with _plock:
        DONE[0] += add
        print(f'progress {DONE[0]} {TOTAL[0]} {stage}', flush=True)
        if PROGRESS:
            tmp = PROGRESS + '.tmp'
            with open(tmp, 'w') as f: json.dump({'done': DONE[0], 'total': TOTAL[0], 'stage': stage, 'reused': len(keys) - TOTAL[0]}, f)
            os.replace(tmp, PROGRESS)
