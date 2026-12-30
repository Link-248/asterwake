"""Install the build's frame and ordinary stubs.

The ctx passed to FRAME_STEP, OPTIONS, STUBS and matched stub functions is a
SimpleNamespace. here() gives the next patch address and emit(w, kind=None)
appends one word. site(off, orig) checks the original hex bytes and rejects
conflicts with rewrite sites. put(off, words, why) writes and logs a cut.
address(off, lo_off=None) reads the address formed by an ADRP and its ADD,
load or store in the original text. The low instruction defaults to off + 4.
Function fingerprints mask the pages, so matched stubs recover globals here.
Matched stubs get base (function start), others (label to start or None) and
found (the anchored find result). The defaults are 0, {} and None.

FRAME_STEP and OPTIONS also get state (page offset), build_id (full hex),
counter(reg, off) to emit a cntpct gate, and writable render_scale, step_max,
oot_patches (initially 0) and capabilities (empty set). render_scale is the
largest supported scale (1 only lowers the resolution). step_max bounds the
number of vsyncs the game steps and the host pays back (0 uses FSTEP_MAX, 3).
capabilities.add(name) declares a launcher feature like CAPABILITIES.

Ordinary STUBS may set fps_ready (initially False) once required timing corrections are installed.
"""
import struct
import types

from rewrite_gates import emit_registered_gate


def stub_address(ORIG_TEXT, off, what, lo_off=None):   # ADRP and its low instruction (adjacent unless explicitly supplied), read from the original text
    lo_off = off + 4 if lo_off is None else lo_off
    assert lo_off > off and not (off | lo_off) & 3, f'{what}: invalid address instruction offsets'
    a, b = struct.unpack_from('<I', ORIG_TEXT, off)[0], struct.unpack_from('<I', ORIG_TEXT, lo_off)[0]
    assert a & 0x9f000000 == 0x90000000, f'{what}: no adrp at {off:#x}'
    imm = (((a >> 5) & 0x7ffff) << 2 | (a >> 29) & 3) << 12
    page = (off & ~0xfff) + (imm - (1 << 33) if imm & 1 << 32 else imm)
    assert (b >> 5) & 31 == a & 31, f'{what}: the low instruction at {lo_off:#x} does not use the adrp register'
    if b & 0xffc00000 == 0x91000000: return page + ((b >> 10) & 0xfff)                       # add xD, xN, #imm
    assert b & 0x3b000000 == 0x39000000, f'{what}: no add, load or store after the adrp at {off:#x}'
    return page + ((b >> 10) & 0xfff) * (1 << (b >> 30)) * (16 if b & 0x04800000 == 0x04800000 and b >> 30 == 0 else 1)   # scaled by the access size (q: 16)


