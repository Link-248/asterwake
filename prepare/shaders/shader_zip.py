"""Zip jobs and disputed program pairs."""
import copy, io, split_config, struct, zipfile
from game_archives import ZIP, zip_member
from romfs import open
from shader_blob import scan_blob
from shader_cpck import cpck
from shader_generic import GenState, Held, gen_add, gen_loose, gen_results, gen_stage, gen_why
import shader_local_zip
from shader_glslc import glslc_shaders
from shader_key import CTL_MAGIC, nvn2_ctl
from shader_objects import VIPER_GLSLC
from shader_octane import check_prefix, octane
from shader_program import CS_MAGIC, shader_sig, skey, stage_pairs
from shader_sdc import padded, sdc


def local_range(path, rel, job, out):
    state = GenState(job[2], False)
    records = Held()
    records.extend(shader_local_zip.scan_range(path, rel, job, state, gen_stage))
    programs, issue = gen_results(state, records, '/' + rel)
    gen_add(out, programs)
    if issue:
        print(f'[RED] {issue}', flush=True)
        return 'unreadable', issue


def zip_jobs(candidates, parts=64):
    """Every member of every zip archive in ranges of about equal length (Portal: the whole game in game.zip, 41,416 members, 4.6 GB inflated, Deflate or stored; its GLSLC outputs are the
    221 nxcontent/nvsb/*.nvsb files, but no name is relied on). → ([(path, rel, (ZIP, members)), …], the zip paths). An archive zipfile cannot read is scanned as one file, as before"""
    zs, prefixes = [], {}
    for p, r in candidates:
        try:
            with open(p, 'rb') as source, zipfile.ZipFile(source) as z:
                infos = z.infolist()
                if split_config.GENERIC:
                    check_prefix(source, infos)
                    first = min((i.header_offset for i in infos), default=z.start_dir)
                    if first and shader_local_zip.starts_with_entry(source): prefixes[p] = first
                zs.append((p, r, [(i.filename, i.file_size) for i in infos if not i.is_dir()]))
        except (zipfile.BadZipFile, NotImplementedError, OSError, ValueError) as e:
            if split_config.GENERIC and isinstance(e, zipfile.BadZipFile):
                with open(p, 'rb') as source:
                    if shader_local_zip.starts_with_entry(source): continue   # the loose reader reports the entry itself
            print(f'[RED] /{r}: the zip cannot be read ({e}); scanned as one file', flush=True)
    jobs, step = [], sum(n for _, _, es in zs for _, n in es) / parts
    for p, r, es in zs:
        cur, size = [], 0
        for nm, n in es:
            cur.append(nm); size += n
            if size >= step: jobs.append((p, r, (ZIP, tuple(cur)))); cur, size = [], 0
        if cur: jobs.append((p, r, (ZIP, tuple(cur))))
        if p in prefixes: jobs.extend(shader_local_zip.ranges(p, r, prefixes[p]))
    return jobs, {p for p, _, _ in zs}

def zip_stage_ok(st, ctl, code):
    """A raw ZIP record must also hold the fields dmsh_build.job_for reads and at least one instruction after any header."""
    if gen_why(st, ctl, code): return False
    if nvn2_ctl(ctl):
        if st == 'cs' and len(ctl) < 0xbc: return False   # driver constants through +0xba (u16)
        size = struct.unpack_from('<I', ctl, 0x38)[0]   # includes the SPH for graphics
        return (16 if st == 'cs' else 0x90) <= size <= len(code)
    if st != 'cs': return len(code) >= 0x90   # code header, SPH, scheduling word and instruction
    if code[:4] != CS_MAGIC: return len(code) >= 16
    return len(code) >= 0x110 and not any(code[0x30:0x100])

