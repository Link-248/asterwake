"""Generic program search."""
import collections, contextvars, decomp, heapq, io, piece_lengths, raw_pieces, re, split_config, struct, unmarked, zlib
from archive_fields import red, unreadable_why
from bundle_members import PACX4, SUMO_MUX
from decomp import LZ4_FRAME_MAGIC, ZSTD_MAGIC, _ZD, frame_size, lz4_frame, zs_dict_id, zs_frame_ok, zstd_mod
from romfs import open, os
from scan_windows import finditer, holds, search_windows
from shader_blob import may_hold_shaders, scan_blob
from shader_glslc import glslc_shaders
from shader_pieces import GLSLC, PREFIXES, ProgramTail, adjacent
from shader_key import CTL_MAGIC, compute_facts, nvn2_ctl
from shader_program import CS_MAGIC, GFX_MAGIC, SPH_STAGE, Shaders, check, glslc_stage, key_ctl, nvn2_ray, record_problem, shader_sig, skey
from split_decoder import DecoderServiceError, ForParent


#   · any other container, on a provisional profile (no curated reader yet, Metroid Prime 4: Beyond's zstd SNVN records): control sections, code areas and BNSH found anywhere
#       in a file and in its zstd, LZ4, zlib and gzip streams, bounded by size, time and nesting, and a file whose reader stops read that way instead, see generic_programs

# The generic program finder: NVN and NVN2 programs found by their own structure (control sections and the code areas the layout around them gives) in files and in the
# compressed streams inside them, where no reader knows the container. The format readers stay first and exact; the finder covers what they cannot read, so a new engine's
# archive yields its programs without a reader written for it. It looks at:
#   · a whole file whose reader stopped (a layout the reader does not know, as Metroid Prime 4: Beyond's 60-byte ADIR entries were): read by the finder instead (scan_file);
#     the file then counts as read when the finder finished it, with the reader's red line kept, and stays unreadable (Prepare's completeness guard) when it did not
#   · a file read whole that no reader takes, or what its readers left in it (scan_buffer): its streams and the control sections no reader paired
#   · main: its streams (raw_shaders pairs main's loose control sections by the code's own references to them)
#   · a part a reader recognises as programs but cannot parse (snvn_shaders: Metroid Prime 4's MaterialArchive.arc keeps its programs as zstd records in its SNVN and NVN2 chunks)
# It runs for a provisional profile only (a game no curated profile describes, split_android.py): a curated profile's survey stays its readers' alone, so its tables and the
# targeted split's comparison with them do not move. DM_SPLIT_GENERIC=1 / 0 turns it on or off for any profile

GEN_SNIFF = 0x10000   # output bytes of a stream the finder looks at first: in a file a reader took, or none did, only a stream that shows a sign of programs there is decoded
# whole (gen_sign). A file whose reader stopped and a part a reader hands over have every stream decoded whole: a container's programs may lie past its first 64 KB
# (Ocarina of Time's .bfsha and .vsetb files: their BNSH after the header and string tables)
GEN_STREAM = 1 << 30   # the largest stream decoded whole (as ungzip's GZIP_FLOOR): a larger one that shows a sign of programs is a part not finished. Ocarina of Time's
# largest shader archive (Shader/Model.Product.110…bfsha.zs) is one 320 MB frame, which scan_whole decompresses whole too
GEN_NEST = 3   # streams inside streams
GEN_SPACE, GEN_FLOOR = 16, 64 << 20   # what one file's streams may decode to in all, the sniffs included: GEN_SPACE times the file plus GEN_FLOOR (as scan_blob's NEST budget)
GEN_STREAMS = tuple(re.compile(p) for p in (rb'\x28\xb5\x2f\xfd', rb'\x04\x22\x4d\x18', rb'\x78[\x01\x5e\x9c\xda]', rb'\x1f\x8b\x08'))   # zstd and LZ4 frames, zlib and gzip streams,
# by their first bytes: four searches, merged (gen_streams); re searches one of them at about 2.8 GB/s on the Mac and their alternation at 0.38
# Oodle has no frame magic and does not record its size: its streams are read where a reader knows them (the phone's decoder service)
GEN_HEADS = (b'SARC', b'Yaz0', b'NARC', b'BNSH', b'BAHS', b'NDSR', b'NDVE', b'ROUL', b'MSHD', b'SHN!', b'HCPS', b'xbc1', b'DRSM')   # containers scan_blob opens by their first bytes

class GenState:
    """One file's generic scan: what its streams may still decode to (left), the parts it could not finish (short), its control sections with no code area (lost),
    its NVN2 ray tracing shaders, which are left out (ray), and whether every stream is decoded whole (whole), not only those that show a sign of programs"""
    def __init__(self, size, whole):
        self.left, self.short, self.lost, self.ray, self.whole = GEN_SPACE * size + GEN_FLOOR, [], 0, 0, whole
        self.probes, self.invalid, self.ordinary = None, 0, False
        self.discovery = split_config.GENERIC

    def finish(self, label):
        if self.ray: print(f'[RED] {label}: {self.ray} NVN2 ray tracing shader(s) (stage byte 8) left out: the host has no ray tracing', flush=True)
        if self.lost: self.short.append(f'{label}: {self.lost} control section(s) with no code area the layout gives')
        return '; '.join(self.short[:3]) + (f' (and {len(self.short) - 3} more)' if len(self.short) > 3 else '') or None

