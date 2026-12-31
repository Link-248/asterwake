"""A shader's key: the first 16 hex digits of the SHA-256 of its control section's own bytes and its code, as the host computes it when the game hands the shader over
(vka_shader.c, nvn_keys.h keys_hash). Everything that names a shader uses this key: the split, the library, the profile's tables and the replay."""
import hashlib, struct

CTL_MAGIC = bytes.fromhex('34127698')
NVN2_KEY_CTL = 0x48


def nvn2_ctl(ctl):
    """An NVN2 (Switch 2) control section: version 0xc9 at +4, the code area's length at +0x44 (dmsh_ampere.py). +0x30 holds the section's length in BNSH files (0xd8; 0xd0 in
    effects, 0x930 / 0x338 in sead's primitive drawer) and 0 in agl's BAHS files and in memory, so the key takes the first 0x48 bytes with +0x30 as zero (the host's keys_hash)"""
    return len(ctl) >= NVN2_KEY_CTL and ctl[:4] == CTL_MAGIC and ctl[4:8] == b'\xc9\0\0\0'


def ctl_len(ctl):
    """Number of control bytes in the key: an NVN2 section's own length (+0x30; the host's keys_hash takes the same); else control +0x20 holds the section's own length. Every control section of Mario, Fire Emblem Engage, Metroid Dread and 13 Sentinels is at least 0x880 bytes, so the first 0x880 are used;
    SDK 10's Super Mario 3D World + Bowser's Fury has 2,888 that are only 0x850 bytes (the bfsha in ShaderData, 6 layouts), with other data right after them, so only their own length is used (the same as the host's keys_hash)"""
    if nvn2_ctl(ctl): return NVN2_KEY_CTL
    n = struct.unpack_from('<I', ctl, 0x20)[0]
    return n if 0x760 <= n < 0x880 else 0x880


def key_ctl(ctl, skip=(0, 0)):
    """The control bytes in the key: ctl_len of them, with the range skip (offset, length: the profile's shader_key_skip) as zeros (the host's keys_hash does the same). Batman: Arkham Knight's engine shares one control section
    among shaders whose sections differ only in GLSLC's compile information (+0x778..+0x791, +0x7d0..+0x7e7; its shader_key_skip 0x770+0x78): masked, its 24,721 sections are 5,615"""
    c = ctl[:ctl_len(ctl)]
    if nvn2_ctl(ctl): return c[:0x30] + bytes(4) + c[0x34:]
    return c[:skip[0]] + bytes(skip[1]) + c[skip[0] + skip[1]:] if skip[1] and skip[0] + skip[1] <= len(c) else c


def skey(ctl, code, layout=False, skip=(0, 0)):
    h = hashlib.sha256(key_ctl(ctl, skip)); h.update(code)
    base = h.hexdigest()[:16]
    return compute_key(base, ctl) if layout else base


def compute_key(base, ctl):
    # Only an NVN2 compute program with a complete layout can have a second identity.
    # The first 8 bytes, original key, four little-endian words and 9 driver bytes match vka_shader.c.
    if len(ctl) < 0xbc or not nvn2_ctl(ctl) or ctl[0x56] != 5: return None
    local, shared, driver = compute_layout(ctl)
    if not all(local) or shared > 0xffffffff: return None
    return hashlib.sha256(b'NVN2-CS1' + bytes.fromhex(base) + struct.pack('<4I', *local, shared) + driver).hexdigest()[:16]


def compute_layout(ctl):
    """Translation inputs beyond the NVN2 lookup key. Match compute_facts and shader_job.job_for's nvn2_cs, ignoring padding."""
    facts = compute_facts(ctl)
    driver = ctl[0xa9:0xab] + ctl[0xb1:0xb6] + ctl[0xba:0xbc]
    return tuple(facts['local']), facts['shared'], bytes(driver)


def compute_facts(ctl):
    """The split and the run-time layer use the same workgroup dimensions and 16-byte shared memory alignment."""
    at = 0x58 if nvn2_ctl(ctl) else 0x748
    x, y, z, shared = struct.unpack_from('<4I', ctl, at)
    return {'local': [x, y, z], 'shared': (shared + 15) // 16 * 16}
