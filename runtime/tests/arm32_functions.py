#!/usr/bin/env python3
"""Run whole functions of real 32-bit libraries (the NDK's C, C++, maths, zlib and compiler runtime archives) through arm32_xlate and an independent model (Unicorn).

Run by hand, like arm32_diff.py:  python3 runtime/tests/arm32_functions.py <the NDK's llvm folder> [--cases 6] [--seed 1] [--only name]
Prints the instructions in those libraries' code that the translator has no rule for, then the functions whose registers or memory end differently. What this reaches and random
single instructions do not: jumps and jump tables, calls between ARM and Thumb, exclusive loads and stores, status registers, conditional blocks, hand-written assembly.
"""
import argparse, bisect, collections, ctypes, os, pathlib, random, signal, struct, subprocess, sys, tempfile
import arm32_diff as diff 

import capstone
import unicorn as uc
from unicorn import arm_const as ua

TEXT, SIZE, DATA, WINDOW, LIMIT = 0x00400000, 0x00C00000, diff.DATA, diff.WINDOW, 200000
SCRIPT = """PHDRS { text PT_LOAD FLAGS(5); ro PT_LOAD FLAGS(4); data PT_LOAD FLAGS(6); tls PT_TLS; }
SECTIONS { . = 0x400000;
 .text : { *(.text .text.*) *(.plt .iplt) } :text  . = ALIGN(0x1000);
 .rodata : { *(.rodata .rodata.*) *(.ARM.extab*) } :ro  .ARM.exidx : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } :ro  . = ALIGN(0x1000);
 .tdata : { *(.tdata*) } :data :tls  .tbss : { *(.tbss*) } :data :tls  .data : { *(.data .data.* .init_array* .fini_array* .got .got.plt) } :data  .bss : { *(.bss .bss.* COMMON) } :data }"""
# Not comparable: they end the program, wait, or read the clock, the processor's cycle counter or a random source
LEAVE = ('abort', 'exit', 'raise', 'longjmp', 'setjmp', 'arc4random', 'clock', 'time', 'getauxval', 'pthread', 'sem_', 'terminate',
         'feupdateenv')   # sets bits for short vectors, which the console's processor doesn't have


def link(llvm, tmp):
    lib, rt = llvm / 'sysroot/usr/lib/arm-linux-androideabi', next((llvm / 'lib/clang').glob('*/lib/linux'))
    (tmp / 'l.ld').write_text(SCRIPT)
    archives = [lib / n for n in ('libm.a', 'libc.a', 'libc++_static.a', 'libc++abi.a', 'libz.a')] + [rt / 'libclang_rt.builtins-arm-android.a', rt / 'arm/libomp.a', rt / 'arm/libunwind.a']
    own = []
    for form in ('arm', 'thumb'):
        for level in ('-O0', '-O3'):
            for kind in ('.c', '.cpp'):
                own.append(tmp / f'{form}{level}{kind}.o')
                subprocess.run([llvm / 'bin/clang', '-target', 'armv8a-linux-androideabi21', '-march=armv8-a+crc+crypto', '-mfpu=crypto-neon-fp-armv8', '-mcpu=cortex-a57', '-ffp-contract=off', '-fno-math-errno', '-w', level,
                                '-m' + form, f'-DFORM=_{form}{level[1:]}', *(['-DRUNTIME'] if len(own) == 2 else []), '-c', '-o', own[-1], pathlib.Path(__file__).with_suffix(kind)], check=True)
    subprocess.run([llvm / 'bin/ld.lld', '-static', '--unresolved-symbols=ignore-all', '--allow-multiple-definition', '--no-gc-sections', '-e', '0', '-T', tmp / 'l.ld', '-o', tmp / 'all.elf',
                    *own, '--whole-archive', *archives], check=True)
    return (tmp / 'all.elf').read_bytes()


def read(elf):   # -> segments [(address, bytes, size in memory)], functions {name: address with the Thumb bit}, marks [(address, 'a' ARM, 't' Thumb, 'd' data)]
    phoff, shoff = struct.unpack_from('<II', elf, 28); pn, = struct.unpack_from('<H', elf, 44); sn, = struct.unpack_from('<H', elf, 48)
    loads = [(p[2], elf[p[1]:p[1] + p[4]], p[5]) for p in (struct.unpack_from('<8I', elf, phoff + 32 * i) for i in range(pn)) if p[0] == 1]
    sections = [struct.unpack_from('<10I', elf, shoff + 40 * i) for i in range(sn)]
    sym = next(s for s in sections if s[1] == 2); names = sections[sym[6]][4]
    functions, marks = {}, []
    for at in range(sym[4], sym[4] + sym[5], 16):
        n, value, _, info, _, section = struct.unpack_from('<IIIBBH', elf, at)
        if not section: continue
        name = elf[names + n:elf.index(b'\0', names + n)].decode()
        if name[:1] == '$' and name[1:2] in 'atd' and section == 1: marks.append((value, name[1]))
        if info & 15 == 2 and section == 1: functions.setdefault(name, value)
    return loads, functions, sorted(marks)