def gen_ctl(d, c, *, partial=False):
    """The control section at c, as the generic finder takes one → (its own length, its code area's length), or None. NVN2 (version 0xc9): the code area's length at +0x44
    and its own at +0x30 (0xd8 or 0x108 in BNSH files and in Metroid Prime 4: Beyond's records; 0 in memory and in agl's files, then 0xd8). NVN (version 1): +0x704 and +0x20
    (0x840 on SDK 4, 0x880 on SDK 12), and the data GLSLC puts after the section (+0x7e8 / +0x7ec, as snvn_records)"""
    if c + 0x48 > len(d) or d[c + 4] not in (1, 0xc9): return None
    ver, gen = struct.unpack_from('<I', d, c + 4)[0], os.environ.get('DM_SPLIT_NVN')
    if gen in ('1', '2') and (ver == 0xc9) != (gen == '2'): return None   # the other NVN generation's (generic_programs leaves its programs out): not counted as lost either
    if ver == 0xc9:
        own, n = struct.unpack_from('<I', d, c + 0x30)[0] or 0xd8, struct.unpack_from('<I', d, c + 0x44)[0]
        if not 0x68 <= own < 0x10000: return None   # at least to the thread group and shared memory (compute_facts)
    elif ver == 1 and c + 0x7f0 <= len(d):
        own, n = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        if not 0x760 <= own < 0x10000: return None
        x, xn = struct.unpack_from('<II', d, c + 0x7e8)
        if xn and own <= x < 0x10000 and xn < 0x10000: own = x + xn
    else: return None
    return (own, n) if 0 < n < 1 << 24 and (partial or c + own <= len(d)) else None

def gen_sph(ctl, code, st):
    """An NVN2 graphics header with the type, version and stage named by the control."""
    w = struct.unpack_from('<I', code)[0] if len(code) >= 0x80 else 0
    return w & 31 == 1 + (st == 'ps') and w >> 5 & 31 in (3, 4) and ctl[0x56] == (st == 'ps')

def gen_stage(ctl, code, exact):
    """The stage of a control section and the code area the generic finder pairs with it, or None when the code area is not its: check()'s test, no control magic in the code
    area (record_problem), a compute shader's thread group filled (split_tables stops the split on a 0), and an NVN2 vertex or pixel code area (no code header) that starts
    with an SPH of that stage's type (1 vertex, 2 pixel) and version (3, 4), as the control section's stage byte says (+0x56: 0 vertex, 1 pixel). Where the layout does not
    pin the code area down (exact False), the right length is not enough: NVN's code area must start with its code header (a headerless compute area has none), and NVN2
    compute, task and mesh code has no SPH that names its stage, so it is taken only where the layout is exact"""
    st = glslc_stage(ctl, code) if not re.search(CTL_MAGIC, code) else None   # "in" on a memoryview tests single bytes
    if not st or nvn2_ray(ctl) or check(None, st, ctl, code) or st == 'cs' and not all(compute_facts(ctl)['local']): return None
    if nvn2_ctl(ctl) and st in ('vs', 'ps') and not gen_sph(ctl, code, st): return None
    if exact: return st
    if not nvn2_ctl(ctl): return st if code[:4] in (GFX_MAGIC, CS_MAGIC) else None
    return st if st in ('vs', 'ps') else None

def gen_index(d):
    """Control offset and size, code offset and size, expected stage, in the file's own order.
    None for no index, [] for a recognized but invalid one. Only fixed-size tables at the start of a member.
    No search of gaps, and no candidate data copied here."""
    if len(d) < 16: return [] if d[:4] == b'HBH1' else None
    a, b, x, y = struct.unpack_from('<4I', d)
    if d[4:8] == CTL_MAGIC and x == 1 and 0x760 <= a < 0x10000:   # a length before each NVN section
        info = gen_ctl(d, 4)
        if info and d[4 + info[0]:8 + info[0]] in (GFX_MAGIC, CS_MAGIC): return None   # ordinary adjacent code
        k = 8 + a
        if k > len(d): return []
        n, = struct.unpack_from('<I', d, k - 4)
        return [(4, a, k, n, None)] if k + n == len(d) else []
    if d[:4] == b'HBH1':   # the embedded NXGL offsets are relative to the block
        if len(d) < 0x40: return []
        start, size = struct.unpack_from('<II', d, 0x24)
        if start < 0x40 or size < 32 or start + size > len(d): return []
        magic, version, k, n, c, own = struct.unpack_from('<4s5I', d, start)
        if magic != b'NXGL' or version != 1 or k < 32 or k + n > c or c + own > size: return []
        return [(start + c, own, start + k, n, None)]
    if a == 2 and len(d) >= 24 and 0 < b <= len(d) - 24 and not d[23 + b]:   # GLSLCOBJ: name and two stage records
        first, second = struct.unpack_from('<QQ', d, 8)
        if not (24 + b <= first < second < len(d)): return None
        ranges = []
        for start, end in ((first, second), (second, len(d))):
            k = start + 16
            if k > end: return []
            slot, n, own, c = struct.unpack_from('<4I', d, start)
            if slot > 1 or k + n > c or c + own > end: return []
            ranges.append((c, own, k, n, ('vs', 'ps')[slot]))
        return ranges if ranges[0][-1] != ranges[1][-1] else []
    if a == 16 and d[a:a + 4] == CTL_MAGIC and not nvn2_ctl(d[a:a + 0x48]):   # same four offsets as sead_prim_shaders
        if not a < b < x < y < len(d): return []
        ranges = []
        for c, end, k, stop, st in ((a, b, x, y, 'vs'), (b, x, y, len(d), 'ps')):
            if c + 0x760 > end: return []
            own, n = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
            if c + own > end or k + n > stop: return []
            ranges.append((c, own, k, n, st))
        return ranges
    if 0x760 <= a < 0x10000 and b >= 16 and d[b:b + 4] == CTL_MAGIC:   # loose NVN: size and offset of each
        if y < 16 or max(b + a, y + x) > len(d) or not (b + a <= y or y + x <= b): return []
        return [(b, a, y, x, None)]
    return None


