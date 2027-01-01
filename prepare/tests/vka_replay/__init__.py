"""Compile the renderer with its own headers and run each scenario in a fresh process."""
import atexit
from functools import lru_cache
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
VKA = REPO / 'runtime/vulkan'


@lru_cache(None)
def _build_dir():
    work = tempfile.TemporaryDirectory()
    atexit.register(work.cleanup)
    out = Path(work.name)
    subprocess.run([sys.executable, "-B", REPO / 'prepare/survey/game.py', "generic-header",
                    REPO / 'runtime/base', out / "game_profile.h"], check=True)
    # The host's platform header requires Bionic or Mach. Only portable memory
    # and timing declarations are needed by the replay on a host test machine.
    (out / "platform.json").write_text(json.dumps({
        "version": 0, "roots": [{"type": "file", "name": str(REPO / 'runtime/base' / header),
                                 "external-contents": str(HERE / 'platform.h')}
                                for header in ("plat.h", "plat_load.h")]}))
    return out


@lru_cache(None)
def _compile(name, sources, tsan=False):
    out = _build_dir()
    exe = out / (name + ("-tsan" if tsan else ""))
    # The skip report uses the private history ring in vka_ctl.c directly.
    ctl = [VKA / "vka_ctl.c"] if name != "skips" else []
    built = subprocess.run([
        "clang", "-std=gnu11", "-O1", "-Werror", "-fsanitize=thread" if tsan else "-fsanitize=address,undefined",
        "-fno-sanitize-recover=all", "-ffunction-sections", "-fdata-sections", "-pthread",
        "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections",
        "-D__ANDROID__=1", "-D_GNU_SOURCE", "-ivfsoverlay", out / "platform.json",
        "-I", REPO / 'runtime/base', "-I", HERE, "-I", out,
        "-I", VKA, "-I", REPO / 'runtime/nvn', "-I", REPO / 'runtime/gpu',
        "-I", REPO / "third_party/vulkan-headers/include", "-I", REPO / 'runtime', "-I", REPO,
        HERE / (name + ".c"), *ctl, *sources, "-lm", "-o", exe,
    ])
    return None if built.returncode else exe   # (remembered too: a broken build is not tried again by every test)


def build_replay(name, *sources, tsan=False):
    exe = _compile(name, tuple(sources), tsan)
    assert exe, f"{name}.c does not build: the compiler's message is above, once"
    return exe


def run_replay(name, *args, sources=(), capture=False, cwd=None, tsan=False):
    # A developer's live renderer switches must not select another test path.
    env = {k: v for k, v in os.environ.items() if not k.startswith("DM_")}
    output = dict(stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) if capture else {}
    exe = build_replay(name, *sources, tsan=tsan)
    return subprocess.run([exe, *args], check=True, env=env, cwd=cwd, timeout=120, **output).stdout


shader_sources = (
    *(VKA / f'vka_memu_{x}.c' for x in ('spv', 'pair', 'lanes', 'many')),
    VKA / 'vka_compute_lanes.c', *sorted(VKA.glob('vka_spv*.c')),
)


texture_sources = (
    HERE / 'sample_draw.c', VKA / 'vka_bind.c', VKA / "vka_imgmem.c", VKA / "vka_hostmem.c",
    REPO / 'runtime/gpu/nvn_tex.c', REPO / 'runtime/gpu/nvn_deswizzle.c',
)


def run_texture(*args, capture=False):
    return run_replay("texture", *args, capture=capture, sources=texture_sources)