def model(loads, tls):
    m = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM); m.ctl_set_cpu_model(ua.UC_CPU_ARM_MAX)
    m.mem_map(TEXT, SIZE); m.mem_map(DATA, WINDOW, uc.UC_PROT_READ | uc.UC_PROT_WRITE); m.mem_map(DATA + WINDOW, diff.SIZE - WINDOW, uc.UC_PROT_READ)   # nothing one case leaves there may reach the next
    for at, body, _ in loads: m.mem_write(at, body)
    m.reg_write(ua.UC_ARM_REG_C1_C0_2, 0xF << 20); m.reg_write(ua.UC_ARM_REG_FPEXC, 1 << 30); m.reg_write(ua.UC_ARM_REG_C13_C0_3, tls)
    m.hook_add(uc.UC_HOOK_INTR, lambda m, number, _: m.reg_write(ua.UC_ARM_REG_R0, 2 ** 32 - 38) if number == 2 else m.emu_stop())   # the system knows no call (ENOSYS); arm32_diff.c the same
    m.mem_protect(TEXT, loads[2][0] // 4096 * 4096 - TEXT, uc.UC_PROT_READ | uc.UC_PROT_EXEC)   # a wild write would change what later cases read
    return m


def reference(m, entry, st, mem, fpscr):
    r, _, _, v = st
    m.mem_write(DATA, mem)
    m.reg_write_batch([(ua.UC_ARM_REG_CPSR, 0x10 | (0x20 if entry & 1 else 0)), (ua.UC_ARM_REG_FPSCR, fpscr)] + list(zip(diff.REGS, r[:14] + [diff.SENTINEL])))
    for i, q in enumerate(diff.QREGS): m.reg_write(q, int.from_bytes(v[16 * i:16 * i + 16], 'little'))
    try: m.emu_start(entry, diff.SENTINEL, count=LIMIT)
    except uc.UcError: return None
    if m.reg_read(ua.UC_ARM_REG_PC) != diff.SENTINEL: return None
    return [m.reg_read(k) for k in diff.REGS], b''.join(m.reg_read(q).to_bytes(16, 'little') for q in diff.QREGS), bytes(m.mem_read(DATA, WINDOW))


def arguments(rng):   # pointers to texts, buffers and numbers, small sizes, floating-point numbers
    mem = bytearray(rng.randbytes(WINDOW))
    for at in range(0, 0x1000, 0x100): mem[at:at + 0x100] = bytes(rng.choice(b'abcABC019 -+.%/') for _ in range(rng.randrange(120))).ljust(0x100, b'\0')
    kinds = [lambda: DATA + 0x100 * rng.randrange(16) + rng.choice((0, 0, 0, 1, 3)), lambda: DATA + 0x1000 + 16 * rng.randrange(64), lambda: rng.randrange(100), lambda: rng.getrandbits(32),
             lambda: struct.unpack('<I', struct.pack('<f', rng.uniform(-50, 50)))[0], lambda: 0x40000000 | rng.getrandbits(22)]
    r = [rng.choices(kinds, (5, 3, 4, 1, 1, 1))[0]() for _ in range(13)] + [DATA + WINDOW - 0x400]
    for at in range(WINDOW - 0x400, WINDOW - 0x380, 4): struct.pack_into('<I', mem, at, rng.choice(kinds)())   # arguments on the stack
    mem[-16:] = bytes(16)   # every text ends inside
    v = b''.join(struct.pack('<2d', rng.uniform(-9, 9), rng.uniform(-900, 900)) if rng.random() < .5 else struct.pack('<4f', *(rng.uniform(-90, 90) for _ in range(4))) for _ in range(16))
    return (r, 0, 0, v), bytes(mem)


def missing(out, loads, marks):   # instructions without a rule inside what the linker calls code
    starts = [a for a, _ in marks]; text = loads[0][1]; tally = collections.defaultdict(list)
    for line in out.splitlines():
        at, word = (int(x, 16) for x in line.split()); kind = marks[max(0, bisect.bisect_right(starts, TEXT + at) - 1)][1]
        if kind == 'd': continue
        # The first pass reads all of the text as ARM code: a site in Thumb code counts only when the Thumb reader stopped there
        md = capstone.Cs(capstone.CS_ARCH_ARM, (capstone.CS_MODE_THUMB if kind == 't' else capstone.CS_MODE_ARM) | capstone.CS_MODE_V8)
        if kind == 't' and struct.unpack_from('<I', text, at & ~3)[0] == word and not at & 3: continue
        ins = next(md.disasm(text[at:at + 4], 0), None)
        tally[f'{kind} ' + (ins.mnemonic if ins else '?')].append(f'{TEXT + at:x}: {word:08x} {ins.mnemonic + " " + ins.op_str if ins else ""}')
    return tally


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('llvm', type=pathlib.Path); ap.add_argument('--cases', type=int, default=6); ap.add_argument('--seed', type=int, default=1); ap.add_argument('--only')
    ap.add_argument('--flush', action='store_true', help='FPSCR with FZ and DN, as in arm32_diff.py: without it vectors keep tiny numbers and NaNs that the console changes')
    a = ap.parse_args(); rng = random.Random(a.seed); fpscr = 0x03000000 if a.flush else 0
    with tempfile.TemporaryDirectory() as t:
        tmp = pathlib.Path(t); loads, functions, marks = read(link(a.llvm, tmp)); lib = diff.build(tmp); text = loads[0][1]
        image = b''.join(body.ljust((loads[i + 1][0] if i < 2 else at + len(body)) - at, b'\0') for i, (at, body, _) in enumerate(loads))
        (tmp / 'in').write_bytes(image); (tmp / 'roots').write_bytes(struct.pack('<I', len(text)) + b''.join(struct.pack('<I', f - TEXT) for f in functions.values() if f & 1))
        run = subprocess.run([tmp / 'xlate', '--raw', tmp / 'in', tmp / 'tr', tmp / 'idx', tmp / 'roots'], check=True, capture_output=True, text=True)
        print(run.stderr.strip()); print(len(functions), 'functions')
        for name, where in sorted(missing(run.stdout, loads, marks).items()): print(f'no rule: {name:12} {len(where):5}  {where[0]}')
        code, idx = (tmp / 'tr').read_bytes(), (tmp / 'idx').read_bytes()
        base = lib.diff_init(TEXT, DATA, SIZE)
        if ctypes.CDLL(None).mprotect(ctypes.c_void_p(base + DATA + WINDOW), ctypes.c_size_t(SIZE - WINDOW), 1): sys.exit('mprotect')
        if not base: sys.exit('no 4 GiB window')
        for at, body, _ in loads: ctypes.memmove(base + at, body, len(body))
        off = ctypes.create_string_buffer(idx[16:], len(idx) - 16)
        if lib.diff_load(TEXT, len(text), code, len(code), off, (len(idx) - 16 - len(text) // 4 * 4) // 8): sys.exit('cannot map the translated code')
        at, body, size = loads[2]; fresh = body + bytes(size - len(body)); tls = DATA + WINDOW - 0x200
        m = model(loads, tls); note = open(os.environ[diff.WORD_FILE], 'r+b', buffering=0); tally, bad, good = collections.Counter(), {}, set()
        for name, entry in sorted(functions.items()):
            if a.only and a.only not in name or any(x in name for x in LEAVE): continue
            for _ in range(a.cases):
                st, mem = arguments(rng); note.seek(0); note.write(name.encode()[:80].ljust(80))
                m.mem_write(at, fresh); want = reference(m, entry, st, mem, fpscr)
                if want is None: tally['not finished by the model'] += 1; continue
                ctypes.memmove(base + at, fresh, size); ctypes.memmove(base + DATA, mem, WINDOW)
                c = diff.Ctx(); c.r[:14] = st[0]; c.v[:] = st[3]; c.tls32 = tls; c.fpscr = fpscr
                signal.setitimer(signal.ITIMER_REAL, 2); rc = lib.diff_run(ctypes.byref(c), entry); signal.setitimer(signal.ITIMER_REAL, 0)
                r, v, after = list(c.r[:15]), bytes(c.v), ctypes.string_at(base + DATA, WINDOW)
                wrong = [f'ended with {rc} at {c.r[15]:x}, r14 {c.r[14]:x}, last fault {ctypes.c_uint64.in_dll(lib, "diff_fault").value:x}, from ' + ' '.join(f'{x:x}' for x in st[0][:4])] if rc else [f'r{i}={r[i]:x}/{want[0][i]:x}' for i in (0, 1, *range(4, 12), 13) if r[i] != want[0][i]]
                if not rc and v[:16] != want[1][:16]: wrong.append(f'q0={v[:16].hex()}/{want[1][:16].hex()}')
                if not rc and v[64:128] != want[1][64:128]: wrong.append('d8 to d15')
                low = WINDOW - 0x400   # below the stack pointer is nobody's
                if not rc and after[low:] + after[:0x2000] != want[2][low:] + want[2][:0x2000]: wrong.append('memory')
                tally['different' if wrong else 'agreed'] += 1; good.add(name)
                if wrong: bad.setdefault(name, []).append(' '.join(wrong[:5]))
        print(dict(tally), len(good), 'functions ran,', len(bad), 'differ')
        for name, w in list(bad.items())[:60]: print(f'  {name[:60]:60} {len(w)} of {a.cases}  {w[0]}')
        return bool(bad)


if __name__ == '__main__':
    if diff.WORD_FILE not in os.environ: sys.exit(diff.in_child())
    libc = ctypes.CDLL(None); libc.signal.argtypes = [ctypes.c_int, ctypes.c_void_p]
    for number in diff.CRASHES: libc.signal(number, ctypes.cast(libc._exit, ctypes.c_void_p))
    sys.exit(main())