def gen_indexed(d, ranges, label, budget, charged=()):
    """Every extent must agree with the control and the program header. The whole pair of stages passes or neither does."""
    if (split_config.IN_WORKER or _PROBE_WORKER.get()) and not unmarked.try_ahead(): raise ForParent
    if budget.short: return []
    view, out = memoryview(d), []
    controls = {c for c, *_ in ranges}
    if any(m.start() not in controls for m in finditer(CTL_MAGIC, d)): return []   # another claim in this member
    for c, own, k, n, want in ranges:
        if not (0x760 <= own < 0x10000 and 0x80 <= n < 1 << 24): return []
        ctl, code = view[c:c + own], view[k:k + n]
        if ctl[:4] != CTL_MAGIC or struct.unpack_from('<I', ctl, 4)[0] not in (0, 1): return []
        c1 = struct.unpack_from('<I', ctl, 0x700)[0]   # start of the constants within the code area
        if c1 and not 0x80 <= c1 <= n: return []
        if struct.unpack_from('<I', ctl, 0x20)[0] != own and gen_ctl(ctl, 0) != (own, n): return []
        st = gen_stage(ctl, code, False)   # includes the code length at control +0x704
        if not st or want and st != want: return []
        # In a tightly packed four-offset table the vertex code touches the pixel control.
        # Its SPH rules it out for that slot. An equally valid direct neighbour is a conflict.
        for other in (c - n, c + own):
            if other == k or other < 0 or other + n > len(d): continue
            alt = gen_stage(ctl, view[other:other + n], False)
            if alt and (not want or alt == want): return []
        if st == 'cs':
            if n <= 0x100 or any(code[0x30:0x100]): return []
        else:
            w = struct.unpack_from('<I', code, 0x30)[0]
            if w & 31 != 1 + (st == 'ps') or w >> 5 & 31 != 3 or w >> 10 & 15 not in SPH_STAGE: return []
        out.append((st, ctl, code))
    for c, own, k, n, _ in ranges:
        if c not in charged: budget.record(own + n)
    where = f'{label}#FOUND@{ranges[0][0]:#x}' + ('#var' if len(out) == 2 else '') + '#indexed'
    return [(where, st, bytes(ctl), bytes(code)) for st, ctl, code in out]


def gen_conflicts(areas):
    """Controls with overlapping code claims, including partial overlaps. A previously taken area has owner -1."""
    end, owner, bad = 0, -1, set()
    for k, stop, c in sorted(areas):
        if k < end: bad.update((owner, c))
        if stop > end: end, owner = stop, c
    return bad


def gen_disputed(ctls, claims, pick, taken):
    """An alternating run needs a unique owner for every area and an area for every control.
    A spare control makes the run just as ambiguous as a spare area, even if the rest of the
    file favours one order. Follow overlaps in both directions, without copying any code."""
    if not claims: return set()
    chosen = [(k, k + ctls[c][1], c) for c, (_, k) in pick.items() if (c, k) in claims]
    bad = gen_conflicts(taken + chosen)
    if len(chosen) == len(claims): return bad
    controls = {c for _, _, c in chosen}
    areas = {(k, end) for k, end, _ in chosen}
    linked = collections.defaultdict(list)
    end, owner = 0, None
    for k, stop, c in sorted((k, k + ctls[c][1], c) for c, k in claims):
        if c not in controls or (k, stop) not in areas: bad.add(c)
        if k < end:
            linked[owner].append(c)
            linked[c].append(owner)
        if stop > end: end, owner = stop, c
    todo = list(bad)
    while todo:
        for c in linked.get(todo.pop(), ()):
            if c not in bad: bad.add(c); todo.append(c)
    return bad


_CODE_HEAD = re.compile(rb'[\x78\x79]\x56\x34\x12')
_SPH_HEAD = re.compile(rb'[\x61\x62\x81\x82]')   # type 1 or 2, version 3 or 4

def gen_rival(d, c, own, k, n):
    """A competing header no farther from the control than the aligned match. Check only headers
    in the alignment gaps, at most 255 bytes on each side. A rival can only veto a pair."""
    ctl = d[c:c + own]
    gap = k - c - own if k > c else c - k - n
    head, width = (_SPH_HEAD, 1) if nvn2_ctl(ctl) else (_CODE_HEAD, 4)
    for a in (c - n - gap, c + own):
        for m in head.finditer(d, max(0, a), min(a + gap, len(d) - n) + width):
            i = m.start()
            if i == k: continue
            code = d[i:i + n]
            st = glslc_stage(ctl, code)
            if st and (head is _CODE_HEAD or st in ('vs', 'ps') and gen_sph(ctl, code, st)): return True
    return False


def gen_sides(d, ctls, rest, used, strict, state):
    """Keep the existing order and choice of side, subject to exclusive ownership. An alternating run of equal
    lengths can be settled by its end. A match elsewhere in the file cannot settle a tie in this run."""
    if not rest: return {}, set()
    sides = []
    for after in (True, False):
        side = {}
        for c in rest:
            own, n = ctls[c]
            edge = c + own if after else c - n
            starts = (edge,) if strict else ((edge, (edge + 15) & ~15, (edge + 255) & ~255) if after else (edge, edge & ~15, edge & ~255))
            for k in dict.fromkeys(starts):
                if 0 <= k and k + n <= len(d) and (st := gen_stage(d[c:c + own], d[k:k + n], False)):
                    side[c] = st, k
                    break
        sides.append(side)
    after, before = sides
    if len(after) != len(before): pick = max(sides, key=len)
    else: pick = {c: v for s, o in ((after, before), (before, after)) for c, v in s.items() if c not in o}
    if not state.discovery: return pick, set()   # keep the curated readers' original neighbour rule
    claims = {(c, k) for side in sides for c, (_, k) in side.items()}
    exact = {(c, k) for c, k in claims if k == c + ctls[c][0] or k + ctls[c][1] == c}
    taken = [(k, end, -1) for k, end in used]
    bad = gen_disputed(ctls, exact, pick, taken)
    # A padded claim never gets a byte needed by a record or a direct neighbour, including one a reader took.
    direct = {c for c, k in exact}
    padded = {(c, k) for c, k in claims if c not in direct}
    if padded: bad |= gen_disputed(ctls, padded, pick, taken + [(k, k + ctls[c][1], -1) for c, k in exact])
    kept = {}
    for c, (st, k) in pick.items():
        if c in bad: continue
        own, n = ctls[c]
        if (c, k) not in exact and gen_rival(d, c, own, k, n): continue
        kept[c] = st, k
    if len(kept) != len(pick): state.invalid += 1   # a competing claim ruled out a match the old finder would have used
    return kept, exact


_PREFIX = re.compile(rb'\x34\x12')   # the start of the control magic and the end of both code magics
_CODE_MARKER = re.compile(rb'\x56\x34\x12(?<=[\x78\x79]\x56\x34\x12)')   # a fixed prefix for fast search
_CTL_MARKER = re.compile(CTL_MAGIC)
_CONTROL = re.compile(CTL_MAGIC + rb'[\x01\xc9]\0\0\0')

