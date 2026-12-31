#!/usr/bin/env python3
"""The optional extras of exact game versions, for a game that runs without its profile: choices only one build can have (a render size its code has a place for, a shape its own
engine draws, a 4:3 layout made for it). Made from the games' profiles into the two files that need them, so a choice is written down once:

  prepare/rewrite/version_gates.py                                         the rewriter's gates, by module build ID (patch_nso.py, without the games' own patches)
  app/src/main/java/dev/nxnative/android/settings/VersionExtras.java the launcher's choices, by main build ID (its table, between the two marks)

The host's own rows are game.py's generic-header (with_extras). Every one of them does nothing until the player picks it; only how a version starts (start) and its 60 fps (FPS60) are there by themselves.

Usage: version_extras.py [--check]     writes both files; --check: exit 1 when one is not what the profiles give (app/tests/test_version_extras.py)
"""
import runpy, sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
import game

GATES = REPO / 'prepare/rewrite/version_gates.py'
JAVA = REPO / 'app/src/main/java/dev/nxnative/android/settings/VersionExtras.java'
SHAPE = {28, 29, 30, 31, 32, 38}   # runtime/base/dm.h: the gates that follow the picture's shape (OBS_PKP_*, OBS_OOT_WIDE, OBS_DKB_WIDE, OBS_MTF_WIDE)
KINDS = SHAPE | {34, 35, 36, 41}   # and OBS_MTF_SIZE (a scene smaller than the game's own sizes), OBS_OOT_SHADOW and OBS_OOT_FOLIAGE (shorter distances), OBS_MTF_GLYPH (no lost glyphs at half rate)
# How a version starts until the player picks something, where Fast or Sharp's own first start is worse than the size its profile was tuned to: the 3D scene in pixels at Sharp and Fast as
# a start of it notes them (oe_auto.h: the smaller one is used, from the first start on instead of the second), or the window's size
SIZES = {'9ede03836568bcd34434dfc29bc61e04': '1327104/2073600',   # Kirby Air Riders: 1536x864, 1920x1080 (logs of Dev 813)
         'e76e60ef4fe21decb40223b5de5e6396': '518400/230400',     # Fast Fusion: 960x540, 640x360 (its README, The Picture)
         'a7730d0f74d168d90422354c8317f76f': '518400/1440000'}    # Star Fox: 1920x1080 at 0.5 docked and 0.833 in hand (its README, The Picture)
# (Three Houses is in hand in its profile to hold the 60 fps its patches make of the game's 30: without them its 1920x1080, about 17.4 ms of GPU time on an Adreno 740, has 33 ms)
SPEED = {'89048449ba238c8cf565518b83bf02d3'}
HAND = {'db93b0125f4850601d61c3edde012f8e'}   # Fortune's Weave: 960x540 to 1920x1080 and the light graphics (its README, Android)
# Versions whose profile makes 60 fps of the game's 30 by patches of its main (patches.py): a preparation without the profile makes that main a second time, into <pack>/fps60/
# (pack_android.py rewrite_fps60), and the game starts from it: its frame step holds any of its rates, the game's own too. With the title ID, whose patches.py they are in
FPS60 = {'c3cf52bf2b05d7310884971b50bcccb8': '01002B00111A2000',   # Hyrule Warriors: Age of Calamity 1.3.0
         '89048449ba238c8cf565518b83bf02d3': '010055D009F78000',   # Fire Emblem: Three Houses 1.2.0
         'cd57b23fa4bbad65803d9788c01821ee': '01007EF00011E000',   # Breath of the Wild 1.9.0
         '277178b7dba1b6d4949a84778d4abc58': '0100F2C0115B6000',   # Tears of the Kingdom 1.4.3
         '0effe4af1dec3a7966b934d4a7c3d2bf': '0100ECD018EBE000',   # Paper Mario: The Thousand-Year Door 1.0.1
         '3c10ec35c5ef4c3686b4053afb0e58e7': '010056B015FE8000',   # NieR:Automata 1.0.3, two releases
         '98397a10419894652f372d4dc1b6fc2c': '0100B8E016F76000',
         'df3766a2bb651a3e822828abf10b6f7b': '01004AB00A260000',   # Dark Souls: Remastered 1.0.3
         '799d1061182c1302e08e706b84ce76e5': '010029B0118E8000',   # Need for Speed Hot Pursuit Remastered 1.0.3
         '646761f643afebb379edd5e6a5151af2': '010093801237C000',   # Metroid Dread 2.1.0: its cutscenes
         '4b159f0f7a360669738390ee8657b4f0': '01007300020FA000'}   # ASTRAL CHAIN 1.0.1
