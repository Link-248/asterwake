#!/usr/bin/env python3
"""Compare arm32_xlate's code with an independent ARM model (Unicorn) on random instructions.

Needs unicorn and capstone, so it is run by hand and is not part of the unit tests:
  python3 runtime/tests/arm32_diff.py [--cases 20000] [--seed 1] [--special] [--thumb] [--list missing.tsv]
Prints, per instruction name: agreed, different, no rule (the translator falls back) and faults, with one example each.
--thumb: the Thumb encodings, some behind an IT. --special fills the vector registers with zeros, denormals, infinities and NaNs too.
"""
import argparse, collections, ctypes, os, pathlib, random, re, signal, struct, subprocess, sys, tempfile
INCLUDES = [f'-I{pathlib.Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

CRASHES = (signal.SIGILL, signal.SIGTRAP, signal.SIGABRT, signal.SIGBUS, signal.SIGSEGV)
WORD_FILE = 'ARM32_DIFF_WORD'   # set in the child: where it notes the instruction it is running


def in_child():
    """The model may crash: run everything in a child that ends quietly with the signal as its exit code, and name the instruction."""
    with tempfile.NamedTemporaryFile() as f:
        rc = subprocess.run([sys.executable, *sys.argv], env={**os.environ, WORD_FILE: f.name}).returncode
        if rc in CRASHES or rc < 0: print(f'CRASH: signal {abs(rc)} at instruction {f.read().decode() or "none yet"}; no result from this run')
    return rc


if __name__ == '__main__':
    if WORD_FILE not in os.environ: sys.exit(in_child())
    libc = ctypes.CDLL(None); libc.signal.argtypes = [ctypes.c_int, ctypes.c_void_p]
    for number in CRASHES: libc.signal(number, ctypes.cast(libc._exit, ctypes.c_void_p))

import capstone
import unicorn as uc
from unicorn import arm_const as ua

REPO = pathlib.Path(__file__).resolve().parents[2]
TEXT, DATA, SIZE, WINDOW = 0x00400000, 0x20000000, 0x00100000, 0x4000
SENTINEL = 0x08FFFFFC
THUMB_LDR_PC = b'\xdf\xf8\x00\xf0'  # ldr.w pc, [pc]
LDR_PC = 0xE51FF004  # ldr pc, [pc, #-4]: leaves r14 to the tested instruction
SKIP = ('b', 'bl', 'blx', 'bx', 'bxj', 'svc', 'udf', 'bkpt', 'hvc', 'smc', 'hlt', 'cps', 'cpsie', 'cpsid', 'rfe', 'srs', 'setend', 'mcr', 'mrc', 'mcrr', 'mrrc',
        'mcr2', 'mrc2', 'mcrr2', 'mrrc2', 'cdp', 'cdp2', 'ldc', 'stc', 'ldc2', 'stc2', 'ldcl', 'stcl', 'ldc2l', 'stc2l', 'eret', 'mrs', 'msr', 'vmrs', 'vmsr',
        'ldrex', 'ldrexb', 'ldrexh', 'ldrexd', 'strex', 'strexb', 'strexh', 'strexd', 'ldaex', 'ldaexb', 'ldaexh', 'ldaexd', 'stlex', 'stlexb', 'stlexh', 'stlexd',
        'wfe', 'wfi', 'sev', 'sevl', 'yield', 'hint', 'dbg', 'esb', 'csdb')
CONDS = ('eq', 'ne', 'hs', 'lo', 'mi', 'pl', 'vs', 'vc', 'hi', 'ls', 'ge', 'lt', 'gt', 'le')


class Ctx(ctypes.Structure):   # runtime/guest/arm32.h arm32_ctx_t
    _fields_ = [('r', ctypes.c_uint32 * 16), ('nzcv', ctypes.c_uint32), ('q_ge', ctypes.c_uint32), ('fpscr_nzcv', ctypes.c_uint32), ('fpscr', ctypes.c_uint32),
                ('tls32', ctypes.c_uint32), ('tpidrurw', ctypes.c_uint32), ('pad0', ctypes.c_uint32 * 2), ('v', ctypes.c_uint8 * 256), ('ptrs', ctypes.c_uint64 * 8)]


def build(tmp):
    subprocess.run(['clang', '-O2', '-w', *INCLUDES, '-I', REPO / 'runtime', '-o', tmp / 'xlate', REPO / 'prepare/rewrite/arm32_xlate.c'], check=True)
    subprocess.run(['clang', '-O1', '-w', '-shared', '-o', tmp / 'run.dylib', REPO / 'runtime/tests/arm32_diff.c', REPO / 'runtime/guest/arm32_entry.S', '-I', REPO / 'runtime'], check=True)
    lib = ctypes.CDLL(str(tmp / 'run.dylib'))
    lib.diff_init.restype = ctypes.c_void_p
    lib.diff_load.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_uint32]
    lib.diff_run.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    return lib