def gen_markers(d):
    """One pass over ordinary files. In data rich in 34 12, switch to full markers in the regex engine
    so a file of repeated half markers doesn't make Python examine every other byte."""
    base = count = 0
    for m in finditer(_PREFIX, d):
        c = m.start()
        if c >= 2 and d[c - 2:c] in (b'\x78\x56', b'\x79\x56'): yield c - 2, False
        if d[c + 2:c + 4] == b'\x76\x98': yield c, True
        if c - base >= 65536: base, count = c, 0
        count += 1
        if count >= 64: break
    else: return
    for m in heapq.merge(finditer(_CODE_MARKER, d, c + 1), finditer(_CTL_MARKER, d, c + 1), key=re.Match.start):
        if m.re is _CTL_MARKER: yield m.start(), True
        else: yield m.start() - 1, False

def gen_headers(d, marks):
    """Collect literal LZ4 markers in file order. After their allowance, keep finding ordinary controls."""
    start = 0
    if marks is not None:
        for pos, control in gen_markers(d):
            if control: yield pos
            else: marks.append(pos)
            if len(marks) > unmarked.FILE_MARKS:
                start = pos + 1   # a code marker can end with the first two bytes of a control
                break
        else: return
    for m in finditer(_CONTROL, d, start): yield m.start()

def gen_loose(d, label, known, state, *, whole_record=False, only_nvn2=False, budget=None, marks=None):
    """Control sections no reader took (known: their key bytes), each paired with its code area by the layout around it → [(where, stage, control, code)]:
    · a record (Retro Studios' SNVN records, Metroid Prime 4: Beyond's NVN2 ones): two or more control sections back to back, after the code areas of the same stages back to
      back, so the code areas start their lengths' sum before the first control section. The sums pin each code area down, so a record is taken when every stage checks and
      one of them (or, for a lone section, the whole buffer: a decoded stream holding one record) passes the stricter test too (gen_stage). Its stages are one program when
      none repeats (var_pairs)
    · adjacent areas, including the existing 16- and 256-byte alignments. gen_sides rejects ambiguous or already claimed areas. New probes have no alignment rule
    · a file naming each control and code area in its own table (gen_index). No association by distance or length alone
    With whole_record, only the first layout is taken, and only when it fills the buffer. Otherwise a control section neither pairs is counted
    (state.lost): its program is left out, and a fallback file is then not counted as read. only_nvn2: Switch 2 control sections alone (raw_shaders has its own rules for the others)"""
    ctls, used, claimed = {}, [], []
    for c in gen_headers(d, marks):
        if only_nvn2 and d[c + 4:c + 8] != b'\xc9\0\0\0': continue
        if not (info := gen_ctl(d, c)):
            if marks is not None and len(marks) <= unmarked.FILE_MARKS: marks.append(c)
            continue
        if known and key_ctl(bytes(d[c:c + min(info[0], 0x880)])) in known:
            claimed.append((c, *info))
            continue
        if budget: budget.record(sum(info))
        ctls[c] = info
    ranges = gen_index(d) if marks is not None and (ctls or marks or d[:4] == b'HBH1') and os.environ.get('DM_SPLIT_NVN') != '2' else None
    if not ctls and ranges is None: return []
    source, d = d, memoryview(d)   # compare views, keep the mapping for windowed searches of the file
    for c, own, n in claimed:
        for k in (c - n, c + own):
            if 0 <= k and k + n <= len(d) and gen_stage(d[c:c + own], d[k:k + n], False): used.append((k, k + n))
    runs, run = [], []
    for c in sorted(ctls):
        if run and c not in (run[-1] + ctls[run[-1]][0], (run[-1] + ctls[run[-1]][0] + 15) & ~15): runs.append(run); run = []
        run.append(c)
    runs += [run] if run else []
    records, rest = [], []
    for run in runs:
        k = base = run[0] - sum(ctls[c][1] for c in run)
        whole = base == 0 and run[-1] + ctls[run[-1]][0] == len(d)
        if whole_record and not whole: continue
        progs = []
        for c in run:
            if k < 0: break
            progs.append((d[c:c + ctls[c][0]], d[k:k + ctls[c][1]])); k += ctls[c][1]
        sts = [gen_stage(ctl, code, True) for ctl, code in progs] if len(progs) == len(run) and (len(run) > 1 or whole) else [None]
        if all(sts) and (whole or any(gen_stage(ctl, code, False) for ctl, code in progs)):
            where = f'{label}#FOUND@{run[0]:#x}' + ('#var' if len(set(sts)) == len(sts) > 1 else '')
            records.append((base, run, where, sts))
        else: rest += run
    if whole_record and not records: return []
    # A run's lengths locate all its stages together. A conflicting claim on any one invalidates that layout.
    spans = [(base, run[0]) for base, run, *_ in records]
    pick, exact = gen_sides(d, ctls, rest, used + spans, strict=budget is not None, state=state)
    if ranges is not None and not claimed:
        # Keep the old source and priority when the table confirms the old layout. A neighbouring
        # area of the right length but the wrong stage must not pre-empt a checked table.
        table = {c: (own, k, n, want) for c, own, k, n, want in ranges}
        if not table or ctls.keys() <= table.keys():
            agrees = table and pick and all(table[c][:3] == (ctls[c][0], k, ctls[c][1]) and
                                            table[c][3] in (None, st) for c, (st, k) in pick.items())
            if not agrees:
                if ranges and not records:
                    try:
                        if indexed := gen_indexed(source, ranges, label, state.probes, ctls if budget else ()): return indexed
                    except unmarked.Limit as e:
                        if budget: raise
                        state.probes.short = f'{label}: shader budget exhausted ({e})'
                        return []
                state.invalid += 1
                state.short.append(f'{label}: conflicting or incomplete NVN section table')
                return []
    blocked, out = set(), []
    if state.discovery and records and (used or exact):
        claims = [(k, end, -1) for k, end in used]
        for c, k in exact:
            own, n = ctls[c]
            if (c, c - n if k > c else c + own) not in exact: claims.append((k, k + n, -1))
        blocked = gen_conflicts(claims + [(base, c, c) for base, c in spans])
    for k, run, where, sts in records:
        if run[0] in blocked:
            state.invalid += 1
            state.lost += len(sts)
            continue
        for c, st in zip(run, sts):
            own, n = ctls[c]
            out.append((where, st, bytes(d[c:c + own]), bytes(d[k:k + n])))
            k += n
    if whole_record: return out
    for c, (st, k) in sorted(pick.items()):
        own, n = ctls[c]
        out.append((f'{label}#FOUND@{c:#x}', st, bytes(d[c:c + own]), bytes(d[k:k + n])))
    ray = sum(nvn2_ray(d[c:c + ctls[c][0]]) for c in rest if c not in pick)
    state.ray += ray; state.lost += len(rest) - len(pick) - ray
    return out

