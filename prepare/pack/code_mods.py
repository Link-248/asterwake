"""A player's code mods (module replacements and IPS patches) as inputs of a separate pack: checked against the game's modules, never written into the dump."""
import hashlib
import os
import re
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import game


def own_survey(title, work):
    """A game without a profile: its normal pack's survey stays as it is, and the build with mods works in a copy (its memory size is another, newer tools survey again)"""
    survey = game.prepared_dir(title)
    if survey.parent not in game.extra_dirs(): return
    if survey.is_dir(): shutil.copytree(survey, work / 'survey' / title)
    os.environ |= {'DM_GAMES_DIR': str(work / 'survey'), 'DM_GAMES_FIRST': '1'}


def checked_mod_source(payload, digest):
    """The module a mod was made for, when it names one (<file>.sha256). Mods made for the console have no such file: their build ID says it (mod_sources)"""
    sidecar = Path(str(payload) + '.sha256')
    if not sidecar.is_file(): return
    with sidecar.open('rb') as f:
        expected = f.read(129)
    if len(expected) > 128:
        raise ValueError(f'{sidecar}: expected one SHA-256 digest')
    expected = expected.strip().lower()
    if expected != digest.encode():
        raise ValueError(f'{payload}: expected source bytes do not match (module SHA-256 {digest})')


def apply_mod_ips(path, module, original, before):
    with path.open('rb') as f:
        def take(n):
            data = f.read(n)
            if len(data) != n:
                raise ValueError(f'{path}: incomplete IPS record')
            return data
        magic = take(5)
        if magic not in (b'IPS32', b'PATCH'):
            raise ValueError(f'{path}: invalid IPS header')
        end = b'EEOF' if magic == b'IPS32' else b'EOF'
        while (field := take(len(end))) != end:
            offset = int.from_bytes(field, 'big') - 0x100
            size = int.from_bytes(take(2), 'big')
            if size:
                data = take(size)
            else:
                size = int.from_bytes(take(2), 'big')
                data = take(1) * size
            limit = offset + size
            if not size or not any(start <= offset and limit <= start + length for start, length in module.segments):
                raise ValueError(f'{path}: record at NSO offset {offset + 0x100:#x} is outside a module segment')
            if before is not original and before[offset:limit] != original[offset:limit]:
                raise ValueError(f'{path}: previous patch changed expected bytes at NSO offset {offset + 0x100:#x}')
            module.image[offset:limit] = data
        if f.read(1):
            raise ValueError(f'{path}: unexpected bytes after IPS end marker')


def write_mod_nso(path, header, module):
    # Preserve the memory layout and build ID. Store decompressed segments with fresh hashes.
    header = bytearray(header)
    struct.pack_into('<I', header, 12, (struct.unpack_from('<I', header, 12)[0] & ~0x87) | 0x38)
    with path.open('wb') as out:
        out.write(header)
        for i, (start, size) in enumerate(module.segments):
            segment = memoryview(module.image)[start:start + size]
            struct.pack_into('<I', header, 0x10 + 0x10 * i, out.tell())
            struct.pack_into('<I', header, 0x60 + 4 * i, size)
            header[0xa0 + 32*i:0xc0 + 32*i] = hashlib.sha256(segment).digest()
            out.write(segment)
        out.seek(0)
        out.write(header)


def mod_sources(srcs, modules, replacements, patches, stage):
    """Materialize checked mod inputs under their module names so rewrite_key hashes the exact input bytes."""
    import nso
    if modules is not None and modules.split(',') != list(srcs):
        raise ValueError('--modules must match the modules and load order of this game build')
    by_module = {}
    for kind, options in (('replacement', replacements), ('patch', patches)):
        for option in options:
            name, sep, value = option.partition('=')
            if not sep or not value or name not in srcs or not re.fullmatch(r'main|rtld|sdk|subsdk[0-9]', name):
                raise ValueError(f'{option}: expected an existing module name followed by =PATH')
            replacement, files = by_module.setdefault(name, ([], []))
            path = Path(value)
            if kind == 'replacement':
                if replacement or path.name != name:
                    raise ValueError(f'{option}: expected one replacement named {name}')
                replacement.append(path)
            else:
                found = sorted(p for p in path.iterdir() if p.suffix.lower() in ('.ips', '.ips32')) if path.is_dir() else [path]
                if not found or any(p.suffix.lower() not in ('.ips', '.ips32') for p in found):
                    raise ValueError(f'{path}: expected an IPS or IPS32 patch for {name}')
                files.extend(found)
    if not by_module:
        raise ValueError('no module replacement or patch selected')
    out = dict(srcs)
    for name, (replacement, files) in by_module.items():
        raw = srcs[name].read_bytes()
        if raw[:4] != b'NSO0' or len(raw) < 0x100:
            raise ValueError(f'{name}: invalid source NSO')
        build = raw[0x40:0x60]
        if replacement:
            payload = replacement[0]
            checked_mod_source(payload, hashlib.sha256(raw).hexdigest())
            raw = payload.read_bytes()
            if raw[:4] != b'NSO0' or raw[0x40:0x60] != build:
                raise ValueError(f'{payload}: replacement must name the same NSO build as {name} ({build.hex()})')
        module = nso.load(raw, name)
        dest = stage / name
        if files:
            digest = hashlib.sha256(raw).hexdigest()
            original = bytes(module.image)
            for index, path in enumerate(files):
                stem = path.stem.lower()
                if not re.fullmatch(r'(?:[0-9a-f]{2}){8,32}', stem) or stem.ljust(64, '0') != build.hex():
                    raise ValueError(f'{path}: patch build ID does not match {name} ({build.hex()})')
                checked_mod_source(path, digest)
                apply_mod_ips(path, module, original, bytes(module.image) if index else original)
            write_mod_nso(dest, raw[:0x100], module)
        else:
            dest.write_bytes(raw)
        out[name] = dest
    return out