BEGIN, END = '    // <table: prepare/survey/version_extras.py>\n', '    // </table>\n'


def patches(g):
    f = g.dir / 'patches.py'
    if not f.is_file(): return {}
    sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
    return runpy.run_path(str(f))


def clean(s): return ''.join(' ' if c in '\t\n\\"' else c for c in s).strip()


def resolution(g):   # build.gradle resolutionOf; graphics_scale rows only where one is a size the console's three do not give (Mario Tennis Fever's 960x540): Fast, Sharp and Handheld are the three
    if rc := g.values('render_cfg'):
        kv = dict(x.split('=', 1) for x in rc[0][7:])
        rp = g.values('rt_pool')
        pool = ':'.join([rp[0][4], '/'.join(x for x in rp[0][5:] if not x.startswith('out_h=')), next((x[6:] for x in rp[0] if x.startswith('out_h=')), '0')]) if rp else '::'
        return f"render:{kv['min']}:{kv['original']}:{kv['max_render']}:{pool}"
    if g.values('window_fn') or g.values('res_levels'): return 'window'
    rows = g.values('graphics_scale')
    sized = [r[1:] for r in rows if r[0] != 'original']
    return 'scale:' + ','.join(f'{c}={s}/{m}' for c, s, m in rows) if len({tuple(x) for x in sized}) < len(sized) else ''


def scenes(g):   # build.gradle sceneOf's scene_arg rows: game arguments, nothing in the pack
    return ';'.join('|'.join(clean(x).replace(';', ',').replace('|', ',') for x in (r[0], ' '.join(r[3:]) or r[0], r[1], 'arg', ' '.join(r[2].split()).replace('{s}', r[1]))) for r in g.values('scene_arg'))


def options(g, main):   # build.gradle optionsOf, for the options of stubs that patch_nso.py places without the profile (OPTIONS in the patches.py)
    if main not in patches(g).get('OPTIONS', {}): return ''
    rows = []
    for env, label, about, *more in g.values('option'):
        words = ' '.join(more).split(); named = dict(w.split('=', 1) for w in words if '=' in w)
        if 'needs' in named: rows.append('|'.join(clean(x).replace(';', ',').replace('|', ',') for x in (env, label, about, words[0], named.get('implies', ''), named['needs'], named.get('value', ''))))
    return ';'.join(rows)


def start(g, main):
    if main in SIZES: return SIZES[main]
    if any(r[0] == main for r in g.values('window_fn')): return next((r[0] for r in g.values('android_window')), '1920x1080')   # the launcher's default, Prefs.WINDOW_DEFAULT
    if main in HAND: return 'hand'
    if main in SPEED: return ''
    # its profile has it in hand for its touch screen: so from the first frame, at the docked picture's size where the game takes that; with Boost the host finds the game out itself (hle_oe.c dm_oe_linked), and graphics_scale rows are Fast, Sharp and Handheld
    return 'touch' if g.get('op_mode', '') == 'handheld' and not g.values('perf_mode') and not g.values('graphics_scale') else ''


def fps60(g, main):
    """What a start at 60 fps passes the host, as the profile compiles it in, for a version its profile runs at 60: by patches (FPS60, "main": it needs that second main), by a frame
    limit the host finds in the engine or knows for the build (hle_fpslock.c), or by presenting on every display tick. The cap changes while the game runs, as with
    the profile; "fixed": not where the patches leave nothing to set, so the game's own rate is a start from its own main. "hand": in handheld mode, whose smaller picture holds 60"""
    patched, target, display = FPS60.get(main) == g.id, g.get('fps_target', '') == '60', g.get('present_interval', '') == 'display'
    if g.values('fps_decouple') or not (patched or display or target and not g.values('fps_limit')): return ''   # (Nintendo's own frame controller is the host's in every game: sead_step)
    return ' '.join((['hand'] if main in SPEED else []) + (['main'] if patched else []) + (['fixed'] if patched and not target else []) + (['DM_FPS_TARGET=60'] if patched or target else []) + (['DM_PRESENT_INTERVAL=display'] if display else [])
                    + ([f'DM_FPS_LIMIT={g.get("fps_limit", "")}'] if g.values('fps_limit') else []) + (['DM_FPS_HOLD=off'] if g.get('fps_hold', '') == 'off' else [])
                    + ([f'DM_UE_FPS_CVAR={g.get("ue_fps_cvar", "")}'] if g.values('ue_fps_cvar') else []))


