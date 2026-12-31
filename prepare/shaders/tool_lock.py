#!/usr/bin/env python3
# The translator program in dmsh_xlate_bin against its lock file prepare/shaders/dmsh_chain.lock: its dlls and the source digest it embeds.
# Usage: tool_lock.py --check-tools   verify that the actual tools match the lock file; on mismatch print [RED] lines and exit 1
#        tool_lock.py --update-lock   rewrite the lock file from the actual tools (run after changing the translator; raise DM_SHADERS_VERSION in versions.h when its output changed)
import os, sys, hashlib, subprocess, shutil
from dmsh_chain import LOCK, XLATE_DIR, xlate_source_sha

def sha16(p): return hashlib.sha256(open(p, 'rb').read()).hexdigest()[:16]

def tools_now():
    """Actual tool fingerprints: translator dll (including the Ryujinx shader library)"""
    t = {}
    for dll in ('dmsh_xlate.dll', 'Ryujinx.Graphics.Shader.dll', 'Ryujinx.Common.dll'): t[dll] = sha16(os.path.join(XLATE_DIR, dll))
    t['xlate_source'] = xlate_embedded()
    return t

def xlate_command(path):
    """The command that starts the translator program at path (the apphost dmsh_xlate in dmsh_xlate_bin): [path] where the apphost runs. The apphost in the repository is the
    Mac's; the dlls beside it are portable, so on Windows it is <path>.exe when there is one (an apphost made for Windows), else `dotnet <path>.dll` (the .NET 10 runtime's
    dotnet on PATH, or DOTNET_ROOT's)"""
    # Linux too starts the dlls with dotnet: the apphost in the repository is a Mach-O file, and starting it there is "Exec format error"
    linux = sys.platform.startswith('linux') and not path.lower().endswith('.dll') and os.path.isfile(path + '.dll')
    if not linux and (os.name != 'nt' or os.path.splitext(path)[1].lower() in ('.exe', '.cmd', '.bat')): return [path]
    if os.path.isfile(path + '.exe'): return [path + '.exe']
    dll = path if path.lower().endswith('.dll') else path + '.dll'
    root = os.environ.get('DOTNET_ROOT')
    exe = 'dotnet.exe' if os.name == 'nt' else 'dotnet'
    dotnet = os.path.join(root, exe) if root and os.path.isfile(os.path.join(root, exe)) else shutil.which('dotnet') or 'dotnet'
    return [dotnet, dll]

NO_RUN = 'does not run'
def xlate_embedded():
    """The source digest the translator embeds (dmsh_xlate --source-sha), or 'does not run (<its first error line>)': without a .NET 10 runtime for the architecture it starts as (a Python
    under Rosetta starts the universal apphost as x86_64) it exits 131 with nothing on stdout, which read as an empty digest and a stale translator (docs/reference/packing.md)"""
    try: r = subprocess.run(xlate_command(os.path.join(XLATE_DIR, 'dmsh_xlate')) + ['--source-sha'], capture_output=True, text=True, errors='replace', timeout=60)
    except (OSError, subprocess.SubprocessError) as e: return f'{NO_RUN} ({e})'
    if r.returncode == 0 and r.stdout.strip(): return r.stdout.strip()
    return '%s (%s)' % (NO_RUN, (r.stderr.strip().splitlines() or r.stdout.strip().splitlines() or [f'exit code {r.returncode}'])[0])

def no_run_message(embedded):
    if os.name == 'nt': return f'the translator {embedded}: it needs the .NET 10 runtime (x64) and dotnet on PATH (winget install Microsoft.DotNet.Runtime.10); unset DOTNET_ROOT if it names another one'
    if sys.platform.startswith('linux'): return f'the translator {embedded}: it needs the .NET 10 runtime and dotnet on PATH (or DOTNET_ROOT naming it)'
    return f'the translator {embedded}: it needs the .NET 10 runtime for this Mac\'s architecture (brew install --cask dotnet-sdk); unset DOTNET_ROOT if it names another one'

def check_tools():
    want = dict(l.rstrip('\n').split('\t', 1) for l in open(LOCK) if '\t' in l and not l.startswith('#'))
    now = tools_now(); ran = not now['xlate_source'].startswith(NO_RUN)
    bad = [f'{k}: lock {want.get(k)} / actual {v}' for k, v in now.items() if want.get(k) != v and (ran or k != 'xlate_source')]
    if not ran: bad.append(no_run_message(now['xlate_source']))
    elif now['xlate_source'] != xlate_source_sha(): bad.append(f'the translator was not built from the in-repo source: embedded source {now["xlate_source"]} / in repo {xlate_source_sha()} (rebuild dmsh_xlate)')
    return bad

if __name__ == '__main__':
    a = sys.argv[1:]
    if a == ['--update-lock']:
        # The lock names the translator the repository ships: a lock written from a build elsewhere (XLATE=<other folder>) without that build
        # in dmsh_xlate_bin left every Mac and Windows packer stopping at "does not match the lock file" (#115, 2026-11-10)
        ship = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dmsh_xlate_bin'))
        if os.path.realpath(XLATE_DIR) != ship:
            sys.exit(f'[RED] the lock names the translator in {ship}, but XLATE points at {XLATE_DIR}: copy that build into dmsh_xlate_bin '
                     '(and commit it with the lock), then run --update-lock without XLATE')
        t = tools_now()
        if t['xlate_source'].startswith(NO_RUN): sys.exit('[RED] ' + no_run_message(t['xlate_source']))
        if t['xlate_source'] != xlate_source_sha(): sys.exit(f'[RED] the translator was not built from the in-repo source (embedded {t["xlate_source"]} / in repo {xlate_source_sha()}): rebuild dmsh_xlate first')
        open(LOCK, 'w').write('# Translation chain tool fingerprints (written by tool_lock.py --update-lock; regenerate after changing tools and commit it)\n' + ''.join(f'{k}\t{v}\n' for k, v in t.items()))
        print('wrote', LOCK)
    elif a == ['--check-tools']:
        bad = check_tools()
        for b in bad: print('[RED] translation chain tools do not match the lock file: ' + b)
        sys.exit(1 if bad else 0)
    else: sys.exit('usage: tool_lock.py --check-tools | --update-lock')
