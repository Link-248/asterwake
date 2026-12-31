"""The game decoder session, Android verification and recovery."""
import re, split_config, struct, subprocess, sys, uepak
from archive_fields import red
from romfs import open, os
from split_progress import stage


class ForParent(BaseException):
    """A file worker met a job only the main interpreter may do: a file read whole of WORKER_FILE bytes or more (one at a time), or a stream for the game's own
    decoder (one session for the process). No reader's error handling catches it; the main interpreter scans the file itself"""

class DecoderServiceError(SystemExit):
    """The Android decoder could not start, answer a request or verify its final reply count."""


_OODLE = None
_OOZ = None   # native attempt for this serial split, including its resumed results
DECODER_RESTART_LIMIT = 3
_decoder_restarts = 0
_PROBE_DECODER = True
_NATIVE = ''   # the app's own decoder library, for a game whose program has none
STOPPED = re.compile(r'(?:game called nn::diag abort|\[dm\] (?:FATAL |CRASH sig=|fault:))[^\n]*')   # the host's own word on why it ended

def possible_decoder(img):
    return (b'LZ5_decompress_safe\0' in img or b'OodleLZ_Decompress\0' in img or
            b'oodlelzcompressors.cpp' in img and b'asked to decode Legacy compressor' in img)

def choose_decoder(img, has_packages):
    """On Android: the game's own decoder when its program can have one, else the app's, instead of a host that stops because it finds none"""
    global _PROBE_DECODER, _NATIVE
    own = possible_decoder(img)
    _PROBE_DECODER, _NATIVE = bool(has_packages) and own, '' if own else os.environ.get('DM_OODLE_OOZ_LIB', '')

def oodle_ask(comp, n):
    """Send one stream to the game's Oodle or LZ5 decoder (hle_oodle.c). Return (bytes or None, host gone)."""
    global _OODLE
    if split_config.IN_WORKER: raise ForParent
    phone = sys.platform == 'android'
    if _OODLE is None:
        import tempfile
        err = tempfile.TemporaryFile(mode='a+b') if phone else tempfile.TemporaryFile()
        try:
            if phone:
                if rd := os.environ.get('DM_SPLIT_RESUME'):
                    os.makedirs(rd, exist_ok=True)
                    with open(os.path.join(rd, 'decoder.active'), 'wb') as f: os.fsync(f.fileno())
                if _OOZ: _OOZ.mark()
                from android_oodle import Decoder
                try: proc = Decoder(split_config.GAME, sys.argv[2], err, stage, _OOZ.library if _OOZ else _NATIVE)
                except (OSError, ValueError, RuntimeError, ImportError, KeyError) as e:
                    err.seek(0)
                    detail = err.read().decode(errors='replace').strip()
                    raise DecoderServiceError(f'[RED] cannot start the archive decoder service: {e}' + (f'\n{detail}' if detail else '')) from e
            else:
                host, mods = os.environ.get('DM_OODLE_HOST'), os.environ.get('DM_OODLE_MODULES')
                if not host or not mods: red("Oodle- or LZ5-compressed game files: set DM_OODLE_HOST (the Mac host, make -C runtime GAME=<id> dmhost) and DM_OODLE_MODULES (the rewritten modules) to decode them with the game's own decoder")
                proc = subprocess.Popen([host, mods], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=err, env=dict(os.environ, DM_OODLE_SERVE='1'))
        except BaseException:
            err.close()
            raise
        _OODLE = proc, err
    p, err = _OODLE
    if phone:
        if p.gone: return None, True
        try:
            data = p.request(comp, n)
            if data is None and _OOZ:
                raise DecoderServiceError(f'native archive decoder refused a {len(comp)} → {n} byte stream')
            return data, False
        except TimeoutError as e: raise DecoderServiceError(f'[RED] archive decoder service: {e}') from e
        except (OSError, EOFError, ValueError):
            p.gone = True
            return None, True
    try:
        p.stdin.write(struct.pack('<QQ', len(comp), n)); p.stdin.write(comp); p.stdin.flush()
        got = struct.unpack('<Q', p.stdout.read(8))[0]
        if got == n:
            data = p.stdout.read(n)
            if len(data) == n: return data, False
        elif got == 0: return None, False   # the decoder refused the stream and can serve another
    except (OSError, struct.error): pass
    return None, True

def oodle_said():   # what the host wrote so far
    assert _OODLE
    if sys.platform == 'android':
        # Binder passed a duplicate of this fd. Seeking would also move the host's stderr offset.
        proc, log = _OODLE
        if proc.gone and proc.last_log is not None: return proc.last_log
        fd = log.fileno()
        message = os.pread(fd, os.fstat(fd).st_size, 0).decode(errors='replace')
        if proc.gone: proc.last_log = message
        return message
    _OODLE[1].seek(0)
    return _OODLE[1].read().decode(errors='replace')

