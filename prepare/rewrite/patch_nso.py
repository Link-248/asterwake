# Generic NSO rewriter: Switch aarch64 module → an image that can execute natively on Android.
# Usage: patch_nso.py <NSO file> <output dir> <module name> [--target apple|android]
# Rewrites:
#   x18 read/write      → thread slot K18 (TSD, via tpidrro_el0; --target android: the block at [tpidr_el0 + 0x10], see "Targets")
#   mrs tpidr_el0       → read thread slot KTLS; msr tpidr_el0 → write KTLS
#   mrs tpidrro_el0     → read thread slot KTLR (Horizon ThreadLocalRegion pointer)
#   any of these with x18 as its register → a copy between thread slots, K18 among them (site_slot_copy; the host gate writes K18 for mrs x18, cntpct_el0)
#   svc #n, mrs cntpct_el0 → host gate (gate address taken from thread slot KGATE; once in C, gates.tsv is looked up by return point)
#   sub sp, sp, xN      → xN rounded up to 16 first (Apple's kernel faults on a misaligned sp, Horizon does not; site_sp_align)
#   sub sp, sp, #imm … add sp, sp, #imm with imm not a multiple of 16 → both rounded up to 16, when nothing between them reaches past the frame (odd_sp_frames)
#   ldxr* / ldxp → ldaxr* / ldaxp, stxr* / stxp → stlxr* / stlxp: every exclusive access gets acquire or release ordering (exclusive_order_sites; the games ran on the Switch's Cortex-A57 without it)
#   stlr* followed by a plain ldr* [Xn] → ldar*: the load sees no older value than the store allows (store_load_sites; two threads that each set a flag and read the other's hung without it)
#   a plain store of a constant followed by ldar* and a branch on it → the store, then dmb ish, in the patch area (flag_store_sites: a flag another thread must see first; Trinity's rendezvous parked for good)
#   a task ring's plain item store, and the plain load of its tail before an item is taken → the access, then dmb ish, in the patch area (ring_sites: a worker saw the new tail with the slot still empty)
#   an allocator's check before it fills a new block with 0x7fbfffff → always past the fill (fill_sites: 5.5 GB of fresh memory touched at boot)
#   spin wait loops     → a copy whose back-edges pass a spin gate (the host yields there; a busy poll costs nothing on the Switch, see "Spin waits")
#   Registered cuts (CUTS of the patch files, restricted by NSO build ID, see "Registered patches"): before rewriting, the original bytes are asserted one by one and any mismatch aborts; results are listed in <name>.cuts.tsv
#   Function-matched cuts (MATCH_CUTS of the selected game's patches.py): unknown builds only, unique complete-function and direct-callee fingerprints, then original-byte assertions
#   Registered observation gates (OBS of the patch files, restricted by build ID): one instruction at the entry is replaced with "enter the host observation callback → execute the original instruction → jump back", so diagnostics modify zero code at runtime; listed in <name>.obs.tsv
# The key page only stores "actual key number × 8" at the end of the data segment, and patch code fetches thread slots indirectly through the key page: the loader may use any key number.
# Output: <name>.patched.bin (key page and patch area appended after the image at PATCH_OFF; when that would start beyond 112 MB the patch area sits before the base, see FAR; a text longer than a B reaches adds a second one after the image, see TWO), <name>.fixups.tsv (layout and key page index header), <name>.gates.tsv, <name>.sites.tsv, <name>.cuts.tsv, <name>.obs.tsv, <name>.changed.tsv (the text words whose instructions no longer run as the file has them)
import shlex
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import nso
from rewrite_image import Rewrite, Progress
from rewrite_workers import worker_count, handle_termination
from rewrite_rules import apply_rules
from rewrite_engines import patch_engines
from rewrite_discovery import find_code, find_sites
from rewrite_memory import patch_memory
from rewrite_functions import analyze_functions
from rewrite_sites import patch_sites
from rewrite_gates import place_gates
from rewrite_stubs import install_stubs
from rewrite_output import write_files


def load(args):
    args = list(args)
    import capstone
    if capstone.cs_version()[0] != 5:   # the rewriter uses Capstone 5's names (CS_ARCH_ARM64, ARM64_OP_*), which Capstone 6 renamed: see "Capstone API version" in docs/reference/rewriter.md
        sys.exit(f'[RED] Capstone {capstone.__version__} is unsupported; the rewriter requires Capstone 5.x. Run: {shlex.join([sys.executable, "-m", "pip", "install", "capstone>=5,<6"])}')
    workers = worker_count()
    progress = Progress()
    progress('load')
    # Targets: where the rewritten code finds this thread's slots. apple (the default, the output as it always was): tpidrro_el0 is the pthread TSD array and a slot is
    # tpidrro_el0 + key page entry (the key number × 8). android: Linux keeps tpidrro_el0 at 0 for arm64 tasks and tpidr_el0 is Bionic's thread pointer, whose TCB word 2
    # (TLS_SLOT_APP, left to applications) holds the host's slot block (runtime/base/plat_android.c); a slot is [tpidr_el0 + 0x10] + key page entry (the slot's offset in the block).
    # The android form is one instruction longer (ldr after the mrs); the loader refuses a module of the other target (fixups TARGET_ANDROID). platform/android/PORTING.md "Thread slots"
    ARGS = args.copy()
    TARGET = 'apple'
    if '--target' in ARGS:
        ti = ARGS.index('--target')
        if ti + 1 >= len(ARGS) or ARGS[ti + 1] not in ('apple', 'android'): sys.exit('[RED] --target takes apple or android')
        TARGET = ARGS[ti + 1]; del ARGS[ti:ti + 2]
    if len(ARGS) != 3: sys.exit('usage: patch_nso.py <NSO file> <output dir> <module name> [--target apple|android]')
    src, outdir, NAME = ARGS
    rw = Rewrite(NAME, outdir, TARGET, workers, progress)
    rw.script = __file__
    rw.args = args   # preserve the option order on the second pass
    # An NSO, or an NRO (a module the game loads at run time with nn::ro, Super Smash Bros. Ultimate's fighter code), rewritten as an NSO of the same layout would be. nso.py checks the file
    # against its header before anything is allocated (a damaged module stops here with a [RED] line)
    rw.load(nso.cli_read(src))
    return rw


def main(args):
    rw = load(args)
    apply_rules(rw)
    patch_engines(rw)
    find_code(rw)
    patch_memory(rw)
    find_sites(rw)
    analyze_functions(rw)
    patch_sites(rw)
    place_gates(rw)
    install_stubs(rw)
    from rewrite_spin import patch_spins
    patch_spins(rw)
    write_files(rw)


if __name__ == '__main__':
    handle_termination()
    main(sys.argv[1:])
