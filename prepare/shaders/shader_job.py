"""A shader of the package → the translator's job: the record in the package file, the program's code and constants, what its control section says, and the meaning of
the names the translator gives textures and samplers. vk_android_build.py builds the library with it."""
import collections, contextlib, mmap, os, re, struct, sys
import dmsh_abi as abi, dmsh_ampere
from archive_fields import read_window


RECORD_LIMIT = 16 << 20   # largest record eligible for a reuse proof
MARKER = re.compile(b'BTCDBTCD')


def _read_part(fd, direct, base, n):
    """[base:base + n] of the file in memory of our own. direct reads past the system's file cache and needs whole aligned blocks; what it does not give, fd reads"""
    gran = mmap.ALLOCATIONGRANULARITY
    data = mmap.mmap(-1, (n + gran - 1) // gran * gran)
    try:
        with memoryview(data) as view:
            at = 0
            while at < n:
                got = 0
                if direct is not None and at % gran == 0:
                    with contextlib.suppress(OSError), view[at:] as part: got = os.preadv(direct, [part], base + at)
                if not got:
                    with view[at:n] as part: got = os.preadv(fd, [part], base + at)
                if not got: raise OSError('short shader package read')
                at += got
        return data
    except BaseException:
        data.close()
        raise


@contextlib.contextmanager
def _file_parts(fd):
    """read(base, n) of a package. Each page of a mapped file the search touches counts as in use in the system's file cache, and on the phone's SD card (FUSE) it cannot be
    given back (posix_fadvise does nothing there). Pokemon Pokopia's 4.3 GB package filled the cache so on Resume, and Android ended the preparation with 8 GB available"""
    if not hasattr(os, 'O_DIRECT') or not hasattr(os, 'preadv'):   # macOS, Windows
        yield lambda base, n: mmap.mmap(fd, n, access=mmap.ACCESS_READ, offset=base)
        return
    try: direct = os.open(f'/proc/self/fd/{fd}', os.O_RDONLY | os.O_DIRECT)
    except OSError: direct = None   # a file system without it: an ordinary read, whose pages the system takes back first
    try: yield lambda base, n: _read_part(fd, direct, base, n)
    finally:
        if direct is not None: os.close(direct)


def record_windows(fd, size):
    """One window in memory with its base and local record offsets, including an end.
    Look seven bytes ahead for split markers. Go back to the last marker too if
    that record can still qualify for a proof. For larger records its local offset
    can be negative. The absolute offsets still count them in the package index."""
    window = read_window()
    last = None
    with _file_parts(fd) as read:
        for start in range(0, size, window):
            end = min(size, start + window)
            left = last if last is not None and start - last <= RECORD_LIMIT else start
            base = left - left % mmap.ALLOCATIONGRANULARITY
            pos = start if last is None else max(start, last + 8)
            n = min(end + 7, size) - base
            with read(base, n) as data:
                offsets = [m.start() for m in MARKER.finditer(data, pos - base, n)]
                if last is not None: offsets.insert(0, last - base)
                if not offsets: continue
                last = base + offsets[-1]
                if end == size: offsets.append(size - base)
                if len(offsets) > 1: yield base, data, offsets


def record_index(path):   # → (an open descriptor, the offsets of the package's records and its end): record k is bytes offsets[k]..offsets[k + 1]
    fd = os.open(path, os.O_RDONLY)
    try:
        n = os.fstat(fd).st_size
        offsets = []
        for base, _, starts in record_windows(fd, n):
            starts.pop()
            if base: offsets.extend(base + a for a in starts)
            else: offsets.extend(starts)
        offsets.append(n)
        return fd, offsets
    except BaseException:
        os.close(fd)
        raise


def load_pairs(game, package):
    pairs = collections.defaultdict(set)
    for table in ('shader_pairs.tsv', 'pso_pairs.tsv'):
        path = str(game.table(table))
        if table == 'pso_pairs.tsv' and not os.path.isfile(path):
            path = os.path.join(os.path.dirname(os.path.abspath(package)), table)   # the split's copy for profiles predating this table
        if table == 'pso_pairs.tsv' and not os.path.isfile(path): continue
        with open(path) as f:
            for ln in f:
                if ln.strip() and not ln.startswith('#'): v, p = ln.split(); pairs[v].add(p)
    return pairs


def build_keys(want, locations, pairs):
    """A partial vertex build needs its available paired pixel shaders before padding; a full build keeps every shader."""
    return sorted(set(want) | {ps for vs in want for ps in pairs.get(vs, ()) if ps in locations}) if want else sorted(locations)


def vertex_ab(key, code, ctl):
    """Merge Maxwell's type-0 VertexA and type-1 VertexB. Control +0x748 lists each part's SPH offset and length from the SPH.
    The hardware runs A before B. Redirect A's EXIT with CC T to B and merge the SPH's flags, I/O maps and local memory sizes. In the records
    checked, B does not load A's generic outputs and neither part uses absolute or table jumps. Return the combined code and c1, or None for a single program."""
    if len(code) < 0x80 or len(ctl) < 0x760 or code[:4] != bytes.fromhex('78563412'): return None
    w0 = struct.unpack_from('<I', code, 0x30)[0]
    if w0 & 0x1f != 1 or (w0 >> 10) & 0xf != 0: return None
    a_sph, a_len, _, b_sph, b_len, _ = struct.unpack_from('<6I', ctl, 0x748)
    if not any((a_sph, a_len, b_sph, b_len)): return None   # one program of shader type 0, no part B: translated as it is (Ryujinx reads type 0 as a vertex shader)
    bw0 = struct.unpack_from('<I', code, b_sph)[0] if 0x80 <= b_sph <= len(code) - 0x50 else 0
    c1o = struct.unpack_from('<I', ctl, 0x700)[0]
    a_end, b_end = a_sph + a_len, b_sph + b_len
    if (a_sph != 0x30 or not a_end <= c1o <= b_sph or b_end > len(code)
            or bw0 & 0x1f != 1 or (bw0 >> 10) & 0xf != 1
            or a_len < 0x50 or b_len < 0x50 or (a_len - 0x50) % 32 or (b_len - 0x50) % 32):
        sys.exit(f'[RED] {key}: vertex shader of shader type 0 without a VertexB part in the expected place (control +0x748 {a_sph:#x} {a_len:#x} {b_sph:#x} {b_len:#x}, +0x700 {c1o:#x})')
    # Catherine puts B's 0x30-byte header at +0x700's offset and c1 after B. Borderlands uses the offset for c1 before B.
    trailing = code[b_end:]
    if c1o + 0x30 == b_sph:
        c1 = trailing
    else:
        if any(trailing):
            sys.exit(f'[RED] {key}: two-part vertex shader whose part B carries constants of its own: a merged program has one c1')
        c1 = code[c1o:b_sph]
    sa, sb = list(struct.unpack_from('<20I', code, a_sph)), list(struct.unpack_from('<20I', code, b_sph))
    sph = [sb[0] | sa[0] & ~(0xf << 10)] + [max(sa[i] & 0xffffff, sb[i] & 0xffffff) | sb[i] & ~0xffffff for i in (1, 2, 3)] + [sb[4]] + [sa[i] | sb[i] for i in range(5, 20)]
    a = bytearray(code[a_sph + 0x50:a_end]); b = code[b_sph + 0x50:b_end]
    for o in range(0, len(a), 8):
        if o % 32 == 0: continue   # the scheduling word of each group of three instructions
        ins = struct.unpack_from('<Q', a, o)[0]
        if ins >> 52 == 0xe30 and ins & 0x1f == 0xf:   # EXIT with CC T (any predicate) → BRA to part B, keeping the predicate and CC bits; the offset counts from the next instruction
            struct.pack_into('<Q', a, o, 0xe24 << 52 | ((len(a) - (o + 8)) & 0xffffff) << 20 | ins & 0xfffff)
    return code[:0x30] + struct.pack('<20I', *sph) + bytes(a) + b, c1


def early_fragment_tests(ctl, code):
    """Early fragment tests: control +0x718 of a pixel shader (the NVN driver's control accessor reads that byte beside the other fragment flags at +0x719..+0x71d, the same accessor in
    the sdk of all 21 games here; Ryujinx gets it as the 3D engine's EarlyZForce). On the Switch such a shader is tested against depth before it runs; Metal otherwise tests a shader that
    stores to memory after it, and the late depth differs by an ulp from a prepass's along contours, so an EQUAL pass fails there (MacNativeGames ae8f4f4: Tears of the Kingdom's dotted
    lattice on the Great Sky Island; 1,677 of its 13,646 pixel shaders set it, none writes depth). A shader whose SPH (code, after the 0x30 header) writes depth (word 19 bit 1, OmapDepth)
    is left as it is: tested early, the depth it computes would not be the one tested. NVN2 keeps the byte at +0x5b (its driver turns the same 3D engine method, 0x210, on from it;
    PRAGMATA sets it on 95 of the 249 pixel shaders its first scenes ask for)"""
    flag = 0x5b if dmsh_ampere.is_nvn2(ctl) else 0x718
    return len(ctl) > flag and ctl[flag] != 0 and len(code) >= 0x50 and not struct.unpack_from('<I', code, 19 * 4)[0] & 2


def tf_layout(key, ctl):
    """Decode the four feedback streams in the program's control section.
    Each stream has up to 128 output-location bytes and matching component-count
    bytes, captured from x on and interleaved in that order. Pokémon Legends:
    Z-A uses one output per stream, Tropical Freeze two in one stream, and
    Xenoblade Chronicles 3 uses up to eleven.
    Unknown layouts are reported and left without a capture entry."""
    strides = struct.unpack_from('<4H', ctl, 0x6dc)
    if not any(strides): return None
    out = []
    for b in range(4):
        if not strides[b]: out.append([]); continue
        count = ctl[0x6e8 + b]
        locs = list(ctl[0xdc + 0x80 * b:0xdc + 0x80 * b + count])
        sizes = list(ctl[0x4dc + 0x80 * b:0x4dc + 0x80 * b + count])
        if not 1 <= count <= 128 or any(not 0x20 <= x < 0x40 for x in locs) or any(not 1 <= n <= 4 for n in sizes) or strides[b] != 4 * sum(sizes):
            print(f'[RED] {key}: transform feedback buffer {b} has a layout of unknown form (stride {strides[b]}, outputs {locs}, components {sizes}): no capture entry point; see tf_layout', flush=True)
            return None
        out.append({'stride': strides[b], 'outputs': [[o - 0x20, n] for o, n in zip(locs, sizes)]})
    return out


def job_for(key, name, rec, w, facts):
    ci = rec.find(bytes.fromhex('34127698')); code = rec[0x38:ci]; stage = name[:2]
    extra = {}
    if dmsh_ampere.is_nvn2(rec[ci:]):
        # NVN2 (Switch 2): Ampere code (a 0x80-byte SPH for the graphics stages, then the instructions, control +0x38 long), which the translator's Ampere
        # frontend reads (job arch sm86); its c1 segment lies between control +0x40 and +0x44. The NVN control fields the steps below read (VertexA / B,
        # transform feedback) are not in an NVN2 section
        c1 = dmsh_ampere.c1_segment(rec[ci:], code)
        code = code[:dmsh_ampere.inst_len(rec[ci:])]
        extra['arch'] = 'sm86'
        # compute lays out its driver constants in c[0] per shader: the control section gives both push blocks' word counts (+0xa9, +0xaa), counts its uniform buffer, storage
        # buffer, texture, separate texture and separate sampler entries (+0xb1, +0xb2, +0xb3, +0xb4, +0xb5; images, +0xb6, come last) and gives the size (+0xba);
        # the translator maps them to c[24] and NVN's fixed tables (InstEmitAmpere.cs AMapC0). Graphics keeps NVN's tables
        if stage == 'cs' and any(rec[ci + 0xab:ci + 0xb1]): extra['push_blocks'] = [n * 4 for n in rec[ci + 0xab:ci + 0xb1]]   # blocks 2 to 7, likewise in words, only where one is used
        if stage == 'cs': extra['nvn2_cs'] = [rec[ci + 0xb1], rec[ci + 0xb2], rec[ci + 0xb3], struct.unpack_from('<H', rec, ci + 0xba)[0], rec[ci + 0xa9] * 4, rec[ci + 0xb4], rec[ci + 0xb5], rec[ci + 0xaa] * 4] \
            + ([rec[ci + 0xb6], rec[ci + 0xb7]] if rec[ci + 0xb7] else [])   # ray tracing structures, after the images; named only where there are any, so no other shader's job changes
        else:
            # Block zero is shared. The next five graphics blocks are the stages' own buffer tables, 6 and 7 any stage's.
            extra['stage_bank'] = {'vs': 25, 'ts': 25, 'hs': 26, 'ms': 26, 'ds': 27, 'gs': 28, 'ps': 29}[stage]
    else:
        c1o, c1t = struct.unpack_from('<2I', rec, ci + 0x700)   # control segment +0x700: c1 relative to the start of the instruction area, +0x704: total length of the instruction area (c1 = what lies between the two; lengths across the whole library are 0 / 256 / 512 / 768)
        c1 = rec[0x38 + c1o:0x38 + c1t]
        ab = vertex_ab(key, code, rec[ci:]) if stage == 'vs' else None
        if ab: code, c1 = ab
        if stage != 'cs': code = code[0x30:]   # strip the 0x30 header (the 0x50 SPH after it is read by the translator itself)
        elif code[:4] == bytes.fromhex('79563412'):
            # Compute in this game has a header (magic 0x12345679; D2R's package records have none): 0x30 header + zero padding, instructions start at code area +0x100 (measured on all 71; the BRA-to-self and the control words are 32-byte aligned to this start).
            # Stripping only 0x30 made the translator decode from +0x30: the control word every 32 bytes is off by 0x10 and the jump tables of indirect BRX (relative to the program start) are all misplaced → particle / post-effect compute shaders loop forever and hang the GPU.
            if any(code[0x30:0x100]): sys.exit(f'[RED] {key}: compute code area +0x30..+0x100 is not all zero, so the instructions do not start at +0x100')
            code = code[0x100:]
        tf = tf_layout(key, rec[ci:]) if stage in ('vs', 'gs') else None
        if tf: extra['tf'] = tf
    if stage == 'ps' and early_fragment_tests(rec[ci:], code): extra['early_fragment_tests'] = True
    cp = os.path.join(w, key + '.bin')
    with open(cp, 'wb') as f: f.write(code)
    j = {'key': key, 'stage': stage, 'code': cp, 'tex': {}, 'img': {}, 'attr': {}, 'fout': {}, 'c1': c1.hex(), **extra,
         'debug': os.environ.get('XLATE_DEBUG', '1') != '0', 'reduced': os.environ.get('XLATE_REDUCED', '1') == '1'}   # translation options (see dmsh_xlate/Program.cs); relaxed precision is on by default (GPU float last-bit error does not enter game state)   # c1: used by the translator to read indirect jump tables
    if key not in facts: j['no_facts'] = True; return j, c1   # not in the answer table: queries use defaults (listed separately in the summary)
    j.update(facts[key])
    return j, c1


def decode_tex(name):
    """fp_t_cb{slots}_{handle} / fp_t_tcb_{handle}: texture slot, sampler slot (Ryujinx TextureHandle encoding; c[2] handle table). Handle type 3 (SeparateConstantSamplerHandle) carries a constant
    sampler ID instead of a second offset, so only the first offset can name the texture (const_sampler gives the ID)"""
    m = re.match(r'[a-z]+_[ti]\w*?_(?:cb(\d+)|tcb)_([0-9A-F]+)', name)
    if not m: return None
    slots = int(m.group(1)) if m.group(1) else -1; h = int(m.group(2), 16)
    tb = (slots & 0xffff) if slots >= 0 else 2; sb = ((slots >> 16) - 1) if slots >= 0 and (slots >> 16) else tb
    o0, o1, ty = h & 0x3fff, (h >> 14) & 0x3fff, h >> 28
    def slot(word, base, cb): return (word * 4 - base) // abi.C2_ROW if cb == 2 and word * 4 >= base and (word * 4 - base) % abi.C2_ROW == 0 else None
    words = [o0] + ([o1] if ty else [])
    texture_words = [o0] if ty in (2, 3) else words
    if re.match(r'[a-z]+_i', name):   # image
        return next((slot(x, abi.C2_IMG, tb) for x in texture_words if abi.C2_IMG <= x * 4 < abi.C2_IMG + abi.C2_ROW * abi.C2_IMG_SLOTS and slot(x, abi.C2_IMG, tb) is not None), None), None, ty
    t = next((slot(x, abi.C2_TEX, tb) for x in texture_words if slot(x, abi.C2_TEX, tb) is not None and x * 4 < abi.C2_SEPTEX), None)
    if t is None: t = next((abi.SEPTEX_SLOT0 + slot(x, abi.C2_SEPTEX, tb) for x in texture_words if slot(x, abi.C2_SEPTEX, tb) is not None and x * 4 < abi.C2_SAMP), None)
    s = next((slot(x, abi.C2_SAMP, sb) for x in words if x * 4 >= abi.C2_SAMP and slot(x, abi.C2_SAMP, sb) is not None), None) if ty != 3 else None
    return t, s, ty


def const_sampler(name):
    """The constant sampler ID of a type-3 handle (fp_t_cb65538_3041005C: the texture handle at c2 word 0x5C ORed with sampler 0x104), or None"""
    m = re.match(r'[a-z]+_t\w*?_(?:cb(\d+)|tcb)_([0-9A-F]+)', name)
    if not m: return None
    h = int(m.group(2), 16)
    return (h >> 14) & 0x3fff if h >> 28 == 3 else None


def decode_ubo_tex(name, c2_sampler=True, push=False):
    """Bindless texture: the handle is written by the game into its own uniform buffer (fp_t_cb7_2A = c[7] word 0x2A). Returns (texture: (uniform slot, byte offset), sampler: (slot, offset));
    handle type 0 = combined handle (one 32-bit word: low 20 bits texture ID, high 12 bits sampler ID), 1 = the sampler handle is in another word (its slot is the high 16 bits of slots − 1). This game's whole library uses only type 0 (1850 shaders)
    Type 3: the sampler is a constant ID (Monster Hunter Rise: a texture handle at c[5] word 0x28 with sampler 0x104); the sampler part is then ('id', ID). A separate sampler in c2 gives ('c2', slot) for sampled textures."""
    m = re.match(r'[a-z]+_t\w*?_cb(\d+)_([0-9A-F]+)', name)
    if not m: return None
    slots, h = int(m.group(1)), int(m.group(2), 16)
    tb = slots & 0xffff; sb = (slots >> 16) - 1 if slots >> 16 else tb
    o0, o1, ty = h & 0x3fff, (h >> 14) & 0x3fff, h >> 28
    def valid(bank): return 3 <= bank <= 16 or (push and bank == abi.PUSH_BANK)
    if ty == 1 and valid(tb) and sb == 2 and c2_sampler:
        # Only the second word addresses the separate sampler table. The first addresses the game UBO.
        slot, rem = divmod(o1 * 4 - abi.C2_SAMP, abi.C2_ROW)
        if rem == 0 and 0 <= slot < abi.C2_SEP_SLOTS:
            return (tb - 3, o0 * 4), ('c2', slot)
    if not valid(tb) or ty not in (0, 1, 3) or (ty == 1 and not valid(sb)): return None
    return (tb - 3, o0 * 4), (('id', o1) if ty == 3 else (sb - 3, o1 * 4) if ty else (tb - 3, o0 * 4))


def c2_array(name, ty):
    """An array of handles in the driver table c2 that the shader indexes at run time (Ryujinx's texture array from a buffer, here bank 2: <stage>_t<type>_cb<slots>_<handle>, declared
    array<element, n>, one element per c2 handle word; the index is the handle's byte offset ÷ 8). Luigi's Mansion 3: 586 pixel shaders sample their shadow cascades from
    array<texture2d_array<float>, n> fp_t2das_cb2_0, the index (0x80 + a cascade offset) ÷ 8. Handle type 1 ORs one fixed separate sampler word into every element's handle:
    EA SPORTS FC 27's lights, fp_t2d_cb196610_10570000 (texture words from c2 byte 0, the sampler word at c2 byte 0x570), indexed by separate texture i at element 45 + i.
    → (the c2 byte offset of element 0 (element k = the handle at that offset + 8k), the c2 byte offset of the sampler word or None), or None"""
    m = re.fullmatch(r'[a-z]+_t\w*?_cb(\d+)_([0-9A-F]+)', name[:-5] if name.endswith('Smplr') else name)
    if not m or not ty.startswith('array<'): return None
    slots, h = int(m.group(1)), int(m.group(2), 16)
    if h >> 28 == 0 and slots == 2: return (h & 0x3fff) * 4, None
    if h >> 28 == 1 and slots & 0xffff == 2 and (slots >> 16) - 1 == 2: return (h & 0x3fff) * 4, ((h >> 14) & 0x3fff) * 4
    return None
