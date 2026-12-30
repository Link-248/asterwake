"""Unity serialized programs, kernels and pass pairs."""
import json, split_config, struct
from archive_fields import field, red
from shader_glslc import glslc_shaders
from shader_key import CTL_MAGIC, nvn2_ctl
from shader_program import NV_STAGES, check, nvn2_stage, pixel_input_cover, skey


#   · Unity (UnityFS bundles and the serialized files under Data, read by unityfs.py): the Switch subprograms of each Shader object; the program code = a 0x60 header + one block per stage.
#       The header is 4 i32 ×6 arrays indexed by NVN stage (0 vertex 1 pixel 2 geometry 3 hull 4 domain 5 compute): [0] unused (0 or a scratch size), [1] block offset (from +0x60, -1 = no such stage), [2] control length, [3] code length;
#       block = control section + code area. A program's vertex / pixel stages form a pair. The game's own serialized files (data.unity3d, unity default resources) carry no type trees and borrow the bundles' Shader type tree of the same hash (second pass),
#       or take the layout unityfs.py has for that hash (KNOWN_TREES) when no bundle has one (Brain Memory Training Academy, Unity 2022.3: no bundles at all)
#       Before 2019.3 (Cuphead, Unity 2017.4; found by armyja, GitHub pull request #2) a subprogram holds one stage: program code = a 0x10 header {?, ?, control length, code length} + control section
#       + code area, and the stage is not in the code but in the Shader's m_ParsedForm (unity_stages). Its pass's pixel-input cover supplies the vertex padding pairs (unity_pass_pairs)
#       Unity 2022 (Ace Attorney Investigations Collection, 2022.3) keeps the 0x60 header in the program code, but the blob also holds parameter entries, which unity_code_blobs leaves out
#       A game's own GLSLC outputs in a TextAsset are read too (FINAL FANTASY CRYSTAL CHRONICLES Remastered Edition, Unity 2018.4: shader.switch.vfxsb, unity_text_glslc)

UNITY_NVN2_HEADER = '<37i'   # Unity's Switch 2 program code: four arrays of nine slots and one more word (nxnative)
def unity_program(code, where, stage=None):
    """Unity's Switch program code → [(stage, control, code)]; stage = the subprogram's stage from m_ParsedForm, which only the pre-2019.3 layout needs"""
    nvn2 = nvn2_ctl(code[struct.calcsize(UNITY_NVN2_HEADER):])
    if not nvn2 and len(code) >= 0x14 and code[0x10:0x14] == CTL_MAGIC:   # before 2019.3: 0x10 header + control section + code area, one stage
        if stage is None: red(f'{where}: pre-2019.3 subprogram whose stage is not in m_ParsedForm')
        nctl, ncode = struct.unpack_from('<2i', code, 8); a = 0x10; end = a + nctl + ncode
        ctl, cd = code[a:a + nctl], code[a + nctl:end]
        why = check(where, stage, ctl, cd) if end <= len(code) else 'block out of bounds'
        if why: red(f'{where} {stage}: {why}')
        if end != len(code): red(f'{where}: program code is {len(code):#x} bytes, but control section + code area end at {end:#x}')
        return [(stage, ctl, cd)]
    n, header = (9, UNITY_NVN2_HEADER) if nvn2 else (6, '<24i')
    h = field(code, header, 0, where); out = []; start = end = struct.calcsize(header)
    for i in range(n):
        off, nctl, ncode = h[n + i], h[2 * n + i], h[3 * n + i]
        if off == -1: continue
        a = start + off
        if min(off, nctl, ncode) < 0 or a + nctl + ncode > len(code): red(f'{where} slot {i}: block out of bounds')
        ctl, cd = code[a:a + nctl], code[a + nctl:a + nctl + ncode]
        st = (nvn2_stage(ctl, cd) if nvn2_ctl(ctl) else None) if nvn2 else NV_STAGES[i]
        why = check(where, st, ctl, cd) if st else 'no NVN2 control section of a known stage'
        if why: red(f'{where} {st or i}: {why}')
        out.append((st, ctl, cd)); end = max(end, a + nctl + ncode)
    if end != len(code): red(f'{where}: program code is {len(code):#x} bytes, but the stage blocks end at {end:#x}')
    return out