def install_stubs(rw):
    IMG, kinds, windows = rw.img, rw.kinds, rw.windows
    # ---- Frame step in whole vsyncs (the mains whose patch file has FRAME_STEP: The Legend of Zelda: Tears of the Kingdom 1.4.3, Breath of the Wild 1.9.0, Hyrule Warriors: Age of Calamity 1.3.0,
    # Paper Mario: The Thousand-Year Door 1.0.1 and ASTRAL CHAIN 1.0.1; host only) ----
    # The games step their game time by a whole number of vsyncs (1/60 s) per frame that their own interval logic picks. With the stubs the host picks it (hle_nvn.c fstep_tick,
    # nvn_fstep.h): the step is the number of vsyncs the host keeps the frame on screen (1 = 60 fps, 2 = 30 when 60 does not hold), plus one while the game is behind real time after
    # a late frame, so motion is even and game time = real time. The steps stay values the games' own logic uses (1 to 3). Age of Calamity's updates are not held by the presents:
    # its stubs run them at the cap, and the host only paces its presents (its patches.py).
    # State page = the page after the key page (zero in the file, read-write in both loaders): +0 float target fps written by the loader (fps_target, DM_FPS_TARGET; 0 = every stub
    # runs the original instructions), +4 30 fps movie/cinematic flag, +8 double lead (TOTK), +0x10 float render scale (TOTK, BotW), +0x18 double game seconds (TOTK),
    # +0x20 u32 step in vsyncs (host; 0 = not decided yet), +0x24 u32 a step the game fixes itself (BotW's VFR override; 0 = none), +0x28 u32 AoC's vsyncs per update, marked by
    # its first stub (0 = off), +0x30 u64 vsyncs stepped (the stubs; logged by the host to check the game's speed). Ocarina's opt-in patches use +0x38 for flags
    # and +0x40 for the previous guest tick (this rules out using +0x40 for DYNAMIC_RESOLUTION with those patches). Stub bodies assembled with clang
    rw.fs_state_off = 0
    rw.step_max = 0   # n = the stubs give the game steps of at most n vsyncs (ctx.step_max): the fixups table says so (STEP_MAX n), and the host holds frames at most n vsyncs (nvn_fstep.h smax)
    rw.render_scale = 0   # n = the build has a render-scale stub (state +0x10) that takes scales up to n: the fixups table says so (RENDER_SCALE n), the loader holds DM_RENDER_SCALE to it and the launcher offers the setting up to it (titles/settings.tsv)
    rw.fs_capabilities = set()   # capabilities the frame step stubs declare (ctx.capabilities)
    rw.oot_patches = 0
    if rw.state_stubs:
        rw.fs_state_off = rw.key_page_off + 0x4000
        if rw.far:
            # The loader supplies zero-filled BSS/key pages for a front patch area.
            # Reserve the frame state after the key page there too; stubs reach it by ADRP.
            rw.image_size = rw.fs_state_off + 0x4000
        assert rw.fs_state_off % 0x1000 == 0 and (rw.far or rw.fs_state_off + 0x48 <= rw.patch_off) and not any(IMG[rw.fs_state_off:]), 'frame step state page'
    # What frame step and stub code (STUBS below) may write: a site whose original bytes match and that holds no rewrite site, the cuts list (<name>.cuts.tsv) that names it, and
    # data addresses read from the original text
    def stub_site(off, orig, what):
        ob = bytes.fromhex(orig)
        assert IMG[off:off + len(ob)] == ob, f'{what} original bytes mismatch {off:#x}: {bytes(IMG[off:off + len(ob)]).hex()}'
        for o in range(off, off + len(ob), 4):
            assert o not in kinds and not any(seg[0].address <= o < seg[-1].address + 4 for seg in windows), f'{what} site is a rewrite site {o:#x}'
    def stub_put(off, words, why, kind):
        old = bytes(IMG[off:off + 4 * len(words)])
        for i, w in enumerate(words): struct.pack_into('<I', IMG, off + 4 * i, w)
        rw.cuts.append((off, old.hex(), bytes(IMG[off:off + 4 * len(words)]).hex(), why)); rw.stat(kind)
    if rw.fs_state_off:   # the build's stubs (FRAME_STEP of its patches.py), or those placed by their function (MATCH_FRAME_STEP: ctx.base is its start)
        rw.use_area(0); fs = types.SimpleNamespace(here=rw.here, emit=rw.emit, site=lambda off, orig: stub_site(off, orig, 'frame step'),
                                                put=lambda off, words, why: stub_put(off, words, why + (' [function match]' if rw.fs_match else ''), 'frame_step'),
                                                state=rw.fs_state_off, render_scale=0, step_max=0, base=rw.fs_match[1] if rw.fs_match else 0, others=rw.fs_match[2] if rw.fs_match else {},
                                                found=rw.fs_match[3] if rw.fs_match else None, capabilities=set(), address=lambda off, lo_off=None: stub_address(rw.orig_text, off, 'frame step', lo_off),
                                                counter=lambda reg, off: emit_registered_gate(rw, 'cntpct', reg, off), build_id=rw.mod.build_id.hex(), oot_patches=0)
        rw.state_stubs(fs); rw.render_scale = fs.render_scale; rw.step_max = fs.step_max; rw.fs_capabilities = fs.capabilities; rw.oot_patches = fs.oot_patches

    # ---- Stubs (the modules whose patch file has STUBS of their build) ----
    # A fix of the game's own code that needs more instructions than its sites hold: STUBS[build ID](ctx) in its patches.py assembles them into the patch area and branches there from
    # its sites, with the frame step's ctx (here / emit / site / put / address, above) and no state page, so the host's pacing does not change (FRAME_STEP would also make the host take
    # the main for one with a frame step). A stub's code must hold nothing the rewriter would rewrite (x18, svc, tpidr, exclusive pairs), since it is not scanned.
    # Ori and the Will of the Wisps 1.2.1 serializes the users of Unity's shared constant-buffer table this way (its patches.py)
    STUBS = rw.patches['STUBS']
    if rw.build_id in STUBS or rw.stub_match:
        rw.use_area(0)
        st = types.SimpleNamespace(here=rw.here, emit=rw.emit, site=lambda off, orig: stub_site(off, orig, 'stub'),
                                  put=lambda off, words, why: stub_put(off, words, why + (' [function match]' if rw.stub_match else ''), 'stub'),
                                  address=lambda off, lo_off=None: stub_address(rw.orig_text, off, 'stub', lo_off),
                                  base=rw.stub_match[1] if rw.stub_match else 0, others=rw.stub_match[2] if rw.stub_match else {},
                                  found=rw.stub_match[3] if rw.stub_match else None, fps_ready=False)
        (rw.stub_match[0]['stub'] if rw.stub_match else STUBS[rw.build_id])(st)
        if st.fps_ready: rw.native_fps_blocked = False
    if rw.native_fps_blocked: print(f'[RED] {rw.name}: native frame target disabled: a required timing correction did not match')