def make():
    gates, stubs, rows = {}, {}, []
    for g in game.all_games():
        mains = [b['main'] for b in g.builds().values() if 'main' in b]
        obs = {b: [r for r in rs if r[1] & 0xff in KINDS] for b, rs in patches(g).get('OBS', {}).items()} if (g.dir / 'patches.py').is_file() else {}
        obs = {b: rs for b, rs in obs.items() if rs}
        gates.update(obs)
        shaped = [b for b, rs in obs.items() if any(r[1] & 0xff in SHAPE for r in rs)]
        for main in mains:
            module = 'main' if main in shaped else next((r[0] for r in g.values('fps_half_draw') if r[1] in shaped), '') if len(mains) == 1 else ''
            named = lambda key: any(r[0] == main for r in g.values(key))   # noqa: B023   (called for this build)
            res = resolution(g) if not any(g.values(k) for k in ('window_fn', 'res_levels', 'render_cfg')) or any(map(named, ('window_fn', 'res_levels', 'render_cfg'))) else ''
            variants = ','.join(f'{r[0]}={label.strip()}' for r in g.values('variant') if main in patches(g).get('VARIANT_CUTS', {}).get(r[0], {}) for label in (r[2] if len(r) > 2 else r[0]).split('|'))
            cheat = next((p.read_text(encoding='utf-8') for p in g.cheats() if p.stem == main[:16].upper()), '')
            row = [main, res, '1' if named('drs_ctl') else '', scenes(g), variants, module + '|' + ','.join(r[0] for r in g.values('aspect')) if module and g.values('aspect') else '',
                   '1' if ['sead'] in g.values('fps_decouple') else '', start(g, main), 'DM_AV1_DAV1D_FP=1' if ['dav1d'] in g.values('av1_decoder') else '', fps60(g, main), options(g, main), '1' if g.values('mesh_vegetation_cut') else '']   # (films the phone's decoder drops pictures of)
            if options(g, main): stubs[main] = g.id
            if any(row[1:]) or cheat: rows.append((g.get('name', g.id), row, cheat))
    py = ['# Made by prepare/survey/version_extras.py from the games\' patches.py: do not edit. The observation gates of choices only one build has, by the module\'s NSO build ID:',
          '# (offset, gate number and parameter, the instruction there, what it is). patch_nso.py places them for a game that is prepared without its profile', 'GATES = {']
    for b, rs in sorted(gates.items()):
        py += [f'    {b!r}: ['] + [f'        ({o:#x}, {i:#x}, {w!r}, {why!r}),' for o, i, w, why in rs] + ['    ],']
    j = lambda s: '"' + s.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n') + '"'
    java = ['    private static final String[][] TABLE = {']
    for name, row, cheat in rows: java.append(f'        {{{", ".join(j(c) for c in [*row[:9], cheat, *row[9:]])}}},   // {clean(name)}')
    py += ['}', '# Stubs of one build that do nothing until the player picks their option: the game whose patches.py has them (OPTIONS), by main build ID', f'OPTIONS = {stubs!r}']
    return '\n'.join(py + ['']), '\n'.join(java + ['    };', ''])


def main():
    py, table = make()
    text = JAVA.read_text(encoding='utf-8')
    head, rest = text.split(BEGIN); tail = rest.split(END)[1]
    want = {GATES: py, JAVA: head + BEGIN + table + END + tail}
    stale = [p for p, t in want.items() if not p.is_file() or p.read_text(encoding='utf-8') != t]
    if '--check' in sys.argv[1:]: sys.exit(f'not what the profiles give (run prepare/survey/version_extras.py): {", ".join(p.name for p in stale)}' if stale else 0)
    for p in stale: p.write_text(want[p], encoding='utf-8'); print('wrote', p.relative_to(REPO))


if __name__ == '__main__': main()
