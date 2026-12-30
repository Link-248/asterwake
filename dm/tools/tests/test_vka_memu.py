"""Mesh draws through compute (dm/gfx/vk_android/vka_memu*.c; docs/reference/rendering.md "Mesh draws through compute"): the generated headers are what their sources give
(the helper passes' SPIR-V from memu/*.comp, the test fixtures from dm/host/tests/memu/*.spvasm; skipped without glslangValidator / spirv-as), the record words the C header and
the GLSL passes share are one set, the switches are documented, and the actual compiled SPIR-V helper passes and generated compute/vertex shaders execute with exact prefix sums,
O(1) task LUTs, dynamic binary search, coalesced vec4 SoA roundtrip, and DM_VK_MEMU_SHARE PrimitiveId output. The SPIR-V structural conversion is also checked by dm/host/tests t_android_memu."""
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
import unittest

REPO = Path(__file__).resolve().parents[3]
VKA = REPO / 'dm/gfx/vk_android'


def _u32(v):
    return v & 0xffffffff


def _s32(v):
    v &= 0xffffffff
    return v - 0x100000000 if v >= 0x80000000 else v


def _f32_to_u32(f):
    return struct.unpack('<I', struct.pack('<f', float(f)))[0]


def _u32_to_f32(u):
    return struct.unpack('<f', struct.pack('<I', u & 0xffffffff))[0]


