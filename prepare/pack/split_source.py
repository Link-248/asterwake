"""Validate a staged pair of whole modules and a stored split RomFS for Prepare."""
import hashlib
import json
import mmap
import os
import re
import struct

import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import game
import nso
import nso_syms
from split_romfs import Reader, load, mount, need


def unique(pairs):
    result = {}
    for key, value in pairs:
        need(key not in result, f'duplicate index field {key}')
        result[key] = value
    return result


def metadata(index):
    need(index.is_file() and index.stat().st_size <= 1 << 20, 'expected a small split source index')
    data = json.loads(index.read_text(encoding='utf-8'), object_pairs_hook=unique)
    title, ver = data['title'], data['profile']
    need(re.fullmatch('0400[0-9A-F]{12}', title) and re.fullmatch('v(0|[1-9][0-9]{0,9})', ver),
         'invalid split source identity')
    need(os.environ.get('DM_GAME', title) == title, 'different selected title')
    profile = game.prepared_dir(title)
    need(set(data['modules']) == {'main', 'sdk'} and int(ver[1:]) <= 0xffffffff, 'invalid split modules or version')
    g = game.Game(profile) if (profile / 'game.tsv').is_file() else None
    if g is None or g.get('provisional', '') == '1':
        need(os.environ.get('DM_GAMES_FIRST') == '1' and len(game.extra_dirs()) == 1, 'expected private generated profile or registered build')
        return data, None
    need(g.get('provisional', '') != '1' and g.get('title_id') == g.get('program_id') == title and
         g.words('modules') == ['main', 'sdk'] and g.int('sys_resource') >= 0 and not g.int('sys_resource') % 4096,
         'unsupported split profile')
    rows = [r for r in g.values('build') if r[0] == ver]
    need(len(rows) == 1 and len(rows[0]) == 4 and set(data['modules']) == {'main', 'sdk'},
         'expected one registered build for both modules')
    return data, g


def module(path, meta, expected, source, limit):
    """Verify uncompressed NSO layout before allocating an image, then compare it to the NRO."""
    name = path.name
    base, size = meta['offset'], meta['size']
    need(type(base) is type(size) is int and 0x80 <= base and 0x100 < size <= (512 << 20) and
         base + size - 0x100 <= limit and path.is_file() and path.stat().st_size == size, f'{name}: image bounds')
    with path.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as raw:
        need(raw[:16] == struct.pack('<4sIII', b'NSO0', 0, 0, 0x38) and
             raw[64:96].hex() == meta['build_id'] and raw[64:80].hex() == expected and
             raw[84:96] == bytes(12) and hashlib.sha256(raw).hexdigest() == meta['sha256'],
             f'{name}: wrong build, flags or digest')
        length = size - 256
        for i in range(3):
            fo, off, n = struct.unpack_from('<III', raw, 16 + 16*i)
            need(fo == 256 + off and n and off + n <= length and n == struct.unpack_from('<I', raw, 96 + 4*i)[0],
                 f'{name}: noncontiguous image')
        # Drop the loader traceback (which holds slices of the mapping) before closing on failure.
        problem = None
        try:
            m = nso.load(memoryview(raw), name)
        except nso.Error as e:
            problem = str(e)
        if problem:
            raise ValueError(problem)
        img = m.image
        need(len(img) == length and img == memoryview(raw)[256:], f'{name}: image round trip')
        str_off, ss, sym_off, sym_size = struct.unpack_from('<4I', raw, 0x90)
    for pos in range(0, length, 1 << 20):
        n = min(1 << 20, length - pos)
        need(source[base+pos:base+pos+n] == memoryview(img)[pos:pos+n], f'{name}: staged bytes differ from NRO')
    (_, text), (ro, ros), (data, _) = m.segments
    note = struct.pack('<III4s', 4, 20, 3, b'GNU\0') + m.build_id[:16]
    at = img.find(note, ro, ro + ros)
    need(img.count(note, ro, ro + ros) == 1 and at + 36 <= ro + ros and
         img[at+16:at+36] == m.build_id[:20], f'{name}: missing or ambiguous build note')
    mod, = struct.unpack_from('<I', img, 4)
    need((mod + 16 <= text or ro <= mod <= ro + ros - 16) and img[mod:mod+4] == b'MOD0', f'{name}: MOD0')
    dynamic, bs, be = struct.unpack_from('<3i', img, mod + 4)
    dyn, end = mod + dynamic, length + m.bss
    need(0 <= dyn <= length - 16 and length <= mod + bs <= mod + be <= end and
         (mod + be + 65535) & ~65535 == end, f'{name}: BSS or dynamic offset')
    sym, strings = ro + sym_off, ro + str_off
    need(0 < sym_size <= ros - sym_off and not sym_size % 24 and 0 < ss <= ros - str_off,
         f'{name}: symbol bounds')
    tags = {}
    for i in range(4096):
        tag, value = struct.unpack_from('<qQ', img, dyn + 16*i)
        if not tag:
            break
        tags.setdefault(tag, value)
    else:
        raise ValueError(f'{name}: no dynamic terminator')
    need(tags[5] == strings and tags[6] == sym, f'{name}: dynamic tables')
    count = struct.unpack_from('<I', img, tags[4] + 4)[0] if 4 in tags else (strings - sym) // 24
    need(count * 24 == sym_size and len(nso_syms.dynsyms(img)) == meta['symbols'] > 0, f'{name}: symbol count')
    return (struct.pack('<5Q', base, length, text, ro, ros),
            struct.pack('<10Q', 0, 0, data, end, mod, dyn, sym, count, strings, ss))


