"""32-bit programs in the preparation: their modules are translated (arm32_xlate.c) where a 64-bit game's are rewritten (patch_nso.py)."""
import ctypes, os, struct, sys
from pathlib import Path

LIBRARY = 'libnxarm32.so'   # in the APK (platform/android/host/CMakeLists.txt)


def is_32bit(npdm):   # npdm: main.npdm's path, also one inside a package (its own open). The flag for 64-bit instructions is clear
    with npdm.open('rb') as f: head = f.read(0x10)
    return head[:4] == b'META' and not head[0xc] & 1


def library():
    path = LIBRARY if sys.platform == 'android' else str(Path(__file__).with_name('libnxarm32.dylib' if sys.platform == 'darwin' else LIBRARY))
    try: return ctypes.CDLL(path)
    except OSError as e: raise OSError(f'no translator for 32-bit games ({e}): make -C prepare {Path(path).name}') from None


def current(prefix):
    """Whether <prefix>.tr.idx was made by this version of the translator (ARM32_TR_VERSION, which the host checks too)"""
    try:
        with open(f'{prefix}.tr.idx', 'rb') as f: head = f.read(8)
    except FileNotFoundError: return False
    return len(head) == 8 and struct.unpack('<I', head[4:])[0] == ctypes.c_uint32.in_dll(library(), 'arm32_version').value


def translate(src, prefix, log):
    """Write module src's files, <prefix>.patched.bin, .tr.bin, .tr.idx and .fixups.tsv, its lines added to the file log. -> 0 when they are complete"""
    run = library().arm32_translate
    run.argtypes, run.restype = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p], ctypes.c_int
    return run(os.fsencode(src), os.fsencode(prefix), os.fsencode(log))