def words(rng, md, plain):   # random words that decode to a plain instruction which does not write PC
    while True:
        cond = 0xF if not plain and rng.random() < .3 else 0xE if rng.random() < .75 else rng.randrange(14)
        w = cond << 28 | rng.getrandbits(28)
        if not plain and rng.random() < .35: w = w & 0xF0FFFFFF | 0x0E000000 if cond != 0xF else 0xF2000000 | w & 0x01FFFFFF   # floating point and vectors
        ins = next(md.disasm(struct.pack('<I', w), 0), None)
        if ins is None: continue
        name = ins.mnemonic.split('.')[0]
        if plain and name[0] == 'v': continue
        if name == 'ldrd' and (' ' + ins.op_str.split('[')[1].split(',')[0].strip(']!') + ',') in ' ' + ins.op_str.split('[')[0]: continue    # loads its own address
        if name in LATER or re.search(r'fpinst|mvfr|fpexc|fpscr|fpsid|d(29|30|31)\S*, d[0-4]\b|#0xfffffff', ins.op_str): continue   # newer than ARMv8.0; registers behind d31
        if name.startswith(('st', 'vst')) and '[pc' in ins.op_str: continue  # would overwrite the code under test
        if name in SKIP or any(name == s + c for s in SKIP for c in CONDS): continue
        if ins.op_str.startswith('pc') or 'pc' in ins.op_str.replace('[pc', '') or name.startswith(('ldm', 'stm', 'pop', 'push')) and w >> 15 & 1: continue
        yield w, ins.mnemonic, ins.op_str

def thumb_words(rng, md, plain):   # (bytes up to the end of the instruction, name, operands): behind an IT, at an even or an odd halfword
    while True:
        a = rng.getrandbits(16)
        if rng.random() < .7: a = a & 0x1FFF | 0xE000 | rng.choice((0x0800, 0x1000, 0x1800))
        if not plain and rng.random() < .4: a = rng.choice((0xEE00 | a & 0xFF, 0xEF00 | a & 0x10FF, 0xF900 | a & 0xEF, 0xED00 | a & 0xFF, 0xFE00 | a & 0xFF))
        code = struct.pack('<H', a) + (rng.randbytes(2) if a >> 11 >= 29 else b'')
        if a >> 8 in (0xFA,) and rng.random() < .8: code = code[:3] + bytes([code[3] | 0xF0])
        ins = next(md.disasm(code, 0), None)
        if ins is None or ins.size != len(code): continue
        name = ins.mnemonic.split('.')[0]; ops = ins.op_str; regs = ops.split('[')[0].replace(' ', '').rstrip(',').split(',')
        if plain and name[0] == 'v' or name in LATER | {'cbz', 'cbnz', 'tbb', 'tbh', 'it', 'nop', 'tt', 'ttt', 'tta', 'ttat', 'sg'} or name.startswith('it') or name in SKIP or any(name == s + c for s in SKIP for c in CONDS): continue
        if re.search(r'fpinst|mvfr|fpexc|fpscr|fpsid|d(29|30|31)\S*, d[0-4]\b|#0xfffffff', ops): continue
        if name.startswith(('st', 'vst')) and '[pc' in ops or re.match(r'vld\d', name) and '[pc' in ops or 'pc' in ops.replace('[pc', '').replace(', pc', '' if name in ('add', 'adr') and len(code) == 2 else ', pc'): continue
        if name.startswith(('ldm', 'stm', 'pop', 'push')) and ('pc' in ops or '!' in ops and re.search(r'\b' + ops.split('!')[0].strip() + r'\b', ops.split('!')[1])): continue
        if name in ('vtrn', 'vzip', 'vuzp') and regs[0] == regs[1]: continue   # undefined
        base = re.search(r'\[(\w+)', ops)
        if base and (']!' in ops or '], ' in ops) and base[1] in regs or name == 'ldrd' and regs[0] == regs[1]: continue   # undefined
        lead = b''
        if not name.startswith(('crc', 'bkpt')) and code[1] not in (0xEF, 0xFF, 0xFE, 0xFC, 0xFD, 0xF9) and rng.random() < .25:
            c = rng.randrange(14); lead = struct.pack('<H', 0xBF08 | c << 4)
        elif rng.random() < .5: lead = b'\x00\xbf'
        yield lead + code, name, ops