def records(source, limit, patterns, ranges):
    """Find unambiguous aligned image and module records outside the images. No fixed table addresses."""
    found = {}
    step = 1 << 20
    overlap = max(map(len, patterns.values())) - 1
    for pos in range(0, limit, step):
        if any(lo <= pos and pos + step <= hi for lo, hi in ranges):
            continue
        block = source[pos:min(limit, pos + step + overlap)]
        for (name, kind), pattern in patterns.items():
            start = block.find(pattern)
            while 0 <= start < step:
                addr = pos + start
                if addr >= 8 and not addr % 8 and not any(lo < addr + len(pattern) and addr < hi for lo, hi in ranges):
                    if kind == 'module':
                        label, = struct.unpack('<Q', source[addr-8:addr])
                        if label + len(name) >= limit or source[label:label+len(name)+1] != name.encode() + b'\0':
                            start = block.find(pattern, start + 1)
                            continue
                    need((name, kind) not in found, f'{name}: ambiguous {kind} layout')
                    found[name, kind] = addr
                start = block.find(pattern, start + 1)
    need(found.keys() == patterns.keys(), 'whole image or module record missing')


def validate(index, first, version, stage):
    data, g = metadata(index)
    ver = int(data['profile'][1:])
    need(version is None or ver == version, 'different selected version')
    exe = index.parent / 'exefs'
    need(not exe.is_symlink() and {p.name for p in exe.iterdir()} == {'main', 'sdk'} and
         all(not (exe / name).is_symlink() for name in ('main', 'sdk')), 'expected only staged main and sdk')
    mount.cache_clear()
    image = load(first)
    need(data['volumes'] == [n for _, _, n in image.parts] and
         data['zip_members'] == {k: list(v[:2]) for k, v in image.records.items()} and
         data['romfs'] == {k: list(v) for k, v in image.files.items()} and (g is None or g.get('romfs_marker') in image.files),
         'split source layout differs from index or profile')
    stage('checking the NRO and both staged modules')
    image.verify(image.nro)
    build = g.builds()[data['profile']] if g else {m: row['build_id'][:32] for m, row in data['modules'].items()}
    with Reader(image.member(image.nro)) as source:
        limit, flags = struct.unpack('<II', source[24:32])
        need(source[16:20] == b'NRO0' and 0x80 <= limit <= source.size and not flags & nso.NRO_COMPRESSED,
             'unsupported NRO header or compression')
        patterns, ranges = {}, []
        for name in ('main', 'sdk'):
            meta = data['modules'][name]
            patterns[name, 'image'], patterns[name, 'module'] = module(exe / name, meta, build[name], source, limit)
            ranges.append((meta['offset'], meta['offset'] + meta['size'] - 256))
        need(sorted(ranges)[0][1] <= sorted(ranges)[1][0], 'overlapping module images')
        records(source, limit, patterns, ranges)
    image.check()
    return int(data['title'], 16), ver, image


def verify_romfs(image, work, stage):
    # A second pack step or an unchanged high-resolution local file need no second full pass.
    key = repr((str(image.path), image.identity))
    stamp = work / 'split-romfs.crc'
    if (all(p.stat().st_ino and p.stat().st_ctime_ns % 1_000_000_000 for p, _, _ in image.parts)
            and stamp.is_file() and stamp.read_text() == key):
        image.check()
        return
    for name in sorted(image.records):
        if name != image.nro:
            stage(f'checking {name}')
            image.verify(name)
    image.check()
    work.mkdir(parents=True, exist_ok=True)
    tmp = stamp.with_suffix('.tmp')
    tmp.write_text(key)
    os.replace(tmp, stamp)


def mount_header(image):
    """What write_mount's index says of the volumes, after its magic and the sizes of its tables: their stat identity and the RomFS spans"""
    header = bytearray(struct.pack('<10Q', *image.stamp))
    for path, start, length in image.layout:
        header.extend(struct.pack('<QQQ', int(path != image.path), start, length))
    return bytes(header)


def mounted(image, out):
    """Whether the pack folder's mount index (write_mount) was written for exactly these volumes (but for the storage's number, which Android gives anew at a restart)"""
    want = mount_header(image)
    try: have = (out / 'split.romfs').read_bytes()[:32 + len(want)]
    except FileNotFoundError: return False
    same = lambda h: (h[8:40], h[48:])   # the header less each volume's st_dev
    return have[:16] == struct.pack('<8sQ', b'DMSPLIT1', len(image.layout)) and same(have[32:]) == same(want)


def write_mount(image, out):
    """Publish a path-free, read-only RomFS index. The launcher supplies the selected volume."""
    entries, names = bytearray(), bytearray()
    queue = [('', '')]
    for label, path in queue:
        name = label.encode()
        is_file = path in image.files
        if is_file:
            offset, size = image.files[path]
        else:
            children = sorted(image.children(path))
            offset, size = len(queue), len(children)
            queue.extend(children)
        entries.extend(struct.pack('<QQIHBB', offset, size, len(names), len(name), is_file, 0))
        names.extend(name)
    header = bytearray(struct.pack('<8sQQQ', b'DMSPLIT1', len(image.layout), len(entries)+len(names), len(queue)))
    header.extend(mount_header(image))
    image.check()
    tmp = out / 'split.romfs.partial'
    with tmp.open('wb') as f: f.write(header + entries + names); f.flush(); os.fsync(f.fileno())
    os.replace(tmp, out / 'split.romfs')
