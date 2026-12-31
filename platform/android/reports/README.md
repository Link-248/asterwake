# Private reports from Asterwake

**Report a problem** sends one report to a private GitHub repository. Players need no GitHub account. The in-game menu uses the current run. A game’s page uses that game’s newest run. The crash notice uses the run that ended. An early failure can include the startup error or exit record even before the game writes a log. The Prepare card uses its current attempt, and an error before Prepare starts can be reported without a title ID. **Settings → Help** also offers the latest game session, the current job when available, delivery IDs, queue cancellation and the automatic crash setting. **Share log** still uses Android’s share sheet separately.

## What arrives

The player can enter reproduction steps, add up to two pictures, review the filtered text and tap **Send**. Ask for the scene, actions leading up to the problem, what was expected and how often it happens. A screenshot is particularly useful for graphics problems. The app scales and re-encodes selected pictures as JPEG. It drops original metadata. Players should check the visible pixels and their notes for personal information.

The app captures these details when available.

| Evidence | How to use it |
| --- | --- |
| Game | Title ID, version, program, main build prefix, generated profile, input type, DLC count, shader chain and ABI identify the run. The reporter build can differ from the build at launch. |
| Graphics | Prefer the driver actually loaded. A selected driver is labeled when Vulkan never got that far. Check resolution, texture detail, frame generation, active overrides, overlays and cheats before reproducing. |
| Texture detail | The launch line gives the initial choice and RAM Saver mode. With automatic detail, a game can start at Full and reduce textures later. Look for `first reduced texture` and its frame and mip level to confirm a reduction. Older reports can lack this line. |
| GPU resets | Check whether the driver recovered the context or abandoned it. Compare completed and submitted work. The thread and call that reported the reset can differ from those that submitted the failing work. |
| Performance | Compare frame rate, timings, dropped frames, p99, memory footprint and thermal state near the failure. A short session may end before the first sample. |
| Duration | Played time is cumulative for the title. `loggedSeconds` measures time from launch to the last log write, including pauses. `foreground this run` counts focused play through the last sample, normally every 15 seconds and when leaving the game. A crash can cut the last interval short. |
| Memory | The last four samples show elapsed time, process RSS and peak RSS, system RAM available and live tracked Vulkan allocations. Vulkan allocations can overlap RSS and exclude driver internals. Do not add the counters together. A `?` means unavailable. |
| RAM Saver | Compare `sample frame` with the last rendered frame to see how recent the reading is. Compare the estimated total with its budget, then check the working set, omitted texture bytes, free block space, spare allocations and scratch memory. The budget is a target. Check system `MemAvailable` separately. `PSI some10` estimates the percentage of time at least one task stalled for memory over the last ten seconds. `n/a` means unavailable. |
| Image cache | Compare the base limit and the amount kept for recent frames. `bound no` means the ordinary limit was already as strict. `total evicted` includes ordinary evictions and those attributed to RAM Saver. `saver evicted` counts only images the ordinary policy would have kept. If many of those images were made again soon afterward, check frame times around the next load. |
| Crash or exit | Match the run’s exit record, signal, address, program counter or Java exception class and the Android exit reason with the first errors, stack and last completed stage. The collapsible digest uses the same rules as the launcher. Its line numbers refer to the uploaded excerpt. |
| Prepare | Inspect the failing step, stage, counters, retry and interruption state, free space, input type, job build, error and current tool output. A failure before a job exists has only the available identification and error details. |

The digest identifies the source of each game report. An in-game snapshot records what was happening while the game was alive. A previous run, startup error, exit prompt or automatic crash report uses the evidence available for that run.

The launcher checks available memory before startup and every two seconds. It writes a line at each check through the first minute, then every ten seconds. A new low below 1 GiB also triggers a line the first time it enters a lower 128 MiB band. Each line carries the lowest observed device-wide `MemAvailable` (`minAvail`) and when it first occurred (`minAt`, milliseconds since launch). A sudden kill can leave a gap after the last sample. Android may supply its own earlier RSS sample for an exited process (`androidSampleRssMiB`). Neither source measures the exact instant of death.

For longer sessions, compare readings from the same part of the game. `anon` is the anonymous part of resident memory. Falling RSS with rising process `swap` can mean pages moved out of RAM. `avail` and `swapFree` describe the whole device.

`vkAlloc` tracks live Vulkan allocations made by the app. `vkAnon` is the portion the driver confirmed uses anonymous image pages. Zero means no such pages were confirmed. A driver can ignore the request. These pages can also appear in `anon` or `swap`, so avoid adding the counters together. A question mark means the reading was unavailable.

When Prepare stops advancing, compare the following details.

- Check the operation, error category, tool exit, signal and OS error first. The app extracts these from known patterns before filtering sensitive text. An error can survive as a code even if its entire line was removed.
- Compare `quietSeconds` with the last changes to the active step or GPU counts. During the GPU pass, check the preceding samples and whether the total is still being counted. A saved percentage alone can hide progress.
- `profileShaders` counts the shaders in the game profile. The translator can stop before it reports a total or translate only the shaders it cannot reuse.
- `unfinishedStarts` tracks interrupted step attempts. `gpuRetries` counts compiler retries during a pass, including restarts that saved new work. A high count alone does not indicate a stall.
- `gpuNoProgress` counts partial results that did not advance the saved work for that phase. `gpuDisconnects` counts unexpected compiler disconnects, even if work was saved. Only these two counts spend the retry allowance. Android exit details appear only when one compiler exit matches the disconnect window.
- `gpuStatus` records a negative native return code in the job checkpoint. This can survive a missing step log if the device still has room to save the checkpoint. A new compiler attempt clears it.
- `preflightMinMiB` is the minimum free space needed to start. A large job can need more. Check the work, pack and app locations separately. They can share a volume. An unavailable reading is marked `unknown`.