def gen_sign(p):
    """Whether a stream's first bytes (GEN_SNIFF of them) show a sign of programs, so that it is decoded whole: a control section or another marker a reader goes by
    (may_hold_shaders), a container scan_blob opens, another stream, or a code area at its start: NVN's header, or an SPH (NVN2 code areas have no header; Metroid Prime 4:
    Beyond's records start with a pixel or vertex shader's: type 2 or 1, version 4, shader type 5 or 1). A record's control sections follow its code areas, and a program
    larger than the sniff shows only its code at first"""
    if CTL_MAGIC in p or may_hold_shaders(p) or p[:4] in GEN_HEADS or p[:8] in (PACX4, SUMO_MUX) or p[:4] in (GFX_MAGIC, CS_MAGIC) or any(r.match(p) for r in GEN_STREAMS): return True
    if len(p) < 4: return False
    w = struct.unpack_from('<I', p)[0]; t, s = w & 0x1f, w >> 10 & 0xf
    return t in (1, 2) and w >> 5 & 0x1f in (3, 4) and 1 <= s <= 5 and (t == 2) == (s == 5)

def gen_decode(mv, limit):
    """The stream mv starts with (a zstd or LZ4 frame, a zlib or gzip stream) decoded up to limit bytes → (the output, the stream's length), or (its first limit bytes, None)
    when it holds more or mv ends first; None when it is no such stream (its first bytes matched by chance); why, when it is one this process cannot decode (a zstd frame
    naming a dictionary ZDICTS does not have, an LZ4 frame without lz4.block), or one whose first 0x80 or more bytes show programs (gen_sign) and that then fails (a bad
    check value, a cut end): a part not finished. Fed in growing pieces, so a chance match costs a few KB"""
    try:
        if mv[:4] == LZ4_FRAME_MAGIC:
            try: import lz4.block   # noqa: F401 (lz4_frame's)
            except ImportError: return 'an LZ4 frame, and this Python has no lz4.block'
            return lz4_frame(mv, limit)
        zs = mv[:4] == ZSTD_MAGIC
        if zs:
            zstd, did = zstd_mod(), zs_dict_id(mv[:32])
            if did and did not in decomp.ZDICTS: return f'a zstd frame naming dictionary {did}, which the RomFS does not hold (zs_dicts)' if zs_frame_ok(mv[:32]) else None
            if did and did not in _ZD: _ZD[did] = zstd.ZstdDict(decomp.ZDICTS[did])
        new = (lambda: zstd.ZstdDecompressor(zstd_dict=_ZD[did]) if did else zstd.ZstdDecompressor()) if zs else lambda: zlib.decompressobj(31 if mv[0] == 0x1f else 15)
    except Exception: return None   # an LZ4 frame that does not decode, no zstd module: no stream this finder reads here
    out = io.BytesIO()
    try: return gen_feed(new(), zs, mv, limit, 0x4000, out)
    except Exception as e:   # ZstdError, zlib.error: no stream this finder reads here, unless it showed programs
        if out.tell() < 0x80 and mv[0] != 0x78:   # the failing call's output is lost: a zstd or gzip stream fed again a byte at a time keeps all but its last byte's (a zlib header is too common by chance)
            out = io.BytesIO()
            try: gen_feed(new(), zs, mv[:0x8000], GEN_SNIFF, 1, out)
            except Exception: pass
        return f'a stream that shows programs and stops decoding ({type(e).__name__}: {e})' if out.tell() >= 0x80 and gen_sign(out.getvalue()[:GEN_SNIFF]) else None

def gen_feed(z, zs, mv, limit, step, out):
    """gen_decode's loop: mv fed to the decompressor z (zstd when zs) in pieces of step bytes (doubling up to 1 MiB unless 1), its output into out → as gen_decode.
    Bound the output of one call too. A small piece can decode to hundreds of MiB. BytesIO gives us the finished bytes without a second copy of the stream."""
    o = 0
    while not z.eof:
        if o >= len(mv): return out.getvalue(), None
        piece = mv[o:o + step]; o += len(piece); step = min(step * 2, 1 << 20) if step > 1 else 1
        start = out.tell()
        try:
            while True:
                room = min(1 << 20, limit + 1 - out.tell())
                written = out.write(z.decompress(piece, max_length=room) if zs else z.decompress(piece, room))
                if out.tell() > limit:
                    out.truncate(limit)
                    return out.getvalue(), None
                # A final deflate match can still have output when it has consumed the entire input.
                if z.eof or (z.needs_input if zs else written < room and not z.unconsumed_tail): break
                piece = b'' if zs else z.unconsumed_tail
        except Exception:   # gen_decode tests only the output of earlier, successful pieces
            out.seek(start); out.truncate()
            raise
    return out.getvalue(), o - len(z.unused_data)

def gen_chance(d, i, limit, attempt=None):
    """Whether what reads as a zlib stream at i inside d, and does not decode to an end, is two bytes that match by chance: the output shows no control section, or only ones
    that d holds as they are (what follows the two bytes can read as deflate's stored block, which copies the programs behind it)"""
    if not i or d[i] != 0x78: return False
    if isinstance(attempt, tuple):
        decoded = attempt[0]   # cut short: the bytes to check are already in memory
        if len(decoded) >= limit: return False   # the budget ran out
    else:
        out = io.BytesIO()
        try: gen_feed(zlib.decompressobj(), False, memoryview(d)[i:], limit, 0x4000, out)
        except zlib.error: pass
        decoded = out.getvalue()
    return all(next(finditer(re.escape(decoded[m.start():m.start() + 0x80]), d), None) for m in re.finditer(re.escape(CTL_MAGIC), decoded))

