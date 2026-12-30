# Contributing

Issues and pull requests are welcome. This page says how a change gets into Asterwake. What the code does and where things are is in [AGENTS.md](AGENTS.md), [platform/android/README.md](platform/android/README.md) and [docs/development.md](docs/development.md).

The Android app prepares games on the phone. Its Java launcher starts a C game process. The [Linux host](platform/linux/README.md) shares the C code and Vulkan renderer.

## Reporting a problem

Open an issue with the **Android bug report** form. It asks for what a problem is traced with: the phone, chip, RAM and Android version, the GPU driver (system or Turnip, and its version), the game's title ID and version, the app version, and the log of the run.

- **The log.** Tap a game's ⋯ › **Share log** (that game's newest run), or Settings › **Share log**. After "The game stopped unexpectedly", the dialog's **Share log** also sends a short digest of the run. With `adb`, the logs are in `/sdcard/Android/data/<app>/files/logs/`; for a crash, add `adb logcat -d -b crash` ([platform/android/TESTING.md](platform/android/TESTING.md#7-send-the-log-back)).
- **A summary.** `python3 tools/log_digest.py <log, folder of logs or zip>` prints about 50-80 lines: the device and driver, the stage the run reached, the crash, the `[RED]` lines and the frame rate. It leaves out key-like lines.
- Look at what you attach before you attach it.

Questions, ideas and reports that a game runs on your phone go in the **Question, idea or development topic** form.

## Never game files or keys

Never commit or attach game files, keys, title keys or anything extracted from a game: RomFS, code modules, shaders, packs, dumps. Game files and their extractions stay with the game's dump folder ([AGENTS.md](AGENTS.md)). Logs, screenshots, title IDs, build IDs and offsets are fine. Do not add anything that asks for keys or explains how to obtain games.

## Before you start

- Read [AGENTS.md](AGENTS.md): it lists where to start for each kind of task, and the rules for profiles, per-build knowledge and shader translation.
- Read [Architecture](docs/architecture.md): nine rules that say where a change belongs, and maps of the modules. `./check quick` tests them, here and on GitHub.
- A crash, a hang or a wrong picture: search the [symptom index](docs/agents/symptoms.md) for the text in the log first.
- Work on one game: read its note, `titles/<id>/README.md`, from the [games table](titles/README.md#games). [Experimental games](docs/guides/experimental-games.md) lists the open problems.
- Prefer a fix that holds for every game to a game-specific rule, and fix a bug at its cause, not by hiding the symptom ([AGENTS.md](AGENTS.md)). Driver differences key on what the driver reports (`driverID`, features), never on its name.
- Performance work (frame pacing, power, heat, memory, load times) counts as much as correctness.

## A pull request

- **One change per PR, off the current `main` branch.** Rebase on `main` rather than merging it in. A branch forked before a history rewrite carries old copies of public commits and cannot be merged, whatever the merge button says: start a new branch from the current `main` and cherry-pick your own commits onto it.
- **Commits.** Each commit message says what changed and why, in plain English sentences, as the history does: the symptom, the cause, the fix, and what was measured or checked.
- **Source only.** Leave out binaries, including translator libraries, APKs, GPU drivers and shader libraries.
- **Tool changes.** If the output changes, raise the matching number in `versions.h` ([Versions](platform/android/SHADERS.md#versions)). For shader changes, compare the same keys with both builds and report which stages and games differ.
- **Nothing under `third_party/`.** Vendored code is pinned at a version ([third_party/README.md](third_party/README.md)); describe the change you need and the maintainer applies it as a documented version bump.
- **Per-game values** go in the game's profile (`titles/<id>/`), not in code. Fixed addresses are gated by the module's build ID ([AGENTS.md](AGENTS.md)). A new environment switch gets its row in `docs/env_switches.tsv`.
- **Where findings go.** A fact about one game goes in its note (`titles/<id>/README.md`). A general mechanism gets an entry in `docs/reference/<subsystem>.md` (Symptom, Cause, Fix, Found on), with a link from the [symptom index](docs/agents/symptoms.md). A new game takes its profile, its note and its row in the games table ([titles/README.md](titles/README.md)).
- **Language.** English in code, comments, log messages and the app's text. Lines in the log for something unimplemented or wrong start with `[RED] `.
- **The PR text.** Fill in the template: what and why, what was checked (tests, games, phone, drivers), and which docs changed.

## Checking a change

CI runs the host, sanitizer and Python tests and the linters on every push to `main` and on every pull request; the runs of a contributor from outside the project start once the maintainer approves them. CI has no phone, so run the checks below yourself too and say in the PR which ran ([Checking a change for Android](docs/agents/06-dev-loop.md#checking-a-change-for-android); by what the change touches: [Before you open a pull request](docs/agents/06-dev-loop.md#7-before-you-open-a-pull-request)).

1. **Unit tests**: `make -C runtime/tests GAME=<id> run`, and `make -C runtime/vulkan/tests GAME=<id> run` when the change reaches graphics or shader translation. The maintainer runs them on macOS, so new tests must pass there: no `-no-pie`, no AddressSanitizer leak detection, no Linux-only flags such as `MAP_FIXED_NOREPLACE`.
2. **Python tests**: `python3 tools/run_tests.py`, all of them with the launcher's, or only some by parts of their file names (`python3 tools/run_tests.py nup romfs`). `./check` runs these, the unit tests, the lint and the rules of the architecture in one go; `./check quick` leaves the tests out.
3. **Phone runs** with the test app (`dev.nxnative.android`, [platform/android/TESTING.md](platform/android/TESTING.md)): about 20 s of play past the level load, on the system driver **and** on a Turnip driver ([Custom GPU drivers](platform/android/README.md#custom-gpu-drivers)). Name the games, their versions, the phone and both drivers, and the numbers before and after when the change is about speed, memory, power or heat. Use a copied save, never your only one ([Saves](platform/android/TESTING.md#saves)).

Say what was not checked too.

## Large changes

- **Agree on the scope first.** Open an issue before writing a change that adds a device class or a GPU vendor, adds a second implementation of an existing path, or runs to more than about 1,000 lines. A large PR built on an older `main` can rarely be reviewed or merged, however well it was tested.
- **One concern per PR.** A launcher feature, a host change and one game's fixes are separate PRs, each on the current `main`.
- Check the [device requirements](README.md#install) when proposing support for another device class.

## How changes get in

The maintainer reviews every PR against [the review checklist](docs/agents/07-pr-review.md), builds and tests it on the current tree, runs it on the phone, and merges it into `main`, so the PR shows as merged and its author as a contributor. The maintainer may ask for a split, or rebase a PR that conflicts with `main`. A merged change reaches players with the next release.
