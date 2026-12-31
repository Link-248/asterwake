"""The versions of versions.h."""
from pathlib import Path
import re

_text = (Path(__file__).resolve().parents[2] / 'versions.h').read_text(encoding='utf-8')
SHADERS, LIBRARY, CODE, SURVEY, SEARCH = (m[1] if (m := re.search(rf'(?m)^#define DM_{n}_VERSION "([0-9a-f]{{12}})"$', _text)) else '' for n in ('SHADERS', 'LIBRARY', 'CODE', 'SURVEY', 'SEARCH'))
if not all((SHADERS, LIBRARY, CODE, SURVEY, SEARCH)): raise ValueError('versions.h: a version is missing or not 12 hex digits')