def gen_stream_starts(d):
    """Merge the four searches within each window so none reads pages the others have already given back.
    A stream magic is at most four bytes long and never overlaps itself. Count it where it starts."""
    for a, b in search_windows(d):
        if (starts := piece_lengths.frame_starts(d, a, b)) is not None:
            yield from starts
            continue
        end = min(b + 3, len(d))
        for i in heapq.merge(*(map(re.Match.start, r.finditer(d, a, end)) for r in GEN_STREAMS)):
            if i >= b: break
            yield i

def gen_streams(d, label, state, depth):
    """The programs in d's streams (GEN_STREAMS): each sniffed (GEN_SNIFF bytes), decoded whole when it shows a sign of programs (gen_sign), and searched as a buffer of its
    own (gen_buffer), against the file's budget (state.left): every decode is charged, and a stream is decoded whole only within what is left of it. A candidate inside a
    stream already decoded is skipped"""
    out, past, mv = Held(), 0, memoryview(d)
    tail = ProgramTail(gen_ctl, gen_stage)
    over = f'its streams decode to more than {GEN_SPACE} times the file'
    for i in gen_stream_starts(d):
        if i < past: continue
        r = gen_decode(mv[i:], GEN_SNIFF)
        if r is None: continue
        if isinstance(r, str):
            if not gen_chance(d, i, GEN_SNIFF): state.short.append(f'{label}@{i:#x}: {r}')
            continue
        p, n = r; state.left -= len(p)
        if state.left < 0: state.short.append(f'{label}: {over}'); break
        last = past
        if n is not None: past = i + n
        sign = state.whole or gen_sign(p) or GLSLC in p or (n is not None and p.endswith(PREFIXES)) or (tail.pending and i - last <= 8)
        if sign and n is None:
            cap = min(GEN_STREAM, state.left)
            r = gen_decode(mv[i:], cap)
            if isinstance(r, tuple): state.left -= len(r[0])
            if not isinstance(r, tuple) or r[1] is None:
                # zlib's header is two bytes, which a program's code holds by chance, and what follows can decode for more than GEN_SNIFF and even start like an SPH (Metroid
                # Prime 4: 13 times in 384,640 stages). So one inside a buffer whose end is missing is said only when it shows a control section of its own (gen_chance), also
                # where every stream is read whole. A buffer that starts with the header is a stream
                if gen_chance(d, i, cap, r): continue
                state.short.append(f'{label}@{i:#x}: ' + (r if isinstance(r, str) else 'a stream that stops decoding' if r is None else 'a stream that ends before its end' if len(r[0]) < cap
                                                         else f'a stream that decodes to more than {GEN_STREAM >> 20} MiB' if cap == GEN_STREAM else over))
                if state.left <= 0: break
                continue
            p, n = r; past = i + n
        if tail.pending and not adjacent(d, last, i, n, len(p)):
            for part, where in tail.finish(state.short): out += gen_buffer(part, where, state, depth + 1)
        if sign and p:
            for part, where in tail.feed(p, f'{label}@{i:#x}'): out += gen_buffer(part, where, state, depth + 1)
        elif state.probes and n is not None and not i and past == len(d) and not state.ordinary:
            # A file that is one complete stream may hold raw deflate, with no visible shader or compression marker.
            # Only use bytes already decoded by the ordinary reader. Never expand a larger frame on a guess.
            # An archive's many small streams are not tried: EVERSPACE's paks spent all the file's trials on them.
            gen_unmarked(p, f'{label}@{i:#x}', state, depth + 1, [])
    for part, where in tail.finish(state.short): out += gen_buffer(part, where, state, depth + 1)
    return out

class Held(list):
    """Programs (where, stage, control, code) with each control section and code area held once. Metroid Prime 4: Beyond's OunceMaterialOverrides.pak.patch repeats its programs in
    every material: kept as they came they filled 3.5 GB, and Android gives a process no more than 65,530 mappings, which that many blocks of 16 KB and more use up"""
    def __init__(self): super().__init__(); self.held = {}
    def append(self, p): super().append((p[0], p[1], self.held.setdefault(p[2], p[2]), self.held.setdefault(p[3], p[3])))
    def extend(self, progs):
        for p in progs: self.append(p)
    def __iadd__(self, progs): self.extend(progs); return self

# Only the parent spends the split's allowance. A worker can reject a header without inflating anything.
_PROBE_WORKER = contextvars.ContextVar('probe_worker', default=False)

UNMARKED_LIMIT = 'unmarked stream'   # a file's search of last resort that ended at a limit and had found no program

def gen_trial_frames(d, state, trial, visit):
    """Wrapped streams inside a trial pay for failures and output from the same allowance."""
    budget, past, found = state.probes, 0, False
    for i in gen_stream_starts(d):
        if i < past: continue
        where = trial(i)
        if d[i:i + 4] == LZ4_FRAME_MAGIC:
            try: frame = lz4_frame(memoryview(d)[i:], budget=budget)
            except ValueError: continue
            if not frame: continue
            data, n = frame
            past = i + n
        else:
            zs = None
            if d[i:i + 4] == ZSTD_MAGIC:
                h = d[i:i + 32]
                if zs_frame_ok(h):
                    # Single-segment frames use their content size as the window.
                    if h[4] & 32: large = frame_size(h) > 1 << unmarked.WINDOW_LOG
                    else: large = h[5] > (unmarked.WINDOW_LOG - 10) << 3
                    if large: raise unmarked.Limit('zstd window')
                try: zs = zstd_mod()
                except SystemExit as e:
                    state.short.append(unreadable_why(e, where))
                    state.invalid += 1
                    continue
            frame = unmarked.inflate(d, i, budget, 15 if d[i] == 0x78 else 31, zs)
            if not frame: continue
            data, past = frame
        if visit(data, where): found = True
    return found