def _parse_spv_array(header_text, name):
    m = re.search(rf'{name}\[(\d+)\]\s*=\s*\{{([^}}]+)\}}', header_text)
    if not m:
        raise KeyError(name)
    ws = [int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', m.group(2))]
    assert len(ws) == int(m.group(1))
    return ws


def _parse_abi():
    return {k: int(v) for k, v in re.findall(r'^#define (VKA_MEMU_\w+) (\d+)', (VKA / 'vka_memu_abi.h').read_text(), re.M)}


class _SpvModule:
    """Minimal SPIR-V 1.3/1.4 compute + vertex workgroup interpreter for verifying memu shaders."""
    def __init__(self, words):
        self.words = words
        self.types = {}
        self.consts = {}
        self.decs = {}       # id -> {dec: operands}
        self.mdecs = {}      # (struct_id, member) -> {dec: operands}
        self.vars = {}       # id -> (ptr_type, storage_class, init)
        self.entry = None
        self.exec_model = None
        self.local_size = (1, 1, 1)
        self.funcs = {}      # fn_id -> {'params': [...], 'blocks': {lbl: [ins...]}, 'order': [lbl...], 'locals': [...]}
        self._parse()

    def _parse(self):
        w = self.words
        i, n = 5, len(w)
        cur_fn = None
        cur_blk = None
        while i < n:
            head = w[i]
            ln, op = head >> 16, head & 0xffff
            args = w[i + 1:i + ln]
            i += ln
            if op == 15:  # OpEntryPoint
                self.exec_model = args[0]
                self.entry = args[1]
            elif op == 16 and args[1] == 17:  # OpExecutionMode LocalSize
                self.local_size = (args[2], args[3], args[4])
            elif op in (19, 20, 21, 22, 23, 28, 29, 30, 32, 33):
                self.types[args[0]] = (op, args[1:])
            elif op == 41:  # OpConstantTrue
                self.consts[args[1]] = True
            elif op == 42:  # OpConstantFalse
                self.consts[args[1]] = False
            elif op == 43:  # OpConstant
                ty = self.types[args[0]]
                val = args[2]
                if ty[0] == 22:
                    val = _u32_to_f32(val)
                self.consts[args[1]] = val
            elif op == 44:  # OpConstantComposite
                self.consts[args[1]] = tuple(self.consts[a] for a in args[2:])
            elif op == 71:  # OpDecorate
                self.decs.setdefault(args[0], {})[args[1]] = args[2:]
            elif op == 72:  # OpMemberDecorate
                self.mdecs.setdefault((args[0], args[1]), {})[args[2]] = args[3:]
            elif op == 59:  # OpVariable
                if cur_fn is None:
                    self.vars[args[1]] = (args[0], args[2], args[3] if len(args) > 3 else None)
                else:
                    cur_fn['locals'].append((args[1], args[0], args[3] if len(args) > 3 else None))
            elif op == 54:  # OpFunction
                cur_fn = {'params': [], 'blocks': {}, 'order': [], 'locals': []}
                self.funcs[args[1]] = cur_fn
                cur_blk = None
            elif op == 55:  # OpFunctionParameter
                cur_fn['params'].append(args[1])
            elif op == 248:  # OpLabel
                cur_blk = args[0]
                cur_fn['order'].append(cur_blk)
                cur_fn['blocks'][cur_blk] = []
            elif op == 56:  # OpFunctionEnd
                cur_fn = None
                cur_blk = None
            elif cur_blk is not None:
                cur_fn['blocks'][cur_blk].append((op, args))

    def _zero_of(self, ty_id):
        op, rest = self.types[ty_id]
        if op == 20:
            return False
        if op == 21:
            return 0
        if op == 22:
            return 0.0
        if op == 23:
            return tuple(self._zero_of(rest[0]) for _ in range(rest[1]))
        if op == 28:
            cnt = self.consts[rest[1]]
            return [self._zero_of(rest[0]) for _ in range(cnt)]
        if op == 30:
            return [self._zero_of(m) for m in rest]
        return 0

    def _ptr_pointee(self, ptr_ty):
        op, rest = self.types[ptr_ty]
        assert op == 32
        return rest[1]

    def _is_v4_elem(self, ptr_ty):
        ty = self._ptr_pointee(ptr_ty)
        t = self.types[ty]
        return t[0] == 23 and t[1][1] == 4

    def run_compute(self, buffers, pc=(), wg=(0, 0, 0), nwg=(1, 1, 1), sg_size=64, arena_binding=2):
        nlanes = self.local_size[0] * self.local_size[1] * self.local_size[2]
        num_sg = (nlanes + sg_size - 1) // sg_size
        wg_mem = {}
        sb_vars = {}   # var_id -> (binding, is_v4)
        pc_vars = set()
        in_builtins = {}
        for vid, (pty, sc, _) in self.vars.items():
            d = self.decs.get(vid, {})
            if sc == 4:  # Workgroup
                wg_mem[vid] = [self._zero_of(self._ptr_pointee(pty))]
            elif sc == 12:  # StorageBuffer
                bind = d[33][0]
                st_ty = self._ptr_pointee(pty)
                mem0 = self.types[st_ty][1][0]
                arr_elem = self.types[mem0][1][0]
                is_v4 = self.types[arr_elem][0] == 23 and self.types[arr_elem][1][1] == 4
                sb_vars[vid] = (bind, is_v4)
            elif sc == 9:  # PushConstant
                pc_vars.add(vid)
            elif sc == 1 and 11 in d:  # Input BuiltIn
                in_builtins[vid] = d[11][0]

        def make_lane(lid):
            priv = {}
            for vid, (pty, sc, init) in self.vars.items():
                if sc == 6:  # Private
                    priv[vid] = [self.consts[init] if init is not None else self._zero_of(self._ptr_pointee(pty))]
            fn = self.funcs[self.entry]
            loc = {vid: [self.consts[init] if init is not None else self._zero_of(self._ptr_pointee(pty))]
                   for vid, pty, init in fn['locals']}
            return {
                'lid': lid, 'fn': self.entry, 'blk': fn['order'][0], 'prev': None, 'ip': 0,
                'regs': dict(self.consts), 'priv': priv, 'loc': loc, 'stack': [],
                'done': False, 'pause': None,
                'arena_reads': 0, 'arena_writes': 0, 'arena_v4_reads': 0, 'arena_v4_writes': 0,
            }

        lanes = [make_lane(l) for l in range(nlanes)]
        stats = {'barriers': 0, 'lanes': lanes}

        def resolve_ref(lane, ptr):
            # Returns ('sb', bind, is_v4, idx) or ('pc', idx) or ('mem', container, key_path) or ('builtin', bi, idx_or_None)
            if isinstance(ptr, tuple):
                return ptr
            if ptr in sb_vars:
                b, v4 = sb_vars[ptr]
                return ('sb', b, v4, None)
            if ptr in pc_vars:
                return ('pc', None)
            if ptr in wg_mem:
                return ('mem', wg_mem[ptr], (0,))
            if ptr in lane['priv']:
                return ('mem', lane['priv'][ptr], (0,))
            if ptr in lane['loc']:
                return ('mem', lane['loc'][ptr], (0,))
            if ptr in in_builtins:
                return ('builtin', in_builtins[ptr], None)
            raise RuntimeError(f'Unknown pointer id {ptr}')

        def read_ptr(lane, ptr):
            ref = resolve_ref(lane, ptr)
            kind = ref[0]
            if kind == 'builtin':
                bi, sub = ref[1], ref[2]
                l = lane['lid']
                if bi == 26:  # WorkgroupId
                    v = wg
                elif bi == 24:  # NumWorkgroups
                    v = nwg
                elif bi == 27:  # LocalInvocationId
                    v = (l, 0, 0)
                elif bi == 29:  # LocalInvocationIndex
                    v = l
                elif bi == 36:  # SubgroupSize
                    v = sg_size
                elif bi == 38:  # NumSubgroups
                    v = num_sg
                elif bi == 40:  # SubgroupId
                    v = l // sg_size
                elif bi == 41:  # SubgroupLocalInvocationId
                    v = l % sg_size
                else:
                    raise RuntimeError(f'Unsupported BuiltIn {bi}')
                return v[sub] if sub is not None else v
            if kind == 'pc':
                idx = ref[1]
                return pc[idx] if idx is not None else tuple(pc)
            if kind == 'sb':
                bind, is_v4, idx = ref[1], ref[2], ref[3]
                buf = buffers[bind]
                if bind == arena_binding:
                    if is_v4:
                        lane['arena_v4_reads'] += 1
                    else:
                        lane['arena_reads'] += 1
                if is_v4:
                    base = idx * 4
                    return (buf[base], buf[base + 1], buf[base + 2], buf[base + 3])
                return buf[idx]
            if kind == 'mem':
                cur = ref[1]
                for k in ref[2]:
                    cur = cur[k]
                return cur
            raise RuntimeError(ref)

        def write_ptr(lane, ptr, val):
            ref = resolve_ref(lane, ptr)
            kind = ref[0]
            if kind == 'sb':
                bind, is_v4, idx = ref[1], ref[2], ref[3]
                buf = buffers[bind]
                if bind == arena_binding:
                    if is_v4:
                        lane['arena_v4_writes'] += 1
                    else:
                        lane['arena_writes'] += 1
                if is_v4:
                    base = idx * 4
                    for c in range(4):
                        buf[base + c] = _u32(val[c])
                else:
                    buf[idx] = _u32(val)
                return
            if kind == 'mem':
                cur = ref[1]
                for k in ref[2][:-1]:
                    cur = cur[k]
                cur[ref[2][-1]] = val
                return
            raise RuntimeError(ref)

        def step_lane(lane):
            regs = lane['regs']
            blk = self.funcs[lane['fn']]['blocks'][lane['blk']]
            while not lane['done'] and lane['pause'] is None:
                op, args = blk[lane['ip']]
                if op == 224:  # OpControlBarrier
                    lane['pause'] = ('barrier',)
                    return
                if op == 225:  # OpMemoryBarrier
                    lane['ip'] += 1
                    continue
                if op == 349:  # OpGroupNonUniformIAdd
                    lane['pause'] = ('sg_iadd', lane['fn'], lane['blk'], lane['ip'], args[1], args[3], _u32(regs[args[4]]))
                    return
                if op in (246, 247):  # OpLoopMerge / OpSelectionMerge
                    lane['ip'] += 1
                    continue
                if op == 245:  # OpPhi
                    val = None
                    for k in range(2, len(args), 2):
                        if args[k + 1] == lane['prev']:
                            val = regs[args[k]]
                            break
                    regs[args[1]] = val
                    lane['ip'] += 1
                    continue
                if op == 249:  # OpBranch
                    lane['prev'] = lane['blk']
                    lane['blk'] = args[0]
                    lane['ip'] = 0
                    blk = self.funcs[lane['fn']]['blocks'][lane['blk']]
                    continue
                if op == 250:  # OpBranchConditional
                    cond = regs[args[0]]
                    lane['prev'] = lane['blk']
                    lane['blk'] = args[1] if cond else args[2]
                    lane['ip'] = 0
                    blk = self.funcs[lane['fn']]['blocks'][lane['blk']]
                    continue
                if op == 253 or op == 254:  # OpReturn / OpReturnValue
                    retv = regs[args[0]] if op == 254 else None
                    if not lane['stack']:
                        lane['done'] = True
                        return
                    ret_id, pfn, pblk, pprev, pip, pregs, ploc = lane['stack'].pop()
                    lane['fn'], lane['blk'], lane['prev'], lane['ip'] = pfn, pblk, pprev, pip
                    lane['regs'], lane['loc'] = pregs, ploc
                    regs = pregs
                    if op == 254:
                        regs[ret_id] = retv
                    blk = self.funcs[lane['fn']]['blocks'][lane['blk']]
                    continue
                if op == 57:  # OpFunctionCall
                    res, callee = args[1], args[2]
                    cargs = [regs[a] if a in regs else resolve_ref(lane, a) for a in args[3:]]
                    fn = self.funcs[callee]
                    lane['stack'].append((res, lane['fn'], lane['blk'], lane['prev'], lane['ip'] + 1, lane['regs'], lane['loc']))
                    nregs = dict(self.consts)
                    for pid, aval in zip(fn['params'], cargs):
                        nregs[pid] = aval
                    nloc = {vid: [self.consts[init] if init is not None else self._zero_of(self._ptr_pointee(pty))]
                            for vid, pty, init in fn['locals']}
                    lane['fn'], lane['blk'], lane['prev'], lane['ip'] = callee, fn['order'][0], None, 0
                    lane['regs'], lane['loc'] = nregs, nloc
                    regs = nregs
                    blk = fn['blocks'][lane['blk']]
                    continue
                if op == 65:  # OpAccessChain
                    res, base = args[1], args[2]
                    idxs = [_u32(regs[a]) for a in args[3:]]
                    ref = resolve_ref(lane, regs.get(base, base))
                    if ref[0] == 'sb':
                        regs[res] = ('sb', ref[1], ref[2], idxs[-1])
                    elif ref[0] == 'pc':
                        regs[res] = ('pc', idxs[-1])
                    elif ref[0] == 'builtin':
                        regs[res] = ('builtin', ref[1], idxs[-1])
                    elif ref[0] == 'mem':
                        regs[res] = ('mem', ref[1], ref[2] + tuple(idxs))
                    else:
                        raise RuntimeError(ref)
                elif op == 61:  # OpLoad
                    regs[args[1]] = read_ptr(lane, regs.get(args[2], args[2]))
                elif op == 62:  # OpStore
                    write_ptr(lane, regs.get(args[0], args[0]), regs[args[1]])
                elif op == 80:  # OpCompositeConstruct
                    regs[args[1]] = tuple(regs[a] for a in args[2:])
                elif op == 81:  # OpCompositeExtract
                    v = regs[args[2]]
                    for c in args[3:]:
                        v = v[c]
                    regs[args[1]] = v
                elif op == 112:  # OpConvertUToF
                    regs[args[1]] = float(_u32(regs[args[2]]))
                elif op == 124:  # OpBitcast
                    dst_ty = self.types[args[0]]
                    src = regs[args[2]]
                    if dst_ty[0] == 23:
                        el_op = self.types[dst_ty[1][0]][0]
                        if el_op == 21:
                            regs[args[1]] = tuple(_f32_to_u32(x) if isinstance(x, float) else _u32(x) for x in src)
                        else:
                            regs[args[1]] = tuple(_u32_to_f32(x) if isinstance(x, int) else float(x) for x in src)
                    elif dst_ty[0] == 21:
                        regs[args[1]] = _f32_to_u32(src) if isinstance(src, float) else _u32(src)
                    elif dst_ty[0] == 22:
                        regs[args[1]] = _u32_to_f32(src) if isinstance(src, int) else float(src)
                elif op == 128:  # OpIAdd
                    regs[args[1]] = _u32(regs[args[2]] + regs[args[3]])
                elif op == 129:  # OpFAdd
                    regs[args[1]] = _u32_to_f32(_f32_to_u32(regs[args[2]] + regs[args[3]]))
                elif op == 130:  # OpISub
                    regs[args[1]] = _u32(regs[args[2]] - regs[args[3]])
                elif op == 132:  # OpIMul
                    regs[args[1]] = _u32(regs[args[2]] * regs[args[3]])
                elif op == 133:  # OpFMul
                    regs[args[1]] = _u32_to_f32(_f32_to_u32(regs[args[2]] * regs[args[3]]))
                elif op == 134:  # OpUDiv
                    a, b = _u32(regs[args[2]]), _u32(regs[args[3]])
                    regs[args[1]] = a // b if b else 0
                elif op == 137:  # OpUMod
                    a, b = _u32(regs[args[2]]), _u32(regs[args[3]])
                    regs[args[1]] = a % b if b else 0
                elif op == 151:  # OpUMulExtended
                    p = _u32(regs[args[2]]) * _u32(regs[args[3]])
                    regs[args[1]] = (_u32(p), _u32(p >> 32))
                elif op == 166:  # OpLogicalOr
                    regs[args[1]] = bool(regs[args[2]] or regs[args[3]])
                elif op == 167:  # OpLogicalAnd
                    regs[args[1]] = bool(regs[args[2]] and regs[args[3]])
                elif op == 168:  # OpLogicalNot
                    regs[args[1]] = not bool(regs[args[2]])
                elif op == 169:  # OpSelect
                    c = regs[args[2]]
                    a, b = regs[args[3]], regs[args[4]]
                    if isinstance(c, tuple):
                        regs[args[1]] = tuple(av if cv else bv for cv, av, bv in zip(c, a, b))
                    else:
                        regs[args[1]] = a if c else b
                elif op == 170:  # OpIEqual
                    regs[args[1]] = _u32(regs[args[2]]) == _u32(regs[args[3]])
                elif op == 171:  # OpINotEqual
                    regs[args[1]] = _u32(regs[args[2]]) != _u32(regs[args[3]])
                elif op == 172:  # OpUGreaterThan
                    regs[args[1]] = _u32(regs[args[2]]) > _u32(regs[args[3]])
                elif op == 174:  # OpUGreaterThanEqual
                    regs[args[1]] = _u32(regs[args[2]]) >= _u32(regs[args[3]])
                elif op == 176:  # OpULessThan
                    regs[args[1]] = _u32(regs[args[2]]) < _u32(regs[args[3]])
                elif op == 178:  # OpULessThanEqual
                    regs[args[1]] = _u32(regs[args[2]]) <= _u32(regs[args[3]])
                elif op == 194:  # OpShiftRightLogical
                    regs[args[1]] = _u32(regs[args[2]]) >> (_u32(regs[args[3]]) & 31)
                elif op == 196:  # OpShiftLeftLogical
                    regs[args[1]] = _u32(_u32(regs[args[2]]) << (_u32(regs[args[3]]) & 31))
                elif op == 197:  # OpBitwiseOr
                    regs[args[1]] = _u32(regs[args[2]]) | _u32(regs[args[3]])
                elif op == 198:  # OpBitwiseXor
                    regs[args[1]] = _u32(regs[args[2]]) ^ _u32(regs[args[3]])
                elif op == 199:  # OpBitwiseAnd
                    regs[args[1]] = _u32(regs[args[2]]) & _u32(regs[args[3]])
                elif op == 12:  # OpExtInst GLSL.std.450
                    inst = args[3]
                    a, b = _u32(regs[args[4]]), _u32(regs[args[5]])
                    if inst == 38:  # UMin
                        regs[args[1]] = a if a < b else b
                    elif inst == 41:  # UMax
                        regs[args[1]] = a if a > b else b
                    else:
                        raise RuntimeError(f'Unsupported ExtInst {inst}')
                elif op == 234:  # OpAtomicIAdd
                    p = regs.get(args[2], args[2])
                    old = _u32(read_ptr(lane, p))
                    write_ptr(lane, p, _u32(old + _u32(regs[args[5]])))
                    regs[args[1]] = old
                elif op == 239:  # OpAtomicUMax
                    p = regs.get(args[2], args[2])
                    old = _u32(read_ptr(lane, p))
                    v = _u32(regs[args[5]])
                    write_ptr(lane, p, v if v > old else old)
                    regs[args[1]] = old
                elif op == 230:  # OpAtomicCompareExchange
                    p = regs.get(args[2], args[2])
                    old = _u32(read_ptr(lane, p))
                    val, cmpv = _u32(regs[args[6]]), _u32(regs[args[7]])
                    if old == cmpv:
                        write_ptr(lane, p, val)
                    regs[args[1]] = old
                else:
                    raise RuntimeError(f'Unsupported opcode {op} args={args}')
                lane['ip'] += 1

        while any(not l['done'] for l in lanes):
            for l in lanes:
                if not l['done'] and l['pause'] is None:
                    step_lane(l)
            active = [l for l in lanes if not l['done']]
            if not active:
                break
            sg_paused = [l for l in active if l['pause'] and l['pause'][0] == 'sg_iadd']
            if sg_paused:
                groups = {}
                for l in sg_paused:
                    _, fn, blk, ip, res_id, gop, val = l['pause']
                    groups.setdefault((fn, blk, ip, l['lid'] // sg_size), []).append((l, res_id, gop, val))
                for key, members in groups.items():
                    members.sort(key=lambda x: x[0]['lid'])
                    gop = members[0][2]
                    if gop == 0:  # Reduce
                        tot = _u32(sum(m[3] for m in members))
                        for l, res_id, _, _ in members:
                            l['regs'][res_id] = tot
                            l['ip'] += 1
                            l['pause'] = None
                    elif gop == 2:  # ExclusiveScan
                        acc = 0
                        for l, res_id, _, val in members:
                            l['regs'][res_id] = acc
                            acc = _u32(acc + val)
                            l['ip'] += 1
                            l['pause'] = None
                    else:
                        raise RuntimeError(f'Unsupported GroupOperation {gop}')
                continue
            bar_paused = [l for l in active if l['pause'] == ('barrier',)]
            assert len(bar_paused) == nlanes, f'Divergent barrier: {len(bar_paused)}/{nlanes} lanes arrived'
            stats['barriers'] += 1
            for l in bar_paused:
                l['ip'] += 1
                l['pause'] = None
        return stats

    def run_vertex(self, buffers, vertex_index, arena_binding=0):
        sb_vars = {}
        out_vars = {}
        vidx_var = None
        for vid, (pty, sc, _) in self.vars.items():
            d = self.decs.get(vid, {})
            if sc == 12:
                bind = d[33][0]
                st_ty = self._ptr_pointee(pty)
                mem0 = self.types[st_ty][1][0]
                arr_elem = self.types[mem0][1][0]
                is_v4 = self.types[arr_elem][0] == 23 and self.types[arr_elem][1][1] == 4
                sb_vars[vid] = (bind, is_v4)
            elif sc == 1 and d.get(11) == (42,):  # BuiltIn VertexIndex
                vidx_var = vid
            elif sc == 3:  # Output
                if 11 in d:
                    out_vars[vid] = ('builtin', d[11][0])
                elif 30 in d:
                    out_vars[vid] = ('loc', d[30][0])
                else:
                    out_vars[vid] = ('block', self._ptr_pointee(pty))
        outputs = {}
        stats = {'arena_reads': 0, 'arena_v4_reads': 0}
        fn = self.funcs[self.entry]
        regs = dict(self.consts)
        blk = fn['order'][0]
        ip = 0
        while True:
            op, args = fn['blocks'][blk][ip]
            if op == 253:
                break
            elif op == 65:  # OpAccessChain
                res, base = args[1], args[2]
                idxs = [_u32(regs[a]) for a in args[3:]]
                if base in sb_vars:
                    b, v4 = sb_vars[base]
                    regs[res] = ('sb', b, v4, idxs[-1])
                elif base in out_vars:
                    kind, info = out_vars[base]
                    if kind == 'block':
                        bi = self.mdecs[(info, idxs[0])][11][0]
                        regs[res] = ('out', ('builtin', bi))
                    else:
                        regs[res] = ('out', (kind, info))
                else:
                    raise RuntimeError(base)
            elif op == 61:  # OpLoad
                p = regs.get(args[2], args[2])
                if p == vidx_var:
                    regs[args[1]] = _u32(vertex_index)
                elif isinstance(p, tuple) and p[0] == 'sb':
                    bind, is_v4, idx = p[1], p[2], p[3]
                    buf = buffers[bind]
                    if bind == arena_binding:
                        if is_v4:
                            stats['arena_v4_reads'] += 1
                        else:
                            stats['arena_reads'] += 1
                    if is_v4:
                        base = idx * 4
                        regs[args[1]] = (buf[base], buf[base + 1], buf[base + 2], buf[base + 3])
                    else:
                        regs[args[1]] = buf[idx]
                else:
                    raise RuntimeError(p)
            elif op == 62:  # OpStore
                p = regs.get(args[0], args[0])
                if isinstance(p, tuple) and p[0] == 'out':
                    outputs[p[1]] = regs[args[1]]
                elif p in out_vars:
                    outputs[out_vars[p]] = regs[args[1]]
                else:
                    raise RuntimeError(p)
            elif op == 124:  # OpBitcast
                dst_ty = self.types[args[0]]
                src = regs[args[2]]
                if dst_ty[0] == 23:
                    el_op = self.types[dst_ty[1][0]][0]
                    regs[args[1]] = tuple(_u32_to_f32(x) if el_op == 22 else _u32(x) for x in src)
                elif dst_ty[0] == 21:
                    regs[args[1]] = _s32(src) if dst_ty[1][1] else _u32(src)
                elif dst_ty[0] == 22:
                    regs[args[1]] = _u32_to_f32(src)
            elif op == 128:
                regs[args[1]] = _u32(regs[args[2]] + regs[args[3]])
            elif op == 132:
                regs[args[1]] = _u32(regs[args[2]] * regs[args[3]])
            elif op == 134:
                regs[args[1]] = _u32(regs[args[2]]) // _u32(regs[args[3]])
            elif op == 137:
                regs[args[1]] = _u32(regs[args[2]]) % _u32(regs[args[3]])
            elif op == 194:
                regs[args[1]] = _u32(regs[args[2]]) >> (_u32(regs[args[3]]) & 31)
            elif op == 199:
                regs[args[1]] = _u32(regs[args[2]]) & _u32(regs[args[3]])
            else:
                raise RuntimeError(f'Unsupported VS opcode {op} args={args}')
            ip += 1
        return outputs, stats


class Memu(unittest.TestCase):
    def regen(self, script, out):
        with tempfile.TemporaryDirectory() as td:
            copy = Path(td) / 'before.h'
            shutil.copy(out, copy)
            try:
                subprocess.run([sys.executable, str(script)], check=True, capture_output=True)
                self.assertEqual(out.read_text(), copy.read_text(), '%s is not what %s makes: run it and commit the header' % (out.name, script.name))
            finally:
                shutil.copy(copy, out)

    @unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs glslangValidator and spirv-val')
    def test_helper_header_current(self):
        self.regen(VKA / 'memu/spv.py', VKA / 'vka_memu_helpers_spv.h')

    @unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'needs spirv-as and spirv-val')
    def test_fixture_header_current(self):
        self.regen(REPO / 'dm/host/tests/memu/gen.py', REPO / 'dm/host/tests/memu/memu_fixtures.h')

    def test_record_words(self):
        # Every record word has its own index below the record size, and the GLSL passes use only names the header defines
        abi = _parse_abi()
        words = {k: int(v) for k, v in abi.items() if k.startswith('VKA_MEMU_R_')}
        size = int(abi['VKA_MEMU_REC_WORDS'])
        spans = {'VKA_MEMU_R_TASK_X': 3, 'VKA_MEMU_R_MESH_X': 3, 'VKA_MEMU_R_DRAW': 5, 'VKA_MEMU_R_MESH_XA': 3}
        # (the dispatch arguments Turnip loads as constants straight from the record: each at a 16-byte boundary of it, the record a multiple of 16 bytes)
        for k in ('VKA_MEMU_R_TASK_X', 'VKA_MEMU_R_MESH_XA'):
            self.assertEqual(words[k] * 4 % 16, 0, k)
        self.assertEqual(size * 4 % 16, 0)
        taken = {}
        for k, v in words.items():
            for w in range(v, v + spans.get(k, 1)):
                self.assertLess(w, size, k)
                self.assertNotIn(w, taken, '%s overlaps %s' % (k, taken.get(w)))
                taken[w] = k
        for src in (VKA / 'memu').glob('*'):
            if src.suffix in ('.comp', '.glsl'):
                for name in re.findall(r'VKA_MEMU_\w+', src.read_text()):
                    self.assertIn(name, abi, '%s uses %s' % (src.name, name))

    def test_switches_documented(self):
        env = (REPO / 'docs/env_switches.tsv').read_text()
        for name in ('DM_VK_MESH_EMU', 'DM_VK_MESH_EMU_MB', 'DM_VK_MESH_EMU_START_MB', 'DM_VK_MESH_EMU_PREDICT', 'DM_VK_MESH_EMU_COND', 'DM_VK_MESH_EMU_SOA',
                     'DM_VK_MESH_EMU_SEARCH', 'DM_VK_MESH_EMU_RESET', 'DM_VK_MESH_EMU_BATCH', 'DM_VK_MESH_OCCLUSION', 'DM_VK_MEMU_SHARE'):
            self.assertRegex(env, r'(?m)^%s\t' % name)

    def test_flags_and_control_words(self):
        # The record flags are distinct bits; the control words fit the 64-byte control buffer, distinct; bindings are distinct
        abi = _parse_abi()
        flags = [v for k, v in abi.items() if k.startswith('VKA_MEMU_F_')]
        self.assertTrue(all(f and not f & (f - 1) for f in flags), flags)
        self.assertEqual(len(flags), len(set(flags)))
        ctl = [v for k, v in abi.items() if k.startswith('VKA_MEMU_CTL_') and k != 'VKA_MEMU_CTL_BINDING']
        self.assertEqual(len(ctl), len(set(ctl)))
        self.assertTrue(all(0 <= w < 16 for w in ctl), ctl)
        binds = [abi['VKA_MEMU_CTL_BINDING'], abi['VKA_MEMU_ARENA_BINDING'], abi['VKA_MEMU_REC_BINDING'], abi['VKA_MEMU_OCC_BINDING']]
        self.assertEqual(len(set(binds)), 4)
        # Hardened mesh-emu optimizations enabled by default across all call sites; occlusion stays off
        draw = (VKA / 'vka_memu_draw.inc').read_text()
        for name in ('DM_VK_MESH_EMU_SOA', 'DM_VK_MESH_EMU_SEARCH'):
            self.assertIn('VKA_ENV("%s", 1)' % name, draw)
        self.assertIn('VKA_ENV("DM_VK_MESH_OCCLUSION", 0)', draw)
        sw = (VKA / 'vka_switches.h').read_text()
        for name in ('DM_VK_MESH_EMU_SOA', 'DM_VK_MESH_EMU_SEARCH', 'DM_VK_MEMU_SHARE'):
            self.assertRegex(sw, r'X\(%s,\s*1\b' % name)

    def test_dist_prefix_sum_and_lut(self):
        """Execute compiled SPV_MEMU_DIST and SPV_MEMU_DIST_SG SPIR-V across subgroup sizes and edge cases."""
        abi = _parse_abi()
        hdr = (VKA / 'vka_memu_helpers_spv.h').read_text()
        dist_fb = _SpvModule(_parse_spv_array(hdr, 'SPV_MEMU_DIST'))
        dist_sg = _SpvModule(_parse_spv_array(hdr, 'SPV_MEMU_DIST_SG'))

        def run_case(mod, sg_size, counts, cap=500000, flags=None, vstride=12, pstride=3, vw=12, dv=3, maxv=1):
            if flags is None:
                flags = abi['VKA_MEMU_F_TASK'] | abi['VKA_MEMU_F_INDEXED']
            nt = len(counts)
            cb = 16
            rec = [0] * abi['VKA_MEMU_REC_WORDS']
            rec[abi['VKA_MEMU_R_FLAGS']] = flags
            rec[abi['VKA_MEMU_R_NTASK']] = nt
            rec[abi['VKA_MEMU_R_COUNTS']] = cb
            rec[abi['VKA_MEMU_R_VSTRIDE']] = vstride
            rec[abi['VKA_MEMU_R_PSTRIDE']] = pstride
            rec[abi['VKA_MEMU_R_VW']] = vw
            rec[abi['VKA_MEMU_R_MAXV']] = maxv
            rec[abi['VKA_MEMU_R_DRAWV']] = dv
            rec[abi['VKA_MEMU_R_MAXG']] = 65535
            ctl = [0] * 16
            ctl[abi['VKA_MEMU_CTL_COUNTER']] = cb + max(nt, 1) + 16
            arena = [0] * (cap + 64)
            for idx, c in enumerate(counts):
                arena[cb + idx] = c
            st = mod.run_compute({0: rec, 1: ctl, 2: arena}, pc=(0, 1, cap, 0), sg_size=sg_size, arena_binding=2)
            return rec, ctl, arena, st

        def verify(mod, sg_size, counts, expect_lut=True, cap=500000, flags=None, vstride=12, pstride=3):
            rec, ctl, arena, st = run_case(mod, sg_size, counts, cap=cap, flags=flags, vstride=vstride, pstride=pstride)
            cb = rec[abi['VKA_MEMU_R_COUNTS']]
            # Verify exact exclusive prefix sums
            acc = 0
            expected_map = []
            for tid, c in enumerate(counts):
                self.assertEqual(arena[cb + tid], acc, f'prefix sum mismatch at task {tid}')
                for rel in range(c):
                    expected_map.append((tid, rel))
                acc += c
            self.assertEqual(rec[abi['VKA_MEMU_R_WANT']], acc)
            total = rec[abi['VKA_MEMU_R_TOTAL']]
            has_lut = bool(rec[abi['VKA_MEMU_R_FLAGS']] & abi['VKA_MEMU_F_LUT'])
            self.assertEqual(has_lut, expect_lut, f'LUT flag mismatch for nt={len(counts)} total={total}')
            if expect_lut:
                lut = rec[abi['VKA_MEMU_R_LUT']]
                self.assertLessEqual(lut + total, cap)
                for m in range(total):
                    packed = arena[lut + m]
                    tid, rel = expected_map[m]
                    self.assertEqual(packed & 0xffff, tid, f'LUT tid mismatch at m={m}')
                    self.assertEqual(packed >> 16, rel, f'LUT rel mismatch at m={m}')
            return rec, ctl, arena, st

        # Core correctness across all subgroup widths (4, 8, 16, 32, 64, 128) + fallback shader
        cases = [
            ([], False),
            ([7], False),
            ([0, 5], True),
            ([5, 0], True),
            ([3, 7], True),
            ([0, 3, 0, 0, 12, 0, 1], True),
            ([i % 5 for i in range(64)], True),
            ([0 if i % 7 == 0 else (i % 4) + 1 for i in range(65)], True),
            ([0 if i in (0, 63, 64, 129) else (i % 3) + 1 for i in range(130)], True),
        ]
        for counts, expect_lut in cases:
            verify(dist_fb, 64, counts, expect_lut=expect_lut)
            for sg in (4, 8, 16, 32, 64, 128):
                verify(dist_sg, sg, counts, expect_lut=expect_lut)

        # Dynamic barrier count check for 64-task chunk with LUT:
        # SPV_MEMU_DIST_SG: 1 barrier on 64/128-wide Adreno (0 in prefix sum + 1 LUT publish), 3 on 4..32-wide!
        # SPV_MEMU_DIST fallback: 8 barriers (7 ping-pong scan + 1 LUT publish, down from 14 scan barriers before)
        c64 = [(i % 3) + 1 for i in range(64)]
        _, _, _, st_fb = verify(dist_fb, 64, c64, expect_lut=True)
        self.assertEqual(st_fb['barriers'], 8)
        for sg in (64, 128):
            _, _, _, st_sg = verify(dist_sg, sg, c64, expect_lut=True)
            self.assertEqual(st_sg['barriers'], 1, f'sg_size={sg} expected 1 barrier')
        for sg in (4, 8, 16, 32):
            _, _, _, st_sg = verify(dist_sg, sg, c64, expect_lut=True)
            self.assertEqual(st_sg['barriers'], 3, f'sg_size={sg} expected 3 barriers')

        # Boundary: total == VKA_MEMU_LUT_MAX (16384 -> LUT built) vs 16385 (fallback, no LUT)
        lut_max = abi['VKA_MEMU_LUT_MAX']
        verify(dist_sg, 64, [lut_max // 2, lut_max - lut_max // 2], expect_lut=True, cap=lut_max * 20)
        verify(dist_sg, 64, [lut_max // 2, lut_max - lut_max // 2 + 1], expect_lut=False, cap=(lut_max + 10) * 20)

        # Arena truncation (total < run): clamped LUT covers exact [0..total-1]
        rec, _, _, _ = verify(dist_sg, 64, [0, 30, 50, 20], expect_lut=True, cap=1146 * 10 + 1145, vstride=768, pstride=378)
        self.assertEqual(rec[abi['VKA_MEMU_R_TOTAL']], 10)

        # alloc_opt full-arena fallback: fits mesh outputs (345 words) but not 20-word LUT -> no LUT, CTL_ASKED <= cap!
        rec, ctl, _, _ = verify(dist_sg, 64, [10, 10], expect_lut=False, cap=355, vstride=12, pstride=3)
        self.assertEqual(rec[abi['VKA_MEMU_R_TOTAL']], 20)
        self.assertLessEqual(ctl[abi['VKA_MEMU_CTL_ASKED']], 355)

        # VKA_MEMU_F_SEARCH_FULL disables LUT
        f_full = abi['VKA_MEMU_F_TASK'] | abi['VKA_MEMU_F_INDEXED'] | abi['VKA_MEMU_F_SEARCH_FULL']
        verify(dist_sg, 64, [3, 4, 5], expect_lut=False, flags=f_full)
        verify(dist_fb, 64, [3, 4, 5], expect_lut=False, flags=f_full)

        # nt > 65536 disables 16-bit LUT packing cleanly without truncation
        sparse = [0] * 65537
        sparse[0] = 2
        sparse[65536] = 3
        rec, _, _, _ = run_case(dist_sg, 64, sparse, cap=100000)
        self.assertEqual(rec[abi['VKA_MEMU_R_TOTAL']], 5)
        self.assertFalse(rec[abi['VKA_MEMU_R_FLAGS']] & abi['VKA_MEMU_F_LUT'])

    @unittest.skipUnless(shutil.which('clang'), 'needs clang to compile vka_memu_spv.c')
    def test_cs_vs_roundtrip_and_task_lookup(self):
        """End-to-end execution of SPV_MEMU_DIST_SG -> vka_memu_cs -> vka_memu_vs:
        verifies O(1) LUT (1 read), nt=1 (0 reads), dynamic ceil(log2(nt)) binary search,
        VKA_MEMU_F_SEARCH_FULL (18 reads), AoS vs coalesced vec4 SoA bit-exact vertex pulling,
        and DM_VK_MEMU_SHARE=1 shared vs expanded PrimitiveId output."""
        abi = _parse_abi()
        hdr = (VKA / 'vka_memu_helpers_spv.h').read_text()
        dist_sg = _SpvModule(_parse_spv_array(hdr, 'SPV_MEMU_DIST_SG'))
        gen_c = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dm/gfx/vk_android/vka_memu_spv.h"
#include "dm/host/tests/memu/memu_fixtures.h"
static void dump(const char *p, const uint32_t *w, size_t n) {
    FILE *f = fopen(p, "wb"); if (!f) exit(2); fwrite(w, 4, n, f); fclose(f);
}
static size_t with_pid(uint32_t *w, const uint32_t *src, size_t n) {
    uint32_t id = src[3], ptr = id + 1, arr = id + 2, elem = id + 3, val = id + 4, sint = id + 5, count = 0, lane = 0, next = 0;
    size_t j = 5; memcpy(w, src, 20); w[3] = id + 7;
    #define ADD(op, ...) do { uint32_t a[] = {op, __VA_ARGS__}; a[0] |= (sizeof a / 4) << 16; memcpy(w + j, a, sizeof a); j += sizeof a / 4; } while (0)
    for (size_t i = 5; i < n; i += src[i] >> 16) {
        const uint32_t *p = src + i; uint32_t op = p[0] & 0xffff, len = p[0] >> 16;
        if (op == 21 && p[3]) sint = p[1];
        if (op == 43 && p[3] == 126) count = p[2];
        if (op == 128 && !next) next = p[2];
        if (op == 61 && !lane) lane = p[2];
        if (op == 19) { ADD(71, id, 11, 7); ADD(71, id, 5271); }
        if (op == 54) { ADD(28, arr, sint, count); ADD(32, ptr, 3, arr); ADD(32, elem, 3, sint); ADD(59, ptr, id, 3); }
        if (op == 253) { ADD(65, elem, val, id, lane); ADD(124, sint, id + 6, next); ADD(62, val, id + 6); }
        memcpy(w + j, p, len * 4);
        if (op == 15) { w[j] += 1u << 16; w[j + len++] = id; }
        j += len;
    }
    #undef ADD
    return j;
}
int main(int argc, char **argv) {
    char err[256]; vka_memu_layout L; size_t n;
    setenv("DM_VK_MESH_PAYLOAD_DIRECT", "1", 1);
    setenv("DM_VK_MEMU_TASK_GUARD", "1", 1);
    vka_memu_layout_of(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, &L, err, sizeof err);
    uint32_t *cs0 = vka_memu_cs(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, 0, &n, err, sizeof err); dump(argv[1], cs0, n); free(cs0);
    uint32_t *cs1 = vka_memu_cs(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, 1, &n, err, sizeof err); dump(argv[2], cs1, n); free(cs1);
    uint32_t *vs0 = vka_memu_vs(&L, 0, &n, err, sizeof err); dump(argv[3], vs0, n); free(vs0);
    uint32_t *vs1 = vka_memu_vs(&L, 1, &n, err, sizeof err); dump(argv[4], vs1, n); free(vs1);
    uint32_t mesh[sizeof MEMU_MESH_TRI / 4 + 40]; size_t m = with_pid(mesh, MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4);
    vka_memu_share = 1;
    vka_memu_layout_of(mesh, m, &L, err, sizeof err);
    uint32_t *cs_id = vka_memu_cs(mesh, m, 1, &n, err, sizeof err); dump(argv[5], cs_id, n); free(cs_id);
    uint32_t *vs_id0 = vka_memu_vs(&L, 1, &n, err, sizeof err); dump(argv[6], vs_id0, n); free(vs_id0);
    uint32_t *vs_id1 = vka_memu_vs(&L, 1 | VKA_MEMU_VS_IDS, &n, err, sizeof err); dump(argv[7], vs_id1, n); free(vs_id1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / 'gen.c'
            exe = Path(td) / 'gen'
            cpath.write_text(gen_c)
            subprocess.run(['clang', '-O1', '-I', str(REPO), str(cpath), str(VKA / 'vka_memu_spv.c'),
                            str(VKA / 'vka_spvpatch.c'), '-o', str(exe)], check=True)
            names = ('cs0.spv', 'cs1.spv', 'vs0.spv', 'vs1.spv', 'cs_id.spv', 'vs_id0.spv', 'vs_id1.spv')
            paths = [Path(td) / nm for nm in names]
            subprocess.run([str(exe)] + [str(p) for p in paths], check=True)
            if shutil.which('spirv-val'):
                for p in paths:
                    subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(p)], check=True)
            mods = {}
            for nm, p in zip(names, paths):
                b = p.read_bytes()
                mods[nm] = _SpvModule(struct.unpack('<%dI' % (len(b) // 4), b))

        ab, rb, cb_b = abi['VKA_MEMU_ARENA_BINDING'], abi['VKA_MEMU_REC_BINDING'], abi['VKA_MEMU_CTL_BINDING']

        def run_tri_mesh(cs_mod, vs_mod, counts, flat, force_flags=0, vstride=64 * 12, pstride=126 * 3, use_dist=True):
            nt = len(counts)
            pl_off = 16
            wt = 8
            cnt_off = pl_off + max(nt, 1) * wt
            rec = [0] * abi['VKA_MEMU_REC_WORDS']
            rec[abi['VKA_MEMU_R_FLAGS']] = abi['VKA_MEMU_F_TASK'] | abi['VKA_MEMU_F_INDEXED'] | force_flags
            rec[abi['VKA_MEMU_R_NTASK']] = nt
            rec[abi['VKA_MEMU_R_COUNTS']] = cnt_off
            rec[abi['VKA_MEMU_R_PAYLOAD']] = pl_off
            rec[abi['VKA_MEMU_R_WT']] = wt
            rec[abi['VKA_MEMU_R_VSTRIDE']] = vstride
            rec[abi['VKA_MEMU_R_PSTRIDE']] = pstride
            rec[abi['VKA_MEMU_R_VW']] = 12
            rec[abi['VKA_MEMU_R_MAXV']] = 64
            rec[abi['VKA_MEMU_R_DRAWV']] = 378
            rec[abi['VKA_MEMU_R_MAXG']] = 65535
            cap = cnt_off + max(nt, 1) + max(sum(counts), 1) * (vstride + pstride) + 4096
            ctl = [0] * 16
            ctl[abi['VKA_MEMU_CTL_COUNTER']] = cnt_off + max(nt, 1) + 16
            arena = [0] * (cap + 64)
            # Populate unique per-task payloads: payload[tid][1] = 1000 + tid, payload[tid][2] = 32 (active primitives)
            for tid in range(nt):
                arena[cnt_off + tid] = counts[tid]
                arena[pl_off + tid * wt + 1] = 1000 + tid
                arena[pl_off + tid * wt + 2] = 32
            if use_dist:
                dist_sg.run_compute({0: rec, 1: ctl, 2: arena}, pc=(0, 1, cap, 0), sg_size=64, arena_binding=2)
            else:
                acc = 0
                for tid, c in enumerate(counts):
                    arena[cnt_off + tid] = acc
                    acc += c
                rec[abi['VKA_MEMU_R_TOTAL']] = acc
                rec[abi['VKA_MEMU_R_VBASE']] = ((cnt_off + nt + 12) // 12) * 12
                rec[abi['VKA_MEMU_R_PBASE']] = rec[abi['VKA_MEMU_R_VBASE']] + max(acc, 1) * vstride
            # Run mesh workgroup `flat`
            st = cs_mod.run_compute({ab: arena, rb: rec, cb_b: ctl}, pc=(0,), wg=(flat, 0, 0), nwg=(max(rec[abi['VKA_MEMU_R_TOTAL']], 1), 1, 1), arena_binding=ab)
            return rec, arena, st

        # 1. Compare AoS (cs0+vs0) and coalesced vec4 SoA (cs1+vs1) with O(1) LUT fast path
        counts = [0, 3, 0, 5, 2]
        rec0, arena0, st0 = run_tri_mesh(mods['cs0.spv'], mods['vs0.spv'], counts, flat=4)
        rec1, arena1, st1 = run_tri_mesh(mods['cs1.spv'], mods['vs1.spv'], counts, flat=4)
        self.assertTrue(rec1[abi['VKA_MEMU_R_FLAGS']] & abi['VKA_MEMU_F_LUT'])
        # Task lookup with O(1) LUT: 1 arena scalar read + 2 direct payload scalar reads = 3 scalar arena reads per lane!
        self.assertEqual(st1['lanes'][0]['arena_reads'], 3)
        self.assertEqual(st1['lanes'][0]['arena_v4_writes'], 2)  # Position + loc 0 written as 128-bit uvec4!
        # flat=4 -> task 3 (starts at 3), own = 1
        pb0 = rec0[abi['VKA_MEMU_R_PBASE']] + 4 * 378
        pb1 = rec1[abi['VKA_MEMU_R_PBASE']] + 4 * 378
        for lane in range(32):
            idx0 = arena0[pb0 + lane * 3]
            idx1 = arena1[pb1 + lane * 3]
            out0, vs_st0 = mods['vs0.spv'].run_vertex({ab: arena0}, idx0, arena_binding=ab)
            out1, vs_st1 = mods['vs1.spv'].run_vertex({ab: arena1}, idx1, arena_binding=ab)
            # Indexed VS pulls 3 uvec4 attributes (Position, loc 0, loc 2) with ZERO scalar arena loads!
            self.assertEqual(vs_st1['arena_v4_reads'], 3)
            self.assertEqual(vs_st1['arena_reads'], 0)
            self.assertEqual(out0[('builtin', 0)], out1[('builtin', 0)])
            self.assertEqual(out0[('loc', 0)], out1[('loc', 0)])
            self.assertEqual(out0[('loc', 2)], out1[('loc', 2)])
            # Exact expected values: Position = (own, float(1000 + tid), lane, 1.0), loc 0 = Position, loc 2[lane & 3] = own
            self.assertEqual(out1[('builtin', 0)], (1.0, 1003.0, float(lane), 1.0))
            self.assertEqual(out1[('loc', 0)], (1.0, 1003.0, float(lane), 1.0))
            self.assertEqual(out1[('loc', 2)][lane & 3], 1.0)

        # 2. Task lookup read counts across nt=1 (0 reads), dynamic binary search (ceil(log2(nt))+1), and SEARCH_FULL (18)
        # (total scalar arena reads in mesh_tri = lookup_reads + 2 direct payload reads)
        _, _, st_n1 = run_tri_mesh(mods['cs1.spv'], mods['vs1.spv'], [4], flat=2)
        self.assertEqual(st_n1['lanes'][0]['arena_reads'], 0 + 2)
        for nt in (2, 3, 5, 7, 16, 63, 64, 65, 130):
            cts = [0 if i % 4 == 0 else (i % 3) + 1 for i in range(nt)]
            if sum(cts) == 0:
                cts[-1] = 1
            tot = sum(cts)
            # Build expected (tid, own) map and test first, middle, and last flat workgroup without LUT
            exp = [(tid, rel) for tid, c in enumerate(cts) for rel in range(c)]
            for flat in sorted({0, tot // 2, tot - 1}):
                rec_bs, arena_bs, st_bs = run_tri_mesh(mods['cs1.spv'], mods['vs1.spv'], cts, flat=flat, use_dist=False)
                steps = math.ceil(math.log2(nt))
                self.assertEqual(st_bs['lanes'][0]['arena_reads'], (steps + 1) + 2, f'nt={nt} flat={flat}')
                idx = arena_bs[rec_bs[abi['VKA_MEMU_R_PBASE']] + flat * 378]
                out, _ = mods['vs1.spv'].run_vertex({ab: arena_bs}, idx, arena_binding=ab)
                want_tid, want_own = exp[flat]
                self.assertEqual(out[('builtin', 0)][0], float(want_own), f'nt={nt} flat={flat} own')
                self.assertEqual(out[('builtin', 0)][1], float(1000 + want_tid), f'nt={nt} flat={flat} tid')
        # VKA_MEMU_F_SEARCH_FULL -> 17 + 1 = 18 lookup reads + 2 payload reads = 20
        _, _, st_full = run_tri_mesh(mods['cs1.spv'], mods['vs1.spv'], [0, 3, 0, 5, 2], flat=4, force_flags=abi['VKA_MEMU_F_SEARCH_FULL'])
        self.assertEqual(st_full['lanes'][0]['arena_reads'], 18 + 2)

        # 3. DM_VK_MEMU_SHARE=1 with PrimitiveId (SoA): shared indexed VS (vs_id0) vs expanded flat PrimitiveId VS (vs_id1)
        rec_id, arena_id, _ = run_tri_mesh(mods['cs_id.spv'], mods['vs_id0.spv'], [2, 3], flat=1,
                                           force_flags=abi['VKA_MEMU_F_IDS'], vstride=75 * 12, pstride=378)
        pbase = rec_id[abi['VKA_MEMU_R_PBASE']]
        for lane in range(32):
            idx = arena_id[pbase + 378 + lane * 3]
            out_shared, st_sh = mods['vs_id0.spv'].run_vertex({ab: arena_id}, idx, arena_binding=ab)
            # Expanded IDS VS reads VertexIndex = arena word of corner index (firstVertex = pbase)
            out_exp, _ = mods['vs_id1.spv'].run_vertex({ab: arena_id}, pbase + 378 + lane * 3, arena_binding=ab)
            self.assertEqual(st_sh['arena_v4_reads'], 3)
            self.assertEqual(st_sh['arena_reads'], 0)
            self.assertEqual(out_shared[('builtin', 0)], out_exp[('builtin', 0)])
            self.assertEqual(out_shared[('loc', 0)], out_exp[('loc', 0)])
            self.assertEqual(out_shared[('loc', 2)], out_exp[('loc', 2)])
            self.assertNotIn(('loc', 1), out_shared)
            self.assertEqual(out_exp[('loc', 1)], lane + 1)  # PrimitiveId[lane] = lane + 1


if __name__ == '__main__':
    unittest.main()