LATER = {'vqrdmlah', 'vqrdmlsh', 'vcadd', 'vcmla', 'vsdot', 'vudot', 'vjcvt', 'vfmal', 'vfmsl'}


def state(rng, special):
    r = [DATA + WINDOW // 2 + (rng.getrandbits(7) << 4) if (k := rng.random()) < .5 else rng.randrange(64) if k < .75 else rng.getrandbits(32) if k < .95
         else rng.choice((0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF)) for _ in range(15)]
    r[13] = DATA + WINDOW // 2
    odd = (0, 0x80000000, 1, 0x807FFFFF, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7F800001, 0xFFC12345)
    v = b''
    for _ in range(16):
        kind = rng.randrange(4 + 2 * special)
        if kind == 0: v += rng.randbytes(16) if special else bytes(b & 0x3F for b in rng.randbytes(16))
        elif kind == 1: v += struct.pack('<4f', *(rng.uniform(-1000, 1000) for _ in range(4)))
        elif kind == 2: v += struct.pack('<2d', *(rng.uniform(-1000, 1000) for _ in range(2)))
        elif kind == 3: v += struct.pack('<4i', *(rng.randrange(-40, 40) if not special else rng.getrandbits(31) for _ in range(4))) if special else struct.pack('<4f', *(float(rng.randrange(-8, 8)) + .5 for _ in range(4)))
        else: v += struct.pack('<4I', *(rng.choice(odd) for _ in range(4)))
    return r, rng.getrandbits(4) << 28, rng.getrandbits(4) << 16, v


def model():
    m = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
    m.ctl_set_cpu_model(ua.UC_CPU_ARM_MAX)
    m.mem_map(TEXT, SIZE); m.mem_map(DATA, SIZE)
    m.reg_write(ua.UC_ARM_REG_C1_C0_2, 0xF << 20)
    m.reg_write(ua.UC_ARM_REG_FPEXC, 1 << 30)
    return m


REGS = [getattr(ua, f'UC_ARM_REG_R{i}') for i in range(13)] + [ua.UC_ARM_REG_SP, ua.UC_ARM_REG_LR]
QREGS = [getattr(ua, f'UC_ARM_REG_Q{i}') for i in range(16)]


