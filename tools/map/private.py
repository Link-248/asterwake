"""private.py FOLDER: looks through the files of the map for text that must not be public: paths of a computer, addresses, keys, and the patterns in $MAP_PRIVATE_WORDS, one a line (a secret of the
repository, because the list would itself say what it hides). Exits with 1 when there is any, or when the list is missing. Names the file, the line and the pattern's number, never the text: the log is public."""
import os,re,sys
from pathlib import Path
WORDS=[w.strip() for w in os.environ.get('MAP_PRIVATE_WORDS','').splitlines() if w.strip()]
PRIVATE=[r'/Users/',r'(?<!\w)/home/\w',r'/private/',r'[\w.+-]+@[\w-]+\.\w',r'claude\.ai/',r'\b(ghp|gho|github_pat)_\w',r'\b(10|192\.168|172\.(1[6-9]|2\d|3[01]))\.\d+\.\d+',*WORDS]

def found(text):
    """The numbers of the patterns that are in a text"""
    return [i for i,p in enumerate(PRIVATE) if re.search(p,text)]

def main(folder):
    if not WORDS: print('MAP_PRIVATE_WORDS is not set'); return 1
    hits=[f'{f.name} line {n}: pattern {i}' for f in sorted(Path(folder).iterdir()) for n,l in enumerate(f.read_text().split('\n'),1) for i in found(l)]
    print('\n'.join(hits) or 'nothing private'); return bool(hits)
if __name__=='__main__': sys.exit(main(sys.argv[1]))