def gen_unmarked(d, label, state, depth, marks, nested=False):
    """Last resort on a provisional scan. A successful block chain skips its own markers, including the other stages.
    Nested decodes use the same file and search budgets. Never send speculative output to arbitrary archive readers."""
    budget = state.probes
    if budget.short or len(d) < 16: return
    budget.left = min(budget.left, max(0, state.left))
    def trial(at):
        if (split_config.IN_WORKER or _PROBE_WORKER.get()) and not unmarked.try_ahead(): raise ForParent
        if depth >= GEN_NEST: raise unmarked.Limit(f'streams nested more than {GEN_NEST} deep')
        return f'{label}@{at:#x}'

    def visit(data, where, joined=False):
        if not data: return False
        before, invalid, lost = len(state.extra), state.invalid, state.lost
        inner = []
        got = gen_loose(data, where, (), state, budget=budget, marks=inner)
        if got:
            stages = [(w + '#unmarked', st, ctl, code) for w, st, ctl, code in got]
            state.extra.extend(raw_pieces.paired(data, where, stages) if joined else stages)
        elif state.invalid == invalid: gen_unmarked(data, where, state, depth + 1, inner, True)
        if state.lost != lost: state.invalid += 1   # incomplete controls in the newly decoded stream itself
        return len(state.extra) > before

    try:
        past = previous = 0
        found = False
        if nested and gen_trial_frames(d, state, trial, visit): return
        if raw_pieces.run(d, budget, trial, visit, state.short, ProgramTail(gen_ctl, gen_stage)): return
        for m in marks:
            if m < past: continue
            # A block starting before the previous marker and ending after this one was already tried.
            lo = max(past, m - unmarked.BACK, previous - 16)
            previous = m
            budget.marker(m - lo)
            for p, order, gap in unmarked.lengths(d, lo, m, budget):
                where = trial(p + gap)
                data, end = unmarked.lz4_chain(d, p, order, gap, budget)
                if end > m and visit(data, where):
                    past, found = end, True
                    break
        # gen_headers switched to ordinary controls only, even if some of the marks were inside a chain.
        if len(marks) > unmarked.FILE_MARKS: raise unmarked.FileLimit('file LZ4 marker search')
        if not found:
            past = 0
            for at in unmarked.offsets(d):
                if at < past: continue
                where = trial(at)
                frame = unmarked.inflate(d, at, budget)
                if not frame: continue
                if frame[1] == len(d):
                    if visit(frame[0], where): return
                else:
                    past = raw_pieces.direct(d, frame, where, budget, visit, state.short, ProgramTail(gen_ctl, gen_stage))
    except unmarked.Limit as e:
        if nested: raise
        # Programs found before the limit say that more may follow: that counts as an unreadable part. Without one it is a chance match (split)
        budget.short = f'{label}: {"shader" if budget.programs < unmarked.FILE_PROGRAMS else UNMARKED_LIMIT} budget exhausted ({e})'
        if isinstance(e, unmarked.FileLimit) and not state.short and budget.programs == unmarked.FILE_PROGRAMS:
            budget.file_limit = label

def gen_buffer(d, label, state, depth, readers=True, loose=True, known=()):
    """The programs the generic finder finds in d: the readers that go by a magic anywhere (scan_blob, whole GLSLC outputs) when readers, then the control sections
    they did not take (gen_loose) when loose, then d's streams (gen_streams). A reader that stops inside it is a part not finished (state.short); what it found stays"""
    if depth > GEN_NEST: state.short.append(f'{label}: streams nested more than {GEN_NEST} deep'); return []
    out = Held()
    if readers:
        try:
            scan_blob(d, label, out)
            if not out and holds(d, b'\x91\x68\x86\x19'): out += glslc_shaders(d, label, need=False)
        except DecoderServiceError: raise
        except (Exception, SystemExit) as e: state.short.append(unreadable_why(e, label))   # a reader's red line, or what it raised on bytes it does not know
    invalid = state.invalid
    marks = [] if state.probes and not state.ordinary and not out else None
    if loose:
        records = gen_loose(d, label, set(known) | {key_ctl(c) for _, _, c, _ in out}, state, marks=marks)
        if records and records[0][0].endswith('#indexed'):
            state.extra += records
            marks = None
        else: out += records
    if out: state.ordinary = True
    before = len(state.extra) if state.probes else 0
    out += gen_streams(d, label, state, depth)
    if marks is not None and not out and state.invalid == invalid and len(state.extra) == before:
        gen_unmarked(d, label, state, depth, marks)
    return out

def gen_table(d, label, state, pieces):
    """Use a verified directory to reach stored pieces and headers beyond the sniff."""
    tail, out = ProgramTail(gen_ctl, gen_stage), Held()
    for start, stored, raw in pieces:
        where = f'{label}@{start:#x}'
        if raw > min(state.left, GEN_STREAM):
            state.short.append(f'{where}: piece exceeds decode budget')
            break
        state.left -= raw
        if stored == raw:
            data = d[start:start + stored]
        else:
            frame = gen_decode(memoryview(d)[start:start + stored], raw)
            if not isinstance(frame, tuple) or frame[1] != stored or len(frame[0]) != raw:
                for part, origin in tail.finish(state.short): out += gen_buffer(part, origin, state, 1)
                state.short.append(f'{where}: invalid compressed piece')
                continue
            data = frame[0]
        for part, origin in tail.feed(data, where): out += gen_buffer(part, origin, state, 1)
    for part, origin in tail.finish(state.short): out += gen_buffer(part, origin, state, 1)
    return out

