"""Load a native search helper from the installed reader or a source checkout."""
import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def load(name):
    """Build just this source in private scratch space. The caller caches the loaded function."""
    path = os.environ.get('DM_AES_LIB')
    source = Path(__file__).with_name(name)
    try:
        if path or not source.is_file(): return ctypes.CDLL(path or 'libnxaes.so')
        if sys.platform == 'darwin':
            # Avoid triggering the system installation prompt on a Mac without developer tools.
            subprocess.run(['/usr/bin/xcode-select', '-p'], capture_output=True, check=True, timeout=5)
            command = ['/usr/bin/clang', '-dynamiclib']
        elif sys.platform.startswith('linux'):
            command = ['cc', '-shared', '-fPIC']
        else:
            return None
        with tempfile.TemporaryDirectory(prefix='reader-') as folder:
            lib = Path(folder) / 'reader.so'
            subprocess.run([*command, '-O2', source, '-o', lib], capture_output=True, check=True, timeout=20)
            return ctypes.CDLL(str(lib))
    except (OSError, subprocess.SubprocessError, AttributeError):
        return None