def oodle_red(comp, n, gone):
    output = oodle_said()
    if len(output) > 3000:
        cause = STOPPED.search(output)
        middle = cause[0][:512] + '\n...\n' if cause and cause.end() > 1500 and cause.start() < len(output) - 1500 else ''
        output = output[:1500] + '\n...\n' + middle + output[-1500:]
    if gone and sys.platform == 'android':
        raise DecoderServiceError(f"[RED] archive decoder service exited or sent an incomplete reply on a {len(comp)} → {n} byte stream\n{output}")
    red(f"the {'native' if _NATIVE else 'game' + chr(39) + 's'} decoder in the host failed on a {len(comp)} → {n} byte stream that starts with {comp[:8].hex(' ')}; ---- host output ----\n" + output)

def oodle_answer(comp, n):
    """oodle_ask, once more in a new decoder when Android ended the last one: it left no word of its own, so the stream is not to blame"""
    s, gone = oodle_ask(comp, n)
    if not gone or sys.platform != 'android' or STOPPED.search(said := oodle_said()) or '[RED]' in said: return s, gone
    try: oodle_red(comp, n, gone)
    except DecoderServiceError as e: restart_decoder(e)   # raises it when this split takes no new decoder
    print(f'split: the archive decoder ended without a fault of its own; asking a new one for the same {len(comp)} → {n} byte stream', flush=True)
    return oodle_ask(comp, n)

def oodle(comp, n):
    s, gone = oodle_answer(comp, n)
    if s is None: oodle_red(comp, n, gone)
    return s

def oodle_supposed(comp, n):
    """A stream a blind scan only supposes (uepak.shader_map_entries): None when the decoder refuses it, or main has no decoder to refuse it (hle_oodle.c lzd_find: OCTOPATH TRAVELER's Unreal 4.18 links no
    Oodle, desktop probe). Prepare requires a live reply for a credible candidate; a service exit leaves its contents unknown"""
    s, gone = oodle_answer(comp, n)
    if gone and (sys.platform == 'android' or 'no streaming decoder to find' not in oodle_said()): oodle_red(comp, n, gone)
    return s

def finish_decoder(interrupted):
    global _OODLE
    if sys.platform == 'android' and _OODLE:
        (proc, log), _OODLE = _OODLE, None
        with log:
            try: proc.close(interrupted=interrupted)
            except (OSError, ValueError) as e: raise DecoderServiceError(f'[RED] archive decoder service: {e}') from e
            finally:
                print(f'archive scan: AES {uepak.aes_bytes} bytes in {uepak.aes_seconds:.2f} s, '
                      f'decoder {proc.requests} replies, {proc.input_bytes} bytes in, {proc.output_bytes} bytes out '
                      f'in {proc.request_seconds:.2f} s including transfer', flush=True)
                log.seek(0)
                verbose = os.environ.get('DM_LOG') == 'all'
                for line in log:
                    if verbose or b'DM_OODLE_SERVE:' in line:
                        print(line.decode(errors='replace').rstrip(), flush=True)

class UnverifiedCheckpoints(Exception): pass

def verify_decoder(rd):
    pending = os.path.join(rd, 'decoder.pending') if rd and sys.platform == 'android' and _OODLE else None
    if rd and sys.platform == 'android':
        active = os.path.join(rd, 'decoder.active')
        if pending: os.replace(active, pending)
        elif os.path.isfile(active):
            # Killed after the last checkpoint but before the handshake. A partial resume
            # with more decoder work can finish normally. A wholly cached session cannot.
            raise UnverifiedCheckpoints('the decoder did not verify its completed checkpoints')
    finish_decoder(interrupted=False)
    return pending

def restart_decoder(error):
    """Try anyway drops the decoder that lost this stream. The next request opens a new one."""
    global _decoder_restarts
    if sys.platform != 'android' or os.environ.get('DM_SPLIT_INCOMPLETE') != '1' or not _OODLE or (_OOZ and _OOZ.used) or _decoder_restarts >= DECODER_RESTART_LIMIT: raise error   # the native attempt's errors go to main's fallback
    if rd := os.environ.get('DM_SPLIT_RESUME'):
        # This host cannot verify its earlier replies. Retry must discard these checkpoints even if a later host finishes cleanly.
        os.replace(os.path.join(rd, 'decoder.active'), os.path.join(rd, 'decoder.pending'))
    finish_decoder(interrupted=True)
    _decoder_restarts += 1
