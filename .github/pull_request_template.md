<!-- Keep a PR to one change. AGENTS.md and CONTRIBUTING.md say where findings go; link to them instead of repeating them here. -->

## What and why

<!-- The symptom or the need, the cause, and the change. Link the issue (Fixes #...) and the reference entry or game note it adds. -->

## Checked

<!-- Delete what does not apply. Say what was not checked too. How to check a change: docs/agents/06-dev-loop.md, "Checking a change for Android". -->
- Unit tests: <!-- e.g. make -C runtime/tests GAME=<id> run; make -C runtime/vulkan/tests GAME=<id> run -->
- Python tests: <!-- e.g. python3 tools/run_tests.py (all of them, the launcher's too), or with parts of file names: python3 tools/run_tests.py nup romfs -->
- Phone runs on the test app: <!-- game, title ID and version; about 20 s of play past the level load; new [RED] lines, crashes, frame times -->
- GPU drivers: <!-- the system driver and a Turnip driver (DM_VK_DRIVER), with versions -->
- Phone, chip, RAM and Android version: <!-- e.g. Snapdragon 8 Elite Gen 5, 16 GB, Android 16 -->
- Measurements before and after, where the change is about speed, memory, power or heat

## Docs

- [ ] I updated the relevant game note or shared reference and linked any new symptom from the index.
- [ ] If a tool produces different output, I raised the matching version in `versions.h` ([Versions](../platform/android/SHADERS.md#versions)).
- [ ] No game files, keys or data extracted from a game in the change or the attachments
- [ ] This branch starts from the current `main` and contains no binaries or edits under `third_party/` ([Contributing](../CONTRIBUTING.md)).
