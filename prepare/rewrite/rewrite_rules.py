"""Build registrations, variant and function matches, and original-byte checks."""
import glob
import importlib.util
import os
import version_gates

TOOLS = os.path.dirname(os.path.abspath(__file__))
# ---- Registered patches of particular builds, keyed by NSO build ID: prepare/rewrite/sdk_patches.py (Nintendo SDK module builds, which several games can ship) and titles/<id>/patches.py
# (a game's own modules: its profile's builds). Every file is loaded, whatever the game, so a module gets the patches of its build wherever it comes from; a build ID claimed twice stops the rewrite.
# A file may define:
#   CUTS = {build ID: [(offset, original bytes, new bytes, reason)]}: before rewriting, the original bytes are asserted one by one and any mismatch aborts (listed in <name>.cuts.tsv)
#   OBS = {build ID: [(offset, number, original instruction word, reason)]}: observation gates. Numbers match OBS_* in the host's hle.h; the original instruction must be position
#     independent (no PC-relative / branch / anything involving x18 or tpidr), asserted offline; when the host has no callback attached the gate block goes in and out once and returns
#   FRAME_STEP = {build ID: function(ctx)}: the frame step stubs of a main ("Frame step in whole vsyncs" in rewrite_stubs.py)
#   STUBS = {build ID: function(ctx)}: code a fix needs in the patch area, branched to from its sites ("Stubs" in rewrite_stubs.py)
#   MATCH_STUBS = {module: [rule, ...]}: STUBS placed by the same function matcher as MATCH_FRAME_STEP, without a frame-step state page. A rule with fps_required=True disables
#     native engine frame targets unless its stub sets ctx.fps_ready=True after installing every required correction; an unmatched future build keeps its original speed.
#   MATCH_FRAME_STEP = {'main': [{name, size, fingerprints, stub}, ...]}: the frame step stubs of any main without FRAME_STEP, placed by the function they patch (nso_match.locate_stub:
#     one complete unwind function of that size and fingerprint, or no stubs and a red line); stub(ctx) writes its sites at ctx.base + offsets inside that function. Rules are
#     one patch's reviewed implementations (one name). Only the profile selected by DM_GAME participates, as for MATCH_CUTS. A rule's others = {label: {size, fingerprints}}
#     are more functions its stub patches or depends on, found the same way: ctx.others[label] is the start of each, or None (a red line) when it does not match, and the stub leaves that part out
#     An anchored rule {name, calls, find, stub, reviewed} is found instead as the one function that calls the imported symbol calls; find(fn) (nso_match.Function) checks the code there
#     and returns what the stub needs (ctx.found: its sites, registers), or raises MatchError (a red line, no stubs); reviewed lists what find returned on the builds checked by hand. It holds over updates that change the function elsewhere
#   MATCH_CUTS = {module name: [nso_match rule, ...]}: fallback for modules without registered CUTS. Only the profile selected by DM_GAME participates; a derived profile uses
#     the repository's rules, an external-only provisional profile its own. Missing or ambiguous matches are reported and skipped; known builds retain their exact CUTS.
#     A rule of several functions applies whole or not at all. For such a module <name>.match.tsv lists the cuts of the profile's registered builds of it and each patch's result,
#     which the NSP script reports with the build (what an unregistered build lost)
#   sdk_patches.py's MATCH_CUTS are SDK-wide: every game's module of that name whose build has no CUTS, whatever the profile (a build that must keep Nintendo's code registers an
#     empty CUTS list). They are fixes of Nintendo's code that hold for any game on a platform with a small address space; a build without a reviewed implementation of one keeps
#     the original code, logged but not red (games without virtual address memory never reach it). engine_patches.py's MATCH_CUTS are engine-wide in the same way: fixes of
#     middleware code (Unity, Unreal, ...) for every game's module that ships it, logged but not red where nothing matches
#   CAPABILITIES = {build ID: (name,...)}: verified main-build features exposed by fixups metadata to the launcher
#   VARIANT_CUTS = {variant: {build ID: [cuts as in CUTS]}}: an optional variant of the game (a native 4:3 mod: variant '43'), added to the build's CUTS only when
#     DM_PATCH_VARIANT names it. pack_android.py rewrites each module of a game.tsv `variant` row a second time with it into <pack>/<variant>/; the host loads
#     those modules from there with DM_PATCH_VARIANT=<variant> (loader.c), the launcher's Game settings › Aspect ratio
#   BINDING = [{what, now, goal, purpose, why[, blocked or kept][, checked]}]: not read here; each patch's binding now and the loosest it could have (tools/docs_patches.py "Binding", docs/agents/game-patches.md)
SHARED = ('sdk_patches.py', 'engine_patches.py')   # rules for every game's module of a kind: Nintendo's SDK, and engine code (their MATCH_CUTS, keyed by module name)


