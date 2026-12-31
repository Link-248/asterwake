"""Build translation jobs and share a single translation among identical programs."""
import hashlib, json, os, re, shutil, struct, tempfile
import dmsh_abi as abi, dmsh_ampere, shader_job
from shader_library import VK
from vk_finish import bind_finish, fin
from vk_results import sync_results, write_result
from vk_state import ANSWERS, progress, stage
from vk_tools import bind_tools, translate


def bind_batch(work, read_record, should_stop, gate):
    global BATCH, DUAL_WANT, FACTS, MESH_PRIM, MESH_SHARED, PAIRS, PS_INPUTS, STAGE_OF, TWINS, loc, pc_of
    from vk_state import BATCH, DUAL_WANT, FACTS, MESH_PRIM, MESH_SHARED, PAIRS, PS_INPUTS, STAGE_OF, TWINS, loc, pc_of
    global w, _rec, stopped
    w, _rec, stopped = work, read_record, should_stop
    from vk_state import VALIDATE, XLATE, XLATE_LIB
    bind_tools(VALIDATE, XLATE, XLATE_LIB, gate)
    bind_finish(read_record)


def fold_push_offsets(code, c1, layout):
    """NVN2 compute: an address loaded from a push block plus a MOV from the shader's own constants.
    GlobalToStorage can pick c1 as the base instead of c24 on Vulkan. By SPIR-V time the high word is gone,
    and both the slot and the aligned base it subtracts are wrong. Fold the immutable offset in the translator
    input only. Keep the original record, key, c1 segment and instruction positions."""
    if len(layout) < 8 or len(code) % 16: return code
    first, second = layout[4], layout[7]
    if not (0 <= first <= abi.PUSH_SIZE and 0 <= second <= abi.PUSH_SIZE): return code
    if max(first, second) < 8: return code
    block1 = 0x10 + ((first + 15) & ~15)
    out = None
    for at in range(32, len(code), 16):
        # InstEmitAmpereMem.AGlobalAddress: uniform LDG / STG, UR.64 + a single Ra, no descriptor.
        op, hi = struct.unpack_from('<QQ', code, at)
        if op & 0xffff not in (0x7981, 0x7986) or hi & 0x0c001100 != 0x08000100: continue
        ur = (op >> 32 if op & 0xfff == 0x981 else hi) & 63
        ra = (op >> 24) & 255
        if ur >= 62 or ur & 1 or ra == 255: continue
        # The address producers can straddle a store's payload MOV from c0. Skip only that
        # independent write, never a write to Ra, a predicated instruction or a control transfer.
        u, mov = at - 32, at - 16
        data = (op >> 32) & 255
        if at >= 48 and op & 0xffff == 0x7986 and data != ra:
            for pos in (mov, u):
                word, ctrl = struct.unpack_from('<QQ', code, pos)
                if word & 0xffffff == 0x7a02 | (data << 16) and not (word >> 54 & 31 or ctrl & (1 << 27)):
                    if pos == mov: mov = u
                    u -= 16
                    break
        if code[u:u+2] == b'\x02\x7a': u, mov = mov, u
        load, lh = struct.unpack_from('<QQ', code, u)
        src, sh = struct.unpack_from('<QQ', code, mov)
        if load & 0x3fffff != 0x7ab9 | (ur << 16) or lh & 0x08000e00 != 0xa00 or (load >> 54) & 31: continue
        addr = (load >> 38) & 0xffff
        if addr & 7 or not (0x10 <= addr <= 0x10 + first - 8 or block1 <= addr <= block1 + second - 8): continue
        if src & 0xffffff != 0x7a02 | (ra << 16) or sh & (1 << 27) or (src >> 54) & 31 != 1: continue
        off = (src >> 38) & 0xffff
        # Only 8-byte-aligned words are candidates for the buffer base. Leave raw pool accesses alone.
        if off & 7 or off + 4 > len(c1): continue
        # MOV Ra, c[1][off] -> MOV Ra, imm32. Preserve the scheduling word.
        if out is None: out = bytearray(code)
        struct.pack_into('<H', out, mov, 0x7802)
        out[mov+4:mov+8] = c1[off:off+4]
    return code if out is None else out


def twin_sig(key):
    """What key's result is made from: its translation job (job_for) without its name, its code and, for a vertex shader, the outputs finish() pads. None for a shader that
    is always translated itself: the stages and tables whose steps look a shader up by its key (finish: domain and mesh programs, a mesh program's pixel shaders, DUAL_WANT)"""
    stage = STAGE_OF[key]
    if stage not in ('vs', 'ps', 'gs', 'cs') or key in DUAL_WANT or key in MESH_PRIM or key in MESH_SHARED: return None
    job, _ = shader_job.job_for(key, loc[key][0], _rec(*loc[key]), w, FACTS)
    with open(job['code'], 'rb') as f: code = f.read()
    os.unlink(job['code'])
    pads = sorted(set().union(*[PS_INPUTS.get(p, ()) for p in PAIRS.get(key, ())])) if stage == 'vs' else None
    return hashlib.sha256(json.dumps([{**job, 'key': '', 'code': ''}, pads], sort_keys=True).encode() + code).digest()


