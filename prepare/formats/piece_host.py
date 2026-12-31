"""The optional length filter for a local source checkout on macOS."""
import ctypes
from pathlib import Path
import subprocess
import tempfile


def load():
    """Build just the filter in private scratch space. The caller caches the loaded function."""
    source = Path(__file__).with_name('piece_lengths.c')
    if not source.is_file(): return None
    try:
        # Avoid triggering the system installation prompt on a Mac without developer tools.
        subprocess.run(['/usr/bin/xcode-select', '-p'], capture_output=True, check=True, timeout=5)
        with tempfile.TemporaryDirectory(prefix='piece-scan-') as folder:
            lib = Path(folder) / 'lengths.dylib'
            subprocess.run(['/usr/bin/clang', '-O2', '-dynamiclib', source, '-o', lib],
                           capture_output=True, check=True, timeout=20)
            return ctypes.CDLL(str(lib))
    except (OSError, subprocess.SubprocessError, AttributeError):
        return None