def generic_programs(d, label, readers=True, loose=True, known=(), whole=False, *, part=False, pieces=None):
    """The generic finder over one file's bytes (or a part a reader gives it) → (programs, why it did not finish or None). A program of the other NVN generation than the
    game's SDK (DM_SPLIT_NVN, set by split from the ExeFS sdk module) is left out: Metroid Prime 4: Beyond's MaterialArchive.arc holds each of its 1,740 programs twice, as
    NVN2 and as the Switch 1's NVN, and the game, built for the Switch 2, asks only for the first; translating both would double what Prepare builds"""
    state = GenState(len(d), whole)
    state.discovery = True
    if loose and not known:
        state.probes, state.extra = unmarked.current(), Held()
        state.probes.left = min(state.probes.left, state.left)
        state.probes.stream = min(state.probes.stream, GEN_STREAM)
    progs = gen_table(d, label, state, pieces) if pieces is not None else gen_buffer(d, label, state, 0, readers, loose, known)
    added = state.probes and not progs
    if state.probes:
        if added: progs = state.extra
        if state.probes.short: state.short.insert(0, state.probes.short)
    gen = os.environ.get('DM_SPLIT_NVN')
    if gen in ('1', '2'):
        keep = [p for p in progs if nvn2_ctl(p[2]) == (gen == '2')]
        if len(keep) < len(progs): print(f'{label}: the generic program finder left out {len(progs) - len(keep)} NVN{"" if gen == "2" else "2"} program stage(s): the game is built for NVN{"2" if gen == "2" else ""}', flush=True)
        progs = keep
    ok = []
    for p in progs:
        if why := gen_why(*p[1:], probe=added):
            print(f'[RED] {p[0]}: {why}; left out', flush=True)
            state.short.append(f'{p[0]}: {why}')
            if added: state.invalid += 1
        else: ok.append(p)
    if added and part and state.probes.parts is not None:
        # An earlier speculative hit in an archive must not get ahead of its later ordinary records.
        state.probes.parts.extend(ok)
        ok = []
    why = state.finish(label)
    # gen_more only reports leftover controls. A failed reader's fallback still checks why.
    if state.invalid: unmarked.current().issue = why
    return ok, why

def gen_why(st, ctl, code, *, probe=False):
    """Why a program the generic finder found (by a reader inside a stream, by its layout, in a Retro part) would stop the split or a later step, or None: a record that
    would not read back (record_problem), a compute shader's thread group of 0 (split_tables), or a graphics, task or mesh code area shorter than 0x80 bytes (NVN's code
    header and SPH, NVN2's SPH: ps_inputs and mesh_facts read them)"""
    if why := record_problem(ctl, code): return why
    if st == 'cs' and probe:   # dmsh_build.job_for reads the driver layout or skips the padded code header
        if nvn2_ctl(ctl):
            if len(ctl) < 0xbc: return 'short NVN2 compute layout'
        elif code[:4] == CS_MAGIC and (len(code) <= 0x100 or any(code[0x30:0x100])): return 'invalid compute code header'
        if compute_facts(ctl)['shared'] > 0xffffffff: return 'invalid compute shared memory size'
    if st == 'cs': return None if len(ctl) >= (0x68 if nvn2_ctl(ctl) else 0x758) and all(compute_facts(ctl)['local']) else 'its thread group is 0'
    return None if len(code) >= 0x80 else 'its code area is shorter than its program header'

def gen_add(found, progs, dropped=None):
    """The generic finder's programs added to a scan's (a Shaders or a list), every one, so var_pairs sees each stage of each variation. A copy of a key found with other
    control or code bytes (the finder may take more of an NVN control section than a reader: the data GLSLC puts after it) is left out. The first copy stands in this scan.
    A ZIP range can request the labels of the affected variations in dropped."""
    have = {k: v[4][0] for k, v in found.uniq.items()} if isinstance(found, Shaders) else {skey(c, k): shader_sig(c, k) for _, _, c, k in found}
    for p in progs:
        k, sig = skey(p[2], p[3]), shader_sig(p[2], p[3])
        if have.setdefault(k, sig) != sig:
            if dropped is not None: dropped.add(p[0])
            print(f'[RED] {p[0]}: key {k} was found before with other control or code bytes; this copy is left out', flush=True)
        elif isinstance(found, Shaders): found.add_hashed(p, k, sig)
        else: found.append(p)
    return found

def gen_more(found, d, label, readers=False, loose=True):
    """What the generic finder adds to a scan of d that its readers made (scan_buffer, main): a part it did not finish is a red line, and the scan still counts, as before (no reader read it then either)"""
    known = {key_ctl(v[2]) for v in found.uniq.values()} if isinstance(found, Shaders) else {key_ctl(c) for _, _, c, _ in found}
    try: progs, short = generic_programs(d, label, readers, loose, known)
    except DecoderServiceError: raise
    except Exception as e: progs, short = [], f'{type(e).__name__}: {e}'   # the readers' result stands, as without the finder
    if short: print(f'[RED] {label}: the generic program finder left a part out and went on: {short}', flush=True)
    return gen_add(found, progs)

def generic_part(d, label):
    """A part a reader recognises as programs but cannot parse (snvn_shaders), read by the generic finder on a provisional profile → its programs ([] otherwise, as before).
    A part the finder could not finish stops the reader (red), so the whole file falls back to the finder and is counted unread if that fails too"""
    if not split_config.GENERIC: return []
    progs, short = generic_programs(d, label, whole=True, part=True)
    if short and unmarked.current().short: return progs   # the file stays unreadable, without dropping its other parts
    if short and label.startswith('main'): print(f'[RED] {label}: the generic program finder did not finish: {short}', flush=True)   # main has no file to fall back from: what was found stands (gen_more)
    elif short: red(f'{label}: the generic program finder did not finish: {short}')
    return progs

def generic_file(path, rel):
    """scan_file's fallback on a provisional profile: a whole file whose reader stopped, read by the generic finder instead, mapped (Metroid Prime 4's packs reach 3.9 GB)
    → (programs, why it did not finish or None)"""
    if split_config.IN_WORKER or _PROBE_WORKER.get(): raise ForParent   # hand it back before a traceback can keep a view of the mapping alive
    if not os.path.getsize(path): return [], None
    from romfs import mapped_bytes
    with open(path, 'rb') as f, mapped_bytes(f, split_limit=split_config.WORKER_FILE) as d:
        try: return generic_programs(d, '/' + rel, whole=True)
        except DecoderServiceError: raise
        except (Exception, SystemExit) as e: why = unreadable_why(e, rel)   # here, so the traceback's views of the map are gone before it closes
    return [], why
