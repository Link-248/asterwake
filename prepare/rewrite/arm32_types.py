#!/usr/bin/env python3
"""How a host function's C declaration and its mangled name say what a 32-bit caller passes (ILP32, AAPCS-VFP): arm32_thunks.py makes the calls from it."""

HANDLE_TYPES = (
    'FileHandle', 'DirectoryHandle', 'CacheStorageListHandle', 'AudioRendererHandle', 'AudioOutHandle', 'AudioInHandle',
)


def parse_params(raw):
    raw = raw.strip()
    if not raw or raw == 'void':
        return []
    parts, depth, cur = [], 0, []
    for ch in raw:
        if ch in '([':
            depth += 1
        elif ch in ')]':
            depth -= 1
        if ch == ',' and depth == 0:
            parts.append(''.join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if cur:
        parts.append(''.join(cur).strip())
    return parts


# Separate handles wrap a uint64_t in a struct. AAPCS32 returns them through
# r0's hidden pointer, but passes them by value like the scalar combined handle.
NVN_HANDLE_STRUCTS = ('NVNseparateTextureHandle', 'NVNseparateSamplerHandle')
NVN_U64_TYPES = (
    'NVNtextureHandle', 'NVNimageHandle', 'NVNcommandHandle',
    'NVNbufferAddress', 'NVNtextureAddress',
    *NVN_HANDLE_STRUCTS,
)


# C++ HLE hooks whose AArch64 implementation returns an 8-byte aggregate struct in x0 (uint64_t/int64_t),
# which AAPCS32 returns in memory via a hidden sret pointer in r0 (LanguageCode, TimeSpan, PosixTime,
# CalendarTime, std::chrono::time_point). Verified against ARM32 nnSdk disassembly.
SRET_U64_FUNCS = frozenset((
    '_ZN2nn2oe18GetDesiredLanguageEv',
    '_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE',
    '_ZN2nn2oe25GetProgramTotalActiveTimeEv',
    '_ZN2nn5codec36GetHardwareOpusDecoderProcessingTimeEPKNS0_23HardwareOpusDecoderTypeE',
    '_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderProcessingTimeEPKNS0_34HardwareOpusMultiStreamDecoderTypeE',
    '_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE',
    '_ZN2nn4time18ToPosixTimeFromUtcERKNS0_12CalendarTimeE',
    '_ZN2nn4time19StandardSteadyClock3nowEv',
    '_ZN2nn4time23StandardUserSystemClock3nowEv',
    '_ZN2nn4time26StandardNetworkSystemClock3nowEv',
    '_ZN2nn4time25AdjustableUserSystemClock3nowEv',
    '_ZN2nn4time28AdjustableNetworkSystemClock3nowEv',
    '_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_',
))


def classify_ret(ret_c, mangled=''):
    if mangled in SRET_U64_FUNCS:
        return 'R'
    t = ' '.join(ret_c.replace('*', ' * ').split())
    if t == 'void':
        return 'v'
    if '*' in t:
        if 'char' in t:
            return 'S'
        return 'P'
    if t in NVN_HANDLE_STRUCTS:
        return 'R'
    if any(k in t for k in ('int64_t', 'uint64_t', 'long long', 'off_t', *NVN_U64_TYPES)):
        return 'l'
    if t == 'float':
        return 'f'
    if t == 'double':
        return 'd'
    return 'i'


def classify_param(param_c, mangled, idx):
    t = ' '.join(param_c.replace('*', ' * ').split())
    if '...' in t:
        return None  # variadic: handle manually if needed
    # Function pointer parameter
    if '(*' in param_c:
        return 'i'
    # Check pointer-to-pointer (Display**, Layer**, void**, AudioRendererHandle*)
    if t.count('*') >= 2:
        return 'Q'
    if '*' in t:
        if 'size_t *' in t and 'const' not in t:
            return 'Z'
        # OpenFile(uint64_t *out, ...), OpenDirectory(uint64_t *out, ...), OpenAudioRenderer(void **h, ...)
        if idx == 0 and 'const' not in t and any(f'EPNS0_{len(h)}{h}E' in mangled or f'EPNS_{len(h)}{h}E' in mangled for h in HANDLE_TYPES):
            return 'Q'
        return 'P'
    if t.startswith('float'):
        return 'f'
    if t.startswith('double'):
        return 'd'
    if any(k in t for k in ('size_t', 'uintptr_t', 'intptr_t', 'ssize_t', 'ptrdiff_t')):
        return 'i'
    if any(k in t for k in ('int64_t', 'uint64_t', 'long long', *NVN_U64_TYPES)):
        # Check if this uint64_t is actually a 4-byte ARM32 handle struct passed by value!
        if any(f'NS0_{len(h)}{h}E' in mangled or f'NS_{len(h)}{h}E' in mangled for h in HANDLE_TYPES):
            # In ReadFile/WriteFile/GetFileSize/SetFileSize, off is int64_t (l) while handle is uint64_t (H/X)!
            if 'uint64_t' in t:
                return 'X' if ('CloseFile' in mangled or 'CloseDirectory' in mangled or 'CloseCacheStorageList' in mangled) else 'H'
        return 'l'
    if any(k in t for k in ('int32_t', 'int ', 'short', 'signed')):
        if 'unsigned' not in t and 'uint' not in t:
            return 's'
    return 'i'


def split_mangled_head_tail(m):
    """Split _ZN...E<params> into (head including closing E of function name, params)."""
    if not m.startswith('_ZN'):
        return m, ''
    # Walk nested name components until depth returns to 0
    i, depth = 2, 0
    n = len(m)
    while i < n:
        c = m[i]
        if c == 'N' or c == 'I':
            depth += 1
            i += 1
        elif c == 'E':
            depth -= 1
            i += 1
            if depth == 0:
                return m[:i], m[i:]
        elif c == 'L':
            i += 1
            if i < n and m[i].isalpha():
                i += 1
            while i < n and (m[i].isdigit() or m[i] == 'n'):
                i += 1
        elif c.isdigit():
            j = i
            while j < n and m[j].isdigit():
                j += 1
            ln = int(m[i:j])
            i = j + ln
        elif c == 'S':
            i += 1
            while i < n and m[i] != '_':
                i += 1
            if i < n:
                i += 1
        else:
            i += 1
    return m, ''


def parse_mangled_params(tail):
    """Split an Itanium C++ mangled parameter list into individual parameter type strings."""
    out, i, n = [], 0, len(tail)

    def read_type():
        nonlocal i
        start = i
        while i < n and tail[i] in 'PRKVO':
            i += 1
        if i >= n:
            return tail[start:i]
        c = tail[i]
        if c == 'N':
            i += 1
            depth = 1
            while i < n and depth > 0:
                ch = tail[i]
                if ch in 'NI':
                    depth += 1
                    i += 1
                elif ch == 'E':
                    depth -= 1
                    i += 1
                elif ch.isdigit():
                    j = i
                    while j < n and tail[j].isdigit():
                        j += 1
                    i = j + int(tail[i:j])
                elif ch == 'S':
                    i += 1
                    while i < n and tail[i] != '_':
                        i += 1
                    if i < n:
                        i += 1
                else:
                    i += 1
        elif c == 'S':
            i += 1
            if i < n and tail[i] in 'tabdio':
                i += 1
            else:
                while i < n and tail[i] != '_':
                    i += 1
                if i < n:
                    i += 1
        elif c == 'D':
            i += 2
        elif c == 'F':
            i += 1
            while i < n and tail[i] != 'E':
                read_type()
            if i < n:
                i += 1
        elif c.isdigit():
            j = i
            while j < n and tail[j].isdigit():
                j += 1
            i = j + int(tail[i:j])
        else:
            i += 1
        return tail[start:i]

    while i < n:
        out.append(read_type())
    return out