def share_twins(ks):
    """The shaders of ks to translate: one of each group of twins, the others in TWINS under it. Metroid Prime 4's material packs name 267,893 shaders of 77,226 programs"""
    first, out, n = {}, [], 0
    for i, k in enumerate(ks, 1):
        stage(f'looking for shaders that are the same: {i:,} of {len(ks):,}', 0.5)
        sig = twin_sig(k)
        f = first.setdefault(sig, k) if sig else k
        if f == k: out.append(k)
        else: TWINS.setdefault(f, []).append(k); n += 1
    if n: print(f'{n} of {len(ks)} shaders are the same programs under other names: translated once', flush=True)
    return out


def with_twins(batch): return len(batch) + sum(len(TWINS.get(k, ())) for k in batch)


def write_twins(key, r):
    """The result r (fin: status ok) of key written for its twins too, not yet on storage → [(temporary file, twin)] for sync_results"""
    refl, modules = r; out = []
    for t in TWINS.get(key, ()):
        name, k = loc[t]
        if key in PS_INPUTS: PS_INPUTS[t] = PS_INPUTS[key]
        out.append((write_result(t, 'ok', '', ({**refl, 'key': t, 'source': f'{name}#{k}', 'pc_paired': pc_of[t]}, modules),
                                 PS_INPUTS.get(t) if STAGE_OF[t] != 'vs' else None, sync=False), t))
    return out


def check_storage(folder):
    """The translator lost a module and the reason too: full storage takes neither. The error of a small write names it now, not after every other shader was lost the same way"""
    with open(os.path.join(folder, 'probe'), 'wb') as f:
        f.write(bytes(1 << 20)); f.flush(); os.fsync(f.fileno())


def run_batch(batch, count=True):
    """Translate a batch of shaders in one translator call, finish each (fin) and write its result file and its twins' (count: they are in the progress's total)"""
    bd = tempfile.mkdtemp(prefix='b_', dir=w); jobs, c1s = {}, {}
    for key in batch:
        name, k = loc[key]
        record = _rec(name, k)
        job, c1 = shader_job.job_for(key, name, record, bd, FACTS)
        if job.get('nvn2_cs') and c1 and b'\xb9\x7a' in record and b'\x02\x7a' in record:
            # Use job_for's instruction range. Only an actual fold rewrites the temporary translator input.
            ci = record.find(struct.pack('<I', dmsh_ampere.CTL_MAGIC))
            code = record[0x38:min(ci, 0x38 + dmsh_ampere.inst_len(record[ci:]))]
            folded = fold_push_offsets(code, c1, job['nvn2_cs'])
            if folded is not code:
                with open(job['code'], 'wb') as f: f.write(folded)
        job.update(ANSWERS)
        if STAGE_OF[key] == 'ms': job['gl_depth_spec'] = VK['SPEC_GL_DEPTH']
        jobs[key], c1s[key] = job, c1
    r = translate([jobs[k] for k in batch], bd, batch[0])
    xerr = {}
    for ln in r.stderr.splitlines():
        mm = re.match(r'\[RED\] (\w+): (.*)', ln)
        if mm: xerr.setdefault(mm.group(1), mm.group(2)[:160])
    if r.returncode not in (0, 1):   # the translator itself failed (killed, crashed): nothing of this batch is a result
        shutil.rmtree(bd, ignore_errors=True)
        raise RuntimeError(f'translator exit code {r.returncode} on {len(batch)} shaders from {batch[0]}: ' + (r.stderr.strip().splitlines() or [''])[-1][:200])
    shared, alone, lost = [], [], False
    for key in batch:
        if stopped(): break   # a worker told to stop (Pool.close): the shaders left have no result, a rerun translates them
        res = fin(key, bd, jobs[key], c1s[key], xerr)
        if res[1] == 'translation failed' and key not in xerr: lost = True; continue   # neither a module nor the translator's reason: not a result (a rerun translates it again)
        write_result(key, *res[1:], PS_INPUTS.get(key) if STAGE_OF[key] != 'vs' else None,
                     arch={None: 'Maxwell', 'sm86': 'Ampere'}.get(jobs[key].get('arch'), '?') if res[1] != 'ok' else None)
        if res[1] == 'ok': shared += write_twins(key, res[3])
        else: alone += TWINS.get(key, ())   # a failure names its shader: each has its own
    sync_results(shared)
    try:
        if lost: check_storage(bd)
    finally: shutil.rmtree(bd, ignore_errors=True)
    for i in range(0, len(alone), BATCH):
        if stopped(): break
        run_batch(alone[i:i + BATCH], False)
    if count: progress('translate', with_twins(batch))