UNITY_FIELDS = (('progVertex', 'vs'), ('progFragment', 'ps'), ('progGeometry', 'gs'), ('progHull', 'hs'), ('progDomain', 'ds'))

def unity_stages(o):
    """Shader object → {subprogram index: stage}, from the passes of m_ParsedForm (progVertex / progFragment / ... m_SubPrograms[].m_BlobIndex)"""
    m = {}
    for sub in (o.get('m_ParsedForm') or {}).get('m_SubShaders', []):
        for p in sub.get('m_Passes', []):
            for field, st in UNITY_FIELDS:
                for sp in (p.get(field) or {}).get('m_SubPrograms', []): m.setdefault(sp.get('m_BlobIndex'), st)
    return m

def unity_code_blobs(o):
    """Shader object → the subprogram indices that hold program code, or None when every entry does (before Unity 2022). Unity 2022 also keeps the parameters of each program in the blob
    as entries of their own (m_ParameterBlobIndices of each program), and the player's programs are m_PlayerSubPrograms[tier][].m_BlobIndex (Ace Attorney Investigations Collection, Unity 2022.3).
    Both fields came together: UnityPy's type trees for 2020.3.18 (Engage) and 2021.3 have neither, so older games read every entry as before"""
    progs = [p.get(f) or {} for sub in (o.get('m_ParsedForm') or {}).get('m_SubShaders', []) for p in sub.get('m_Passes', [])
             for f, _ in UNITY_FIELDS]
    if not any('m_ParameterBlobIndices' in p for p in progs): return None
    return {sp['m_BlobIndex'] for p in progs for tier in p.get('m_PlayerSubPrograms', []) for sp in tier}

def unity_compute(x, base, trees):
    """ComputeShader objects (class 72) of a serialized file → [(where, 'cs', control, code)]: each kernel variant's code is a program code with one stage, compute (Monster Train 2,
    Unity 2022.3: the post-processing stack's 12 compute shaders, its colour grading LUT baker among them, in Data/sharedassets2.assets). Raises NoTree in the first pass, so the file is scanned
    again with the borrowed trees and unityfs.py's layouts; in the second pass a class still without a tree is reported and its kernels left out, as before compute shaders were read.
    Unity 2022.3 lists a kernel's variants in uniqueVariants; Unity 2020.3 keys them by keyword set in variantMap (AI: THE SOMNIUM FILES - nirvanA Initiative's bundles, whose type trees say so).
    Unity 2019.4 has no variant wrapper: each named kernel holds its code directly (Pokemon Brilliant Diamond's GPU skinning)."""
    import unityfs
    out = []; empty = []   # the kernel variants without code (below)
    try:
        for cid, pid, o in unityfs.serialized_objects(x, split_config.COMMON, {unityfs.CLASS_COMPUTE_SHADER}, trees):
            for v in o['variants']:
                for k in v['kernels']:
                    variants = k['uniqueVariants'] if 'uniqueVariants' in k else [p['second'] for p in k['variantMap']] if 'variantMap' in k else [k]
                    for i, u in enumerate(variants):
                        where = f'{base}#{o["m_Name"]}#{k["name"]["name"] if isinstance(k["name"], dict) else k["name"]}.{i}'   # (a FastPropertyName in Unity 5.5)
                        # a kernel variant with 0 bytes of code is no program (My Time at Sandrock's `shader` bundle: SkyboxCompute's CubemapFilteringSecondPassCS).
                        # unity_program raised on it, and the whole file went as unreadable, its 152 Shader objects with it
                        if not u['code']: empty.append(where); continue
                        if v['targetRenderer'] not in (22, 29) and CTL_MAGIC not in u['code']: continue   # another renderer's (Unity's GraphicsDeviceType: 22 Switch, 29 Switch 2), as nxnative met in Unity 5.5
                        out.extend((where, st, ctl, cd) for st, ctl, cd in unity_program(u['code'], where, 'cs'))
        if empty: print(f'unity compute: {len(empty)} kernel variant(s) without code left out (first: {empty[0]})', flush=True)   # counted, not silent
    except unityfs.NoTree as e:
        if not split_config.TREES: raise
        print(f'[RED] {base}: ComputeShader objects that no bundle lends a type tree to and unityfs.py has no layout for, their kernels are left out ({e})', flush=True)
        return []
    # The NSP script may derive shader-only tables when a new reader adds compute kernels to a registered build.
    # Emit the actual reader's key/source evidence; guessing from asset names could admit unrelated table changes.
    for where, _, ctl, code in out:
        print('unity compute source: ' + json.dumps([skey(ctl, code), where]), flush=True)
    return out