def reference(m, pc, st, mem, fpscr, size=0):   # size: of the Thumb code; 0 for one ARM instruction
    r, nzcv, ge, v = st
    m.mem_write(DATA, mem)
    m.reg_write_batch([(ua.UC_ARM_REG_CPSR, nzcv | ge | 0x10 | (0x20 if size else 0)), (ua.UC_ARM_REG_FPSCR, fpscr)] + [(k, x) for k, x in zip(REGS, r[:14] + [SENTINEL])])  # mode first: r13 and r14 depend on it
    for i, q in enumerate(QREGS): m.reg_write(q, int.from_bytes(v[16 * i:16 * i + 16], 'little'))
    try: m.emu_start(pc | bool(size), pc + (size or 4), count=0 if size else 1)
    except uc.UcError: return None
    if m.reg_read(ua.UC_ARM_REG_PC) != pc + (size or 4): return None
    cpsr = m.reg_read(ua.UC_ARM_REG_CPSR)
    return ([m.reg_read(k) for k in REGS], cpsr & 0xF0000000, cpsr & 0x080F0000, m.reg_read(ua.UC_ARM_REG_FPSCR) & 0xF0000000,
            b''.join(m.reg_read(q).to_bytes(16, 'little') for q in QREGS), bytes(m.mem_read(DATA, WINDOW)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cases', type=int, default=20000); ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--thumb', action='store_true')
    ap.add_argument('--special', action='store_true'); ap.add_argument('--flush', action='store_true', help='FPSCR with FZ and DN'); ap.add_argument('--list'); ap.add_argument('--plain', action='store_true', help='no vector instructions')
    a = ap.parse_args()
    rng = random.Random(a.seed)
    fpscr = 0x03000000 if a.flush else 0   # flush tiny numbers to zero, one kind of NaN: what vector instructions always do
    md = capstone.Cs(capstone.CS_ARCH_ARM, (capstone.CS_MODE_THUMB if a.thumb else capstone.CS_MODE_ARM) | capstone.CS_MODE_V8)
    tmpdir = tempfile.TemporaryDirectory(); tmp = pathlib.Path(tmpdir.name)
    lib, m = build(tmp), model()
    base = lib.diff_init(TEXT, DATA, SIZE)
    if not base: sys.exit('arm32_diff: no 4 GiB window')
    note = open(os.environ[WORD_FILE], 'r+b', buffering=0)
    tally = collections.defaultdict(collections.Counter); example = {}
    gen = (thumb_words if a.thumb else words)(rng, md, a.plain); step = 16 if a.thumb else 12; done = 0
    while done < a.cases:
        batch = [next(gen) for _ in range(min(a.cases - done, 4096))]; done += len(batch)
        if a.thumb: text = b''.join((w + b'\x00\xbf' * 4)[:8] + THUMB_LDR_PC + struct.pack('<I', SENTINEL) for w, _, _ in batch) + bytes(0x2000)
        else: text = b''.join(struct.pack('<III', w, LDR_PC, SENTINEL) for w, _, _ in batch) + bytes(0x2000)
        (tmp / 'in').write_bytes(text)
        subprocess.run([tmp / 'xlate', '--raw', tmp / 'in', tmp / 'tr', tmp / 'idx', *(['0', '16'] if a.thumb else [])], check=True, stderr=subprocess.DEVNULL)
        code, idx = (tmp / 'tr').read_bytes(), (tmp / 'idx').read_bytes()
        off = ctypes.create_string_buffer(idx[16:], len(idx) - 16)
        thumbs = (len(idx) - 16 - len(text) // 4 * 4) // 8 if a.thumb else 0
        ctypes.memmove(base + TEXT, text, len(text)); m.mem_write(TEXT, text)
        m.ctl_remove_cache(TEXT, TEXT + SIZE)
        if lib.diff_load(TEXT, len(text), code, len(code), off, thumbs): sys.exit('arm32_diff: cannot map the translated code')
        for i, (w, name, ops) in enumerate(batch):
            pc, mem, st = TEXT + step * i, rng.randbytes(WINDOW), state(rng, a.special)
            hexed = w.hex() if a.thumb else f'{w:08x}'; os.pwrite(note.fileno(), hexed.encode(), 0)
            want = reference(m, pc, st, mem, fpscr, len(w) if a.thumb else 0)
            if want is None: tally[name]['not run by the model'] += 1; continue
            ctypes.memmove(base + DATA, mem, WINDOW)
            c = Ctx(); c.r[:15] = st[0]; c.nzcv, c.q_ge = st[1], st[2]; c.v[:] = st[3]; c.fpscr = fpscr
            rc = lib.diff_run(ctypes.byref(c), pc | a.thumb)
            got = (list(c.r[:15]), c.nzcv & 0xF0000000, c.q_ge & 0x080F0000, c.fpscr_nzcv & 0xF0000000, bytes(c.v), ctypes.string_at(base + DATA, WINDOW))
            kind = 'no rule' if rc == -1 else 'fault' if rc else 'agreed' if got == want else 'different'
            tally[name][kind] += 1
            if kind != 'agreed' and (name, kind) not in example:
                what = '' if rc else ' '.join(n for n, g, t in zip(('registers', 'flags', 'q/ge', 'fpscr', 'vectors', 'memory'), got, want) if g != t)
                detail = '' if rc else ' '.join(f'{g:x}/{t:x}' for n, g, t in zip(range(4), got, want) if n and g != t) + ' '.join(f' r{j}={g:x}/{t:x}' for j, (g, t) in enumerate(zip(got[0], want[0])) if g != t)
                example[name, kind] = f'{hexed}  {name} {ops}  {what or rc}  {detail}'
    total = collections.Counter()
    for t in tally.values(): total.update(t)
    print(dict(total), len(tally), 'instructions; never run by the model:', ' '.join(sorted(n for n, t in tally.items() if set(t) == {'not run by the model'})) or 'none')
    rows = [(name, kind, n, example[name, kind]) for name, t in sorted(tally.items()) for kind, n in t.items() if kind not in ('agreed', 'not run by the model')]
    if a.list: pathlib.Path(a.list).write_text(''.join(f'{n}\t{k}\t{c}\t{e}\n' for n, k, c, e in rows))
    for n, k, c, e in (rows if not a.list else []): print(f'{k:10} {c:5} of {sum(tally[n].values()):5}  {e}')
    return 1 if total['different'] or total['fault'] or total['no rule'] else 0


if __name__ == '__main__': sys.exit(main())
