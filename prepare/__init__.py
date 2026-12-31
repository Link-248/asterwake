"""The preparation makes a game's files ready to run. Importing this package puts its folders on the module path: every part is imported by its bare name."""
import sys
from pathlib import Path

sys.path[:0] = [p for d in sorted(Path(__file__).resolve().parent.iterdir()) if d.is_dir() and d.name not in ('tests', '__pycache__') and (p := str(d)) not in sys.path]
