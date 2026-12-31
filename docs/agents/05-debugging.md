# 05 — Debugging recipes

## Reading a crash report

```
[dm] CRASH sig=11 addr=0 pc=main+0x373e04 lr=main+0x373dd8 sp=0x7066dd6370
x0=… x28=…
[dm] bt: main+0x373dd8 main+0x2ea2ac …          frame-pointer backtrace
[dm] fp=…  0x100 bytes below sp: …                 the 32 words below sp (the frame that was just popped)
[dm] stack scan sp=…: [-72]main+0x57a14 [+24]main+0x57618 …   every word near sp that resolves to a module or host symbol
[dm] thread 0x1001 'main thread' …                  all guest threads, what they wait on, their backtraces
```

- `pc` and `lr` are module-relative (`main+…`, `sdk+…`) or host symbols. Module offsets are the same as in the decompressed NSO and the ELF (Ghidra adds 0x100000).
- Check the register values. A large unsigned index such as `0xfffffffe` can come from widening −2. If `pc` and `lr` point to the same invalid address, check the saved return address on the stack.
- Check the signal and the first guest frame. A host assertion can also end in `SIGABRT`.
- When the frame-pointer backtrace is empty, the stack scan's negative offsets (below `sp`) show the return addresses of the calls the crashing function made last.
- `[dm] *xN:` lines show the first six words each register points at (read safely, so a bad pointer is skipped). A word inside a module prints as `main+…`: the first word of an object is its vtable, which names its class, and comparing it with the class's own vtable shows whether the object was destroyed (a base-class vtable) or rebuilt.

## Pipeline compile waits

Check whether the pause recurs on a second visit with the same driver. Compare [cold and warm runs](../../platform/android/TESTING.md#cold-and-warm-playability-runs).

## Ghidra / objdump

Use the [original module](02-survey.md#ghidra-and-objdump) for the affected build. `tools/ghidra/Decompile.java` accepts a comma-separated list of module offsets. To inspect the instructions around a return address, use

```sh
objdump -d --start-address=0x2ea1c0 --stop-address=0x2ea2b0 "$WORK/main.elf"
```

## Probes without a debugger (`DM_PROBE`)

Use `DM_PROBE=main:4290c0,main:9712c` to log registers and backtraces at module offsets. Check the instructions and build ID first. Choose a function entry or a site where x16 is free. Avoid PC-relative instructions. See `runtime/shell/probe.c`.

Per-probe suffixes, in this order:

| Suffix | Effect |
|---|---|
| `@off`, `@*off`, `@xN+off`, `@*xN+off`, `@*xN+off+add` | Print 16 bytes at x0+off (or xN+off); `*` dereferences that address first, and `+add` moves on that many bytes from the pointer read (`@*x0+48+8` on an `al::LiveActor` is its position, `al::getTrans`) |
| `?xN=val`, `?[xN+off]=val` | Only report hits where the register (or the 64-bit word at xN+off) equals `val` (hex); others pass silently. E.g. `main:4743c0?[x0+30]=781548` = only allocations into the heap whose size field is 0x781548 |
| `!xN` | Treat xN as a `sead::ExpHeap` and print its free and used blocks (offset+size, `p` + alignment pad) |

The `!xN` heap walk takes the layout of the game's sead version from `DM_PROBE_HEAP=<name>,<start>,<size>,<free list>,<used list>` (hex offsets in the heap object; default Mario's `0,28,30,b0,c8`, Breath of the Wild's `28,38,40,e0,f8`; find them in the heap's constructor and `tryAlloc`). `DM_PROBE_HEAPNAME=<text>` reports only hits whose heap name contains the text (resource heaps are named after their file), `DM_PROBE_HEAPWORDS=1` adds the first two words of each used block (a vtable names the object), `DM_PROBE_HEAPFRAME=<vtable offset in main>` prints heaps of that class as frame heaps (head, tail, free), and `DM_PROBE_HEAPRAW=1` dumps the heap object's first 0x130 bytes, to find another class's fields.

`DM_PROBE_ALL=1` adds x9–x18; `DM_PROBE_X2=<bytes>` dumps the memory x2 points to.
`DM_PROBE_FRAMES=3000-3001` restricts observations to those presented frames
(a single frame is also accepted); `DM_PROBE_LIMIT=20` caps printed hits per
probe. These controls bound a late-game observation without logging startup.

Use `DM_PROBE_WATCH` for a write watch or `DM_PROBE_POLL` to sample a changing word. See the [switch list](../env_switches.tsv) for syntax. Polling changes timing.

## Scripted input and thread scheduling

`DM_KEYS=42:A*10/2` presses A ten times at two-second intervals starting at 42 seconds. Use `f` before the start value to count presented frames. See [live control](../../platform/android/TESTING.md#live-control) for interactive tests.

## Racy crashes: load, trace gates

Compare the thread dumps from good and bad runs at the same point. Use observation gates (`OBS` in the profile's `patches.py`) to record event order. Confirm offsets against the module build ID. Logging every call can hide a race.

## Threading cut regressions

Check the original instructions, build ID and the thread that reaches each cut. Test both the failing sequence and a valid sequence with the same inputs in a different order. See [reproducing a bug](06-dev-loop.md#reproduce-a-bug-in-isolation).

## Memory growth

Repeat the same scene with the same settings. Compare resident memory at the same point in each run. On the phone use `adb shell dumpsys meminfo dev.nxnative.android:game`. For guest address space, `DM_ALIAS_WINDOWS` logs usage by window.

## Save failures

Use a copy of the save. `runtime/tests/t_fs.c` tests transaction failures with `DM_TEST_FS_FAILAT`. Check that the last committed save still opens.

## Replaying one frame

Follow [capture and replay](../../platform/android/TESTING.md#frame-capture-and-replay-on-the-phone). Check the live image against the replay before using it to judge a change.

## On-device diagnostics (Android)

The test app reads `env.txt` under `/sdcard/Android/data/dev.nxnative.android/files/`. See [diagnostic switches](../../platform/android/TESTING.md#diagnostic-switches).

## Players' issues and logs

Use the shared log or zip. Read the summary, then inspect the indicated lines and search the [symptom index](symptoms.md). Review attachments for private data.

```sh
python3 tools/log_digest.py run.log
python3 tools/log_digest.py --filter run.log
```

## GPU time on the device

Compare the same scene and driver. Use warm replays to measure GPU time separately from CPU recording time.

<a id="offline-pipeline-link-check"></a>

## Shader checks

Use the [library check](../../platform/android/SHADERS.md#build) for SPIR-V validation. Test pipeline creation on the actual driver.

## Intermittent rendering glitches

Record the frame number, driver and scene. Compare a good frame with a bad one. Check for missing shaders, skipped work and invalid floating-point values with the [graphics diagnostics](04-graphics.md#7-diagnostic-switches-host).