def unity_pass_pairs(o, programs):
    """Legacy one-stage programs → vertex / pixel-input-cover pairs within each parsed pass and platform.
    Unity selects the stages separately; their blob indices differ even with the same keywords (Obra Dinn's OneBit/Rope: vertex 0, pixel 8).
    Cover every pixel input of the pass, including variants with stage-specific keywords and stripped-variant fallbacks, without assuming equal keyword lists
    or forming the full Cartesian product. These supplemental pairs feed output padding through pso_pairs.tsv, leaving existing evidence-pair tables unchanged."""
    pairs = set()
    for sub in (o.get('m_ParsedForm') or {}).get('m_SubShaders', []):
        for p in sub.get('m_Passes', []):
            for plat in {plat for plat, _ in programs}:
                stages = {}
                for field, stage in (('progVertex', 'vs'), ('progFragment', 'ps')):
                    stages[stage] = {}
                    for sp in (p.get(field) or {}).get('m_SubPrograms', []):
                        program = programs.get((plat, sp.get('m_BlobIndex')))
                        if program and program[0] == stage:
                            _, ctl, code = program
                            stages[stage][skey(ctl, code)] = code
                cover = pixel_input_cover(stages['ps'])
                pairs.update((v, f) for v in stages['vs'] for f in cover)
    return pairs

def unity_play_pairs(o, programs, keywords):
    """Legacy one-stage programs → (vertex key, pixel key, 'play') and the five keys of a pass with other stages, for preparation alone.
    Unity picks each stage by itself for the keywords in force: the variant that shares the most of them, one with a keyword that is off only when nothing else is left. The keywords of
    every variant of either stage are tried, so both stages' variants are all met. keywords: {(platform, blob index): the variant's keyword names}. A draw whose keywords no single variant
    names in full may still ask for a pair not listed here; play makes that one as before"""
    pairs = set()
    for sub in (o.get('m_ParsedForm') or {}).get('m_SubShaders', []):
        for p in sub.get('m_Passes', []):
            for plat in {plat for plat, _ in programs}:
                stages = []; missing = False
                for field, stage in UNITY_FIELDS:
                    at = dict.fromkeys((plat, sp.get('m_BlobIndex')) for sp in (p.get(field) or {}).get('m_SubPrograms', []))
                    stages.append(dict.fromkeys((frozenset(keywords.get(k, ())), skey(*programs[k][1:])) for k in at if k in programs and programs[k][0] == stage))
                    if at and not stages[-1]: missing = True
                if not stages[0]: continue
                # An extra stage can have keywords of its own. Those must not add a vertex/pixel pair to the old list.
                ordinary = {kw for st in stages[:2] for kw, _ in st}
                for want in {kw for st in stages for kw, _ in st}:
                    picked = []
                    for st in stages:
                        if not st: picked.append(['0']); continue
                        score = lambda kw: len(kw & want) - 16 * len(kw - want)   # noqa: B023   (scored before want changes)
                        best = max(score(kw) for kw, _ in st)
                        picked.append([key for kw, key in st if score(kw) == best])
                    if stages[1] and want in ordinary: pairs.update((v, f, 'play') for v in picked[0] for f in picked[1])
                    if not missing and (stages[2] or stages[4]) and (not stages[3] or stages[4]):
                        # Tied variants supply no evidence for a cross product. Try each with the first match of the other stages in file order.
                        choices = [picked[0], *picked[2:], picked[1]]
                        first = [st[0] for st in choices]
                        for i, st in enumerate(choices): pairs.update((*first[:i], key, *first[i + 1:]) for key in st)
    return pairs

