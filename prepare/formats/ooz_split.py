"""Track native decoder output across a serial Prepare split and its checkpoints."""
import hashlib
import os
from pathlib import Path
from romfs import open as open_dump


class Attempt:
    def __init__(self, library, resume, reuse, profile, mains):
        self.library = library
        self.marker = Path(resume, 'ooz.used') if resume else None
        self.used = bool(self.marker and self.marker.is_file())
        self.refusal = Path(reuse or resume, 'ooz.refused') if reuse or resume else None
        self.profile = profile
        self.mains = mains

    def mark(self):
        if self.used:
            return
        self.used = True
        if self.marker:
            with self.marker.open('wb') as f:
                os.fsync(f.fileno())
            # A checkpoint must never survive a reboot without its decoder marker.
            fd = os.open(self.marker.parent, os.O_RDONLY | os.O_DIRECTORY)
            try: os.fsync(fd)
            finally: os.close(fd)

    def key(self):
        h = hashlib.sha256(self.profile.read_bytes())
        h.update(repr((self.library, os.environ.get('DM_PACKER_COMMIT'))).encode())
        for path in self.mains:
            with open_dump(path, 'rb') as f: h.update(hashlib.file_digest(f, 'sha256').digest())
        return h.hexdigest()

    def remember(self):
        if self.refusal:
            try: self.refusal.write_text(self.key())
            except OSError as e: print(f'split: could not save the decoder choice ({e})', flush=True)


def begin(game, mains, resume, reuse):
    library = os.environ.get('DM_OODLE_OOZ_LIB')
    if not library: return None
    profile = game.table('shader_map.tsv')
    if game.get('provisional', '') == '1' or not profile.is_file():
        print("split: using the game's archive decoder (no independent shader map)", flush=True)
        return None
    attempt = Attempt(library, resume, reuse, profile, mains)
    if attempt.refusal:
        try:
            refused = attempt.refusal.read_bytes()
            if refused == attempt.key().encode():
                print("split: using the game's archive decoder (previous native split rejected)", flush=True)
                return None
        except OSError as e:
            if not isinstance(e, FileNotFoundError):
                print(f'split: could not read the saved decoder choice ({e})', flush=True)
    return attempt