def load_patches(tools, shared_only=False):
    """Read the shared rules and every build claim once. Return tables and their source paths."""
    roots = [os.path.normpath(os.path.join(tools, '../../titles'))]
    roots.extend(d for d in os.environ.get('DM_GAMES_DIR', '').split(os.pathsep) if d)
    PATCH_FILES = [os.path.join(tools, f) for f in SHARED]
    if not shared_only:   # a blind Android survey has no curated per-game patches
        for d in roots: PATCH_FILES.extend(sorted(glob.glob(os.path.join(glob.escape(d), '*', 'patches.py'))))
    patch_paths = {}
    for path in PATCH_FILES: patch_paths.setdefault(os.path.realpath(path), path)   # repeated roots and symlinks name the same file, not competing build claims
    PATCH_FILES = list(patch_paths.values())
    tables, where = {'CUTS': {}, 'OBS': {}, 'FRAME_STEP': {}, 'STUBS': {}, 'MATCH_CUTS': {}, 'MATCH_FRAME_STEP': {}, 'MATCH_STUBS': {}, 'SDK_MATCH_CUTS': {}, 'CAPABILITIES': {}, 'VARIANT_CUTS': {}}, {}
    for n, path in enumerate(PATCH_FILES):
        spec = importlib.util.spec_from_file_location(f'patches_{n}', path); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
        for kind, table in tables.items():
            if kind == 'SDK_MATCH_CUTS': continue
            if kind == 'MATCH_CUTS' and os.path.basename(path) in SHARED:   # SDK-wide and engine-wide
                for mod, rules in getattr(m, kind, {}).items(): tables['SDK_MATCH_CUTS'].setdefault(mod, []).extend(rules)
                continue
            if kind in ('MATCH_CUTS', 'MATCH_FRAME_STEP', 'MATCH_STUBS'):
                if os.path.basename(path) in SHARED: continue
                profile = os.path.basename(os.path.dirname(path))
                profile_dir = next((os.path.join(root, profile) for root in roots if os.path.isdir(os.path.join(root, profile))), None)
                if profile_dir and os.path.realpath(os.path.dirname(path)) != os.path.realpath(profile_dir): continue
                if getattr(m, kind, {}): table[profile] = getattr(m, kind)   # repository rules win for derived profiles; otherwise use the first external root
                continue
            if kind == 'VARIANT_CUTS':   # {variant: {build ID: cuts}}
                for var, builds in getattr(m, kind, {}).items():
                    for bid, v in builds.items():
                        assert (var, bid) not in table, f'{kind} {var} of build {bid} in both {where[kind, var, bid]} and {path}'
                        table[var, bid], where[kind, var, bid] = v, path
                continue
            for bid, v in getattr(m, kind, {}).items():
                assert bid not in table, f'{kind} of build {bid} in both {where[kind, bid]} and {path}'
                table[bid], where[kind, bid] = v, path
    return tables, where