Automatic game crash reporting starts **off**. Opting in applies to future runs. A confirmed crash with a matching run log can send automatically without notes or pictures. A signal alone, a manual stop, a normal exit, a GPU loss or a low-memory kill does not trigger it. Turning it off removes waiting automatic reports. Canceling a queue cannot recall an upload already in progress.

Only the selected run log or known Prepare step logs and allowlisted checkpoint fields are collected. No save directory, game archive, key file, full job file or device-wide log is attached. Filtering covers player names, storage paths and volume IDs, email and IP addresses, credentials and key-like lines. Filtering is best effort. Treat reports and screenshots as private, untrusted user content. Keep access limited and never repost a report publicly without consent.

The app scans at most 32 MiB of a log. Oversized game logs retain the beginning and end of the scan, with space for the first error, crash context, driver and recent samples. Prepare reads the newest windows and drops earlier attempts at a tool header. `[log excerpt]` marks gaps. The final UTF-8 log fits 512 KiB before gzip and 192 KiB after it. Each JPEG fits 192 KiB. Version 1 JSON fits 800 KiB, with up to 1,200 characters of notes and 4,096 of digest.

## Set up a relay

1. Create a dedicated **private** repository with Issues enabled and an initial README on `main`. Pre-create the labels `bug`, `game`, `prepare` and `crash`. Use a fine-grained token scoped to that one repository with only Contents and Issues read/write plus the required metadata access.
2. Use Wrangler 4 with an account that can deploy Workers. The config creates one SQLite-backed Durable Object binding named `INBOX`. Choose a unique Worker name for your deployment. Keep the endpoint paused while configuring it.
3. Enter the token only at the secret prompt or in the Worker's secret editor. Never put it in the Android build, source tree, command arguments, ordinary variables or logs. Set `PAUSED` to `0` in the Worker settings and deploy the change. Keep `REPO` set to that private repository. `BRANCH` defaults to `main`. Keep the destination stable across retries. Use `--keep-vars` on subsequent deploys. To rotate the token, replace the secret and verify delivery before revoking the old token.
4. `GET /` returns `Asterwake reports`. This is a liveness check. It does not use GitHub or prove credentials are valid. A deliberate test submission creates a real private issue and commits attachments. Use synthetic data only with the repository owner’s approval.

Use a separate repository because GitHub’s write permission applies to its contents. The append-only interface is enforced by the relay. It checks repository visibility before writing, chooses each path itself and never supplies a previous file SHA. It exposes no file or issue retrieval, edit or delete operation. Internally it can compare an existing file on a duplicate and look for an issue after an interrupted request.

## Configure the app

Put the deployed HTTPS origin alone in `app/url.txt` (ignored by Git) and rebuild. The origin is public and extractable from the APK. Build input priority runs from `-PnxReportUrl` to `NX_REPORT_URL` to that file. Clean `nxLive` builds also check `$GRADLE_USER_HOME/asterwake-reports/url.txt` last. A missing or explicitly empty value disables the feature. Only 2.x.y versions, including `-preview`, enable it. Use `-PnxVersion=2.0.4` for a local test build.

The app saves at most eight filtered submissions in private, backup-excluded storage per endpoint. Android schedules uploads when online and the launcher resumes pending work on startup. Only an acknowledgement with the matching report ID counts as delivered. Pauses, throttling and transient failures keep the same bytes and ID for retry. Invalid requests and ID conflicts show a failed ID in Help.

`POST /` accepts the app's JSON only. Its response gives no issue number or repository contents. The inbox serializes writes, retries GitHub conflicts and stores a payload fingerprint, original UTC day and progress for each ID. Completed receipts retain only the ID and fingerprint. In-memory limits are eight attempts per IP and approximately 100 new writes per hour across the inbox. They reset on eviction. The endpoint is public. Monitor usage and set `PAUSED=1` if necessary. The app respects `Retry-After`.

## Triage and test

With a GitHub CLI account that has access, from the source root set `REPO` to the private owner/repository and `NUMBER` to an issue number.

```sh
gh issue list -R "$REPO" --label prepare
gh issue view -R "$REPO" "$NUMBER"
python3 platform/android/reports/reports.py -R "$REPO" "$NUMBER"
python3 platform/android/reports/reports.py -R "$REPO" --groups 100
```

Search issue titles for the player’s report ID. The helper checks the private repository and issue marker, then reads only the associated `reports/YYYY/MM/DD/<id>.log.gz` attachment. Screenshots have `-1.jpg` and `-2.jpg` suffixes. Closing an issue leaves its files in repository history.

**Matching logs** on new issues searches this private repository for the SHA-256 of the sanitized, decompressed log. The relay calculates it independently of the submission ID, compression, note and pictures. Game reports with a crash verdict get the `crash` label whether sent manually or automatically.

Use `--groups` to include older reports. It checks the newest open issues (100 by default) and requests each matching log once. Invalid attachments are listed as skipped. A GitHub request failure stops the scan. **Identical log** lists each submission and flags notes and pictures. **Matching crash frames** highlights distinct logs with the same app build, game ID, game version, main binary, signal and relative game frames. Treat these as leads. Similar frames can have different causes. Neither command edits issues or files.

Run the offline checks with Python 3 and JDK 17.

```sh
python3 tools/run_tests.py reports
```
