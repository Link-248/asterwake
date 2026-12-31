# DSMod companion runtime

The code in `mods/` comes from Eden Duo v1.4.0, runtime 25. It keeps its GPL-3.0-or-later notices. The host adaptation carries its original MIT licence in `LICENSE.host`. The lifted headers under `shim/` retain their own GPL notices.

The C API in `aw_companion.h` accepts one package directory, a title and module build ID, guest-memory accessors and host services. The page worker calls the runtime at 60 Hz while the game is running, reporting when the lower screen is hidden. Redraws publish complete or partial ARGB frames. Runtime callers can also supply panel sizes, multi-touch events and a haptic sink.

## Source checks

Run `python3 test/check_awrt_marks.py <release-tree> --show` against the v1.4.0 source checkout. It checks the lifted files against `src/core/mods` and the listed headers against `src`. Each changed hunk in a lifted file carries an `AWRT` comment. The guest breakpoint bridge, console and reverse-engineering tools are outside the runtime.

## Host tests

Configure this directory with CMake and `-DAW_COMPANION_TEST=ON`. Build `rt_test` and `aux_sink_test`. Run `rt_test --fixtures <scratch-directory>` to exercise the built-in value, version and map packages. The package-argument mode also exercises a compatible external game package and its touch actions.