def apply_rules(rw, tools=TOOLS):
    # Keep the selected tables and matched stubs for observation gates, state pages and fixups.
    rw.patches, _ = load_patches(tools, rw.shared_only)
    rw.cuts = list(rw.patches['CUTS'].get(rw.build_id, []))
    if rw.variant:   # a game variant's cuts on top of the build's own (VARIANT_CUTS); a build without that variant is rewritten as it is
        vc = rw.patches['VARIANT_CUTS'].get((rw.variant, rw.build_id))
        if vc is None: print(f'{rw.name}: no {rw.variant} variant cuts for build {rw.build_id}: rewritten without them')
        else:
            have = {c[0] for c in rw.cuts}
            assert not have & {c[0] for c in vc}, f"variant {rw.variant} cuts overlap the build's own CUTS at {sorted(have & {c[0] for c in vc})}"
            rw.cuts += vc; print(f'{rw.name}: variant {rw.variant}: {len(vc)} cuts added')
    if rw.build_id not in rw.patches['CUTS']:
        from nso_match import resolve
        profile = rw.profile
        # the repository profile's build rows (a derived profile replaces them with its own version's): the builds of this module the game was brought up on, and what they had cut
        known, rows, own = [], [], set()
        try:
            if profile and not rw.shared_only:
                with open(os.path.join(tools, '../../titles', profile, 'game.tsv'), encoding='utf-8') as f: rows = f.read().splitlines()
        except OSError: pass
        for row in rows:
            c = [x.strip() for x in row.split('\t')]
            if c[0] == 'build' and len(c) > 3:
                bid = dict(x.split('=', 1) for x in c[3:] if '=' in x).get(rw.name)
                if bid: own.add(bid)
                if bid and bid != rw.build_id and rw.patches['CUTS'].get(bid): known.append((bid, c[2], len(rw.patches['CUTS'][bid])))
        outcomes, sdk_outcomes = [], []
        rw.cuts += resolve(rw.img, rw.text_end, rw.patches['MATCH_CUTS'].get(profile, {}).get(rw.name, []), outcomes=outcomes)
        rw.cuts += resolve(rw.img, rw.text_end, rw.patches['SDK_MATCH_CUTS'].get(rw.name, []), outcomes=sdk_outcomes, red=False)
        if rw.build_id not in own and (known or outcomes or sdk_outcomes):   # a build the game was brought up on lost nothing
            os.makedirs(rw.outdir, exist_ok=True)
            with open(os.path.join(rw.outdir, rw.name + '.match.tsv'), 'w', encoding='utf-8', newline='\n') as f:
                f.write(f'# {rw.name} {rw.build_id}: not a registered build. registered: build ID, display version, cuts; patch (the game profile\'s) or sdk (SDK-wide): name, cut offsets or -, implementation or why not\n')
                for bid, disp, n in known: f.write(f'registered\t{bid}\t{disp}\t{n}\n')
                for kind, got in (('patch', outcomes), ('sdk', sdk_outcomes)):
                    for name, offs, why in got: f.write(f'{kind}\t{name}\t{",".join(f"{o:#x}" for o in offs) if offs else "-"}\t{why}\n')
    # the frame step of a main with no FRAME_STEP of its build, placed by the function it patches (MATCH_FRAME_STEP), found before any cut changes the image
    rw.fs_match = None
    if rw.name == 'main' and rw.build_id not in rw.patches['FRAME_STEP']:
        from nso_match import locate_stub
        rw.fs_match = locate_stub(rw.img, rw.text_end, rw.patches['MATCH_FRAME_STEP'].get(rw.profile, {}).get(rw.name, []))
    # Options of one build: without the games' own patches, the stubs its patches.py calls OPTIONS, which do nothing until the player picks an option. They use the frame step's state page and
    # leave the frame step itself alone, so the host paces the game as any other (OPTIONS_ONLY in the fixups table)
    rw.options_only = rw.shared_only and rw.target == 'android' and rw.name == 'main' and rw.build_id in version_gates.OPTIONS
    if rw.options_only:
        import runpy
        rw.state_stubs = runpy.run_path(os.path.join(tools, '../../titles', version_gates.OPTIONS[rw.build_id], 'patches.py'))['OPTIONS'][rw.build_id]
    else: rw.state_stubs = rw.fs_match[0]['stub'] if rw.fs_match else rw.patches['FRAME_STEP'].get(rw.build_id) if rw.name == 'main' else None
    # Ordinary matched stubs do not declare a frame step. Keep their FPS dependency
    # separate: finding the engine interval alone does not prove every consumer scales.
    STUB_RULES = rw.patches['MATCH_STUBS'].get(rw.profile, {}).get(rw.name, [])
    assert all(isinstance(r.get('fps_required', False), bool) for r in STUB_RULES), 'fps_required must be a bool'
    rw.native_fps_blocked = any(r.get('fps_required', False) for r in STUB_RULES)
    rw.stub_match = None
    if STUB_RULES and rw.build_id not in rw.patches['STUBS']:
        from nso_match import locate_stub
        rw.stub_match = locate_stub(rw.img, rw.text_end, [{k: v for k, v in r.items() if k != 'fps_required'} for r in STUB_RULES])
    # The frame step state page is the page after the key page. An appended patch area starts on the first 64 KB boundary after the key page, which is that page itself when the key
    # page ends on such a boundary (Hades II's v0 main): a main that gets the state page then starts its patch area 64 KB later. Nothing has been written to the patch area yet, and
    # every other module keeps its layout
    if rw.state_stubs and not rw.far and rw.patch_off < rw.key_page_off + 0x4000 + 0x1000:
        rw.patch_off += 0x10000
        rw.patch_base = rw.patch_off
    for off, ob, nb, why in rw.cuts:
        ob, nb = bytes.fromhex(ob), bytes.fromhex(nb)
        assert len(ob) == len(nb) and rw.img[off:off + len(ob)] == ob, f'cut original bytes mismatch {off:#x}: {bytes(rw.img[off:off + len(ob)]).hex()}'
        rw.img[off:off + len(nb)] = nb