def read_member(z, name):
    """Some directories use forward slashes and the matching local header uses backslashes.
    Accept only that spelling. Keep the normal ZIP size, overlap and CRC checks."""
    if split_config.GENERIC and name.lower().endswith('.sdc'):
        data = padded(z, z.getinfo(name))
        if data is not None: return data
    try: return zip_member(z, name)
    except zipfile.BadZipFile:
        if not split_config.GENERIC or '/' not in name: raise
        info = copy.copy(z.getinfo(name))
        if info.orig_filename != name: raise
        other = name.replace('/', '\\')
        expected = other.encode('utf-8' if info.flag_bits & 0x800 else 'cp437')
        z.fp.seek(info.header_offset + 26)
        header = z.fp.read(4)
        if len(header) != 4 or int.from_bytes(header[:2], 'little') != len(expected) or z.fp.read(len(expected)) != expected:
            raise
        info.orig_filename = other
        return z.read(info)


def zip_shaders(path, rel, names, out, lost, *, indexed=False):
    """A range of zip members (zip_jobs), each inflated and scanned like a loose file: scan_blob, then whole GLSLC outputs (Portal's .nvsb files: a 0x60-byte 'NVSB' header, then one
    GLSLC output of a vertex and a pixel shader). On a generic split, also take complete raw program records from otherwise unclaimed members"""
    raw, controls, codes = [], {}, {}
    # Both GLSLC (check) and raw records require a control section. Search unrelated members once for the common magic.
    magic = CTL_MAGIC if split_config.GENERIC else VIPER_GLSLC
    with open(path, 'rb') as source, zipfile.ZipFile(source) as z:
        for nm in names:
            label, d, n = f'/{rel}/{nm}', b'', len(out)
            with lost.part(label): d = read_member(z, nm)
            if split_config.GENERIC and d[:4] == shader_local_zip.WRAPPER and (m := shader_local_zip.NAME.fullmatch(nm.encode())):
                with lost.part(label):
                    item = label, *shader_local_zip.program(d, m[1], gen_stage)
                    raw.extend(gen_results(GenState(len(d), False), [item], label)[0])
                continue
            if indexed and d[8:12] == CTL_MAGIC:
                with lost.part(label):
                    p = octane(d, label)
                    if not zip_stage_ok(*p[1:]): raise ValueError('short indexed ZIP shader')
                    raw.append(p)
                continue
            if split_config.GENERIC and d and nm.lower().endswith('.sdc'):
                if sdc(d, label, out, lost) is not NotImplemented: continue
            if split_config.GENERIC and d[:4] == b'CPCK':
                if cpck(io.BytesIO(d), len(d), label, out, lost=lost) is not NotImplemented: continue
            scan_blob(d, label, out)
            if len(out) != n or magic not in d: continue
            if d[:4] != b'MSHD': out += glslc_shaders(d, label, need=False)
            # A ZIP job bypasses scan_buffer. Accept a raw program only when its code and controls fill this entire decoded member.
            # The last control starts within 128 KiB of the end (gen_ctl bounds both its offset to extra data and the extra length below 64 KiB).
            if split_config.GENERIC and len(out) == n and d.find(CTL_MAGIC, -0x20000) >= 0:
                progs = gen_loose(d, label, (), GenState(len(d), False), whole_record=True)
                if progs and len({nvn2_ctl(c) for _, _, c, _ in progs}) == 1 and all(zip_stage_ok(*p[1:]) for p in progs):
                    for where, st, ctl, code in progs:
                        # Several controls can refer to the same large code area.
                        raw.append((where, st, controls.setdefault(ctl, ctl), codes.setdefault(code, code)))
    # Let the structured readers win on conflicting keys, regardless of member order. Build the duplicate index once per range.
    del controls, codes
    if raw:
        dropped = set()
        gen_add(out, raw, dropped)
        # Two raw copies can disagree here and a structured copy in another range can confirm the second.
        # Retain only the disputed variations' keys and signatures for the final decision.
        if dropped:
            return stage_pairs((w, s, (skey(c, k), shader_sig(c, k))) for w, s, c, k in raw if w in dropped)