def unity_shaders(d, label, out, trees):
    """Shaders and compute shaders in a UnityFS bundle or serialized file → out and legacy pass pairs (those of three items: unity_play_pairs); raises NoTree when no type tree is available"""
    import unityfs
    if split_config.COMMON is None: red(f'{label}: a Unity asset, but main has no Unity common string table')
    pairs = set(); empty = []   # the subprograms without code (below)
    sers = unityfs.bundle_files(d) if d[:8] == b'UnityFS\0' else [('', d)]
    for node, x in sers:
        if not unityfs.is_serialized(x): continue
        for cid, pid, o in unityfs.serialized_objects(x, split_config.COMMON, {unityfs.CLASS_SHADER}, trees):
            name = o['m_ParsedForm']['m_Name'] if 'm_ParsedForm' in o else o.get('m_Name', '?')
            stages = unity_stages(o)
            legacy, keywords = {}, {}
            for plat, k, sp in unityfs.shader_programs(o, unity_code_blobs(o)):
                where = f'{label}{":" + node if node else ""}#{name}#var{plat}.{k}'
                # a blob entry of 0 bytes, or one whose program code is 0 bytes, is no program: left out and counted, as unity_compute does for a kernel without
                # code. Reading it raised, and the whole file went as unreadable. None was met in a game's files yet
                _, _, kw, lkw, code, _ = unityfs.subprogram(sp) if sp else (0, 0, [], [], b'', 0)
                if not code: empty.append(where); continue
                programs = unity_program(code, where, stages.get(k))
                out.extend((where, st, ctl, cd) for st, ctl, cd in programs)
                if len(code) >= 0x14 and code[0x10:0x14] == CTL_MAGIC: legacy[plat, k], keywords[plat, k] = programs[0], {*kw, *lkw}
            pairs |= unity_pass_pairs(o, legacy) | unity_play_pairs(o, legacy, keywords)
        out.extend(unity_compute(x, f'{label}{":" + node if node else ""}', trees))
        out.extend(unity_text_glslc(x, f'{label}{":" + node if node else ""}'))
    if empty: print(f'unity shaders: {len(empty)} subprogram(s) without code left out (first: {empty[0]})', flush=True)   # counted, not silent
    return pairs

def unity_text_glslc(x, base):
    """Whole GLSLC outputs that a game keeps in a TextAsset of a serialized file → [(where, stage, control, code)]. FINAL FANTASY CRYSTAL CHRONICLES Remastered Edition (Unity 2018.4.2f1)
    draws its maps and effects with programs of its own, outside Unity's Shader objects: the TextAsset shader.switch.vfxsb in Data/resources.assets (11 MB, header word 0x20160817) holds
    1,160 GLSLC outputs of a vertex and a pixel stage each (1,207 distinct keys), which the game hands to NVN itself; without them its ground tiles and effects were not drawn.
    The bytes are only decoded when the file holds the GLSLC magic, and glslc_shaders keeps only outputs that pass its checks, so files without such TextAssets give what they gave before"""
    import unityfs
    if b'\x91\x68\x86\x19' not in x: return []
    out = []
    for pid, name, b in unityfs.text_assets(x, split_config.COMMON):
        if b'\x91\x68\x86\x19' in b: out += glslc_shaders(b, f'{base}#{name}', need=False)
    return out
