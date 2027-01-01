# 06 — Checking a change

## Checking a change for Android

1. **Unit tests**: `make -C runtime/tests GAME=<id> run` for the host; `make -C runtime/vulkan/tests GAME=<id> run` when the change reaches graphics or shader translation.
2. **Python tests** include JVM checks of the launcher. See [Tests](../development.md#tests) for the commands. For the launcher, put a Java class with a `main` and assertions in `app/tests/java/<module>/*Test.java`, in the product package. Share Android stand-ins under `app/tests/java/android`. Run `python3 tools/run_tests.py test_launcher` with JDK 17 and Android SDK 36. It compiles main and ondevice unchanged once and runs each subject in a fresh JVM.
3. **A phone run** ([platform/android/TESTING.md](../../platform/android/TESTING.md)): install and run the test app `dev.nxnative.android`, never the play app `dev.nxnative.android.play` or the release. Never delete or overwrite a save folder: test runs use a copied save ([Saves](../../platform/android/TESTING.md#saves)). About 20 s of roaming play after the level loads is enough ([Fast test runs](../../platform/android/TESTING.md#fast-test-runs)); read the log for new `[RED]` lines, crashes and frame times. Every round includes one run on the system driver and one on a Turnip driver through `DM_VK_DRIVER` ([Custom GPU drivers](../../platform/android/README.md#custom-gpu-drivers)). Force-stop the test app afterwards (`adb shell am force-stop dev.nxnative.android`).
   **Android 12 (API 31/32)**: an APK built with `-PnxMinSdk=31` is the experimental Android 12 build, so a change to the launcher's Java uses no call that exists only from API 33 (`InputStream.readAllBytes` / `readNBytes`: `Streams`; typed `getParcelableExtra`; `RECEIVER_NOT_EXPORTED`; `LocaleManager`; `POST_NOTIFICATIONS`; guard each other one with `Build.VERSION.SDK_INT`). `test_android_api31.py` scans for the usual ones; the full check is `gradle -PnxGames=040074A01BF12000 -PnxMinSdk=31 -PnxPackEngine=fake lintDebug` in `app` with 0 `NewApi` in `build/reports/lint-results-debug.xml`. Native code and the packer stage target API 31.
4. **The pull request** names the tests that ran, the games and versions played on the phone, the phone and both drivers, measurements before and after where the change is about speed, memory, power or heat, and what was not checked.

## Reproduce a bug in isolation

If a failure takes a long session, save the first bad event and the last good one before restarting. Turn that transition into a small host test while the original run is still available.

1. **Specify the rule.** Trace the first wrong value back to the code that produces it. Write down the input, the operation that makes it available, the first consumer and the expected value. Include IDs and ordering. One completion fence can cover several submissions.
2. **Shrink the sequence.** Call the real decision or validation code. Stub only external effects such as the clock, queue, GPU writes or an asynchronous callback. Drive callbacks explicitly. Keep the previous operation when testing reuse or a barrier. Remove one event at a time while the test still fails for the same reason.
3. **Prove the test can tell good from bad.** Run the healthy case, the failing case and a nearby valid edge case. For a negative control, remove one required ordering step in a throwaway copy and check that the test catches it. Check the actual value at the consumer and the first failing record. A final error count alone can match unrelated causes.
4. **Test a competing explanation.** For example, omitting setup writes and clearing their results after setup can leave identical dispatch dimensions. If both match, log progress on either side of the disputed operation. Treat data read after GPU recovery as a snapshot. It cannot establish which commands ran.
5. **Fix the earliest broken rule.** Keep the smallest regression test. Verify the same case fails on the original code and passes with the change. Keep the healthy path covered. Repeat the [Android checks](#checking-a-change-for-android) and the original scenario with matched settings. Report the host defect and the device symptom separately until evidence connects them.

For a pure decision, include the product header directly in a `runtime/tests/t_*.c` test or extend [draw_rules.c](../../prepare/tests/vka_replay/draw_rules.c).
For renderer state, extend a [replay](../../prepare/tests/vka_replay/) and use `run_replay` with whole source files. Include a whole C unit in the fixture when private state matters.
Use a temporary working directory for disk records and a fresh process for each start, as in [the parts test](../../runtime/tests/test_vka_parts_queue.py). Never extract functions or match source text.

### Example of a batch ordering test

A shader can write an indirect draw count. A later draw reads the count after a game barrier. Start with 0, have the writer produce 3, then record what the copy reads. Batching across that barrier can capture 0 before the writer runs. Check that the copy sees 3 for both task and mesh writers. A read-only pair should still batch. Also check that a skipped writer does not affect the next draw.

From the checkout root, run the [host fixtures](../../prepare/tests/test_vka_render_gates.py) for that decision. They use Python 3 and a C compiler, with no game or device.

```sh
python3 -B -m unittest -v prepare.tests.test_vka_render_gates.RenderGates.test_mesh_producer_before_indirect_copy
```

## When something is wrong

Search the [symptom index](symptoms.md), then use the [debugging recipes](05-debugging.md). Compare the system driver and Turnip on the same game build, settings and save.

## Continuous integration

See the [test workflow](../../.github/workflows/tests.yml) and the [check](../../.github/workflows/check.yml), which runs `./check quick`. Device checks are separate.

## 7. Before you open a pull request

- Check local links and references to changed commands. Keep the symptom index limited to current code.
- For profile changes, check the affected builds and run the game. Rebuild the shader library if the profile's shader inputs changed.
- For tools, follow the [version rule](../../platform/android/SHADERS.md#versions). Compare output on the same inputs.
- For Android, run the [checks above](#checking-a-change-for-android). For the Linux host, [build and run](../../platform/linux/README.md#build) on ARM64 Linux.
- Report what ran, the results and any gaps. See [Contributing](../../CONTRIBUTING.md).
