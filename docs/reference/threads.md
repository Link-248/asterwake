# Threads

Guest threads, their synchronization and how the host schedules them. Each entry: symptom, cause, fix, the games it was found on. The [symptom index](../agents/symptoms.md) lists every symptom.

## Android callbacks

### Home waits for a window the renderer never used

- **Symptom:** Leaving the game before the first picture can stall Home. Closing the graphics test can hand a destroyed surface back to the renderer.
- **Cause:** Surface destruction waited whenever a present thread existed, even with the only window still pending. It could also miss a window taken before the thread's creator returned. A fence diagnostic held the ticket mutex, and the two-second wait started after that mutex and used wall time. The graphics test took a second copy of the surface on its worker.
- **Fix:** The main thread alone publishes surfaces. The present thread marks a window held as soon as it takes it and acknowledges release after destroying its swapchain. Drop an untaken reference immediately. Count from callback entry against one monotonic two-second deadline for a held window. Sample fences and write diagnostics outside the ticket mutex. A driver still wedged after the deadline is an open failure.
- **Check:** `test_android_window_wait.py` covers both sides of the handoff, elapsed lock time, extra wakes and a contended fence diagnostic. `test_android_selftest_window.py` closes the graphics test before its worker starts.

### Starting a game waits for a provider or an old save

- **Symptom:** The screen stops responding at Play, including on a start after a previous save or a game opened from a document picker.
- **Cause:** The main thread opened the pack, checked the compiler lease, opened a provider descriptor, recovered the save and could copy and verify every file of an older save. The same call opened the log and installed the native environment. Even the nonblocking lease attempt had to visit storage and query other processes.
- **Fix:** `GameStart` keeps the checked pack across driver and shader checks. The file worker acquires the cache, then opens the selected image and save only after those checks. It prepares the environment and log. The resumed screen alone calls `Native.start` to hand over the current window and launch the host thread. If the screen went away, cleanup on the same worker releases the unused descriptors. The periodic CPU placement scan also runs there.
- **Check:** `GameStartupTest` holds the document provider across Home, a destroyed screen and a save-lock error. It checks the resume decision on both sides of the shader callback.

### Back or a helper result during game library loading

- **Symptom:** A game or the graphics test can stop answering while its first screen opens. Returning to a stopped game can also stall the screen.
- **Cause:** Activity creation wrote the exit record, read the game profile and loaded two shared libraries on the main thread. Restoring a stopped game read its previous log and asked Android for the exit history there too. None has a deadline.
- **Fix:** `GameWork` serializes these operations. Only a live screen registers a surface after the host loads. A running host attaches immediately. A helper result that arrives first is saved and consumed once. The worker writing a deliberate stop orders the write after any run record already in progress.
- **Check:** `GameWorkTest` and `GameStartupTest` hold up the worker while the screen closes, check an error return and deliver a helper result before and after loading.

### Pause waits for phone or controller sensors to disconnect

- **Symptom:** the game screen stalls when a controller leaves, the display goes dark or a game quickly pauses and resumes.
- **Cause:** phone motion joined the sensor thread from the activity. Its 200 ms poll timeout put no limit on sensor service calls during registration and shutdown. A gamepad sent its samples on a handler thread but discovered and registered its sensors on the main thread.
- **Fix:** `input_android.c` gives the phone looper a single owner for the process. Stop cancels polling and clears shake input. A new start waits on that thread for the previous event queue to close. `PadMotion` posts discovery, listener changes and release to its own sensor looper, including requests made before the looper is ready.
- **Check:** `t_android_joypair` delays shutdown and fails if two queues overlap. `test_android_padsensors.py` holds controller teardown while the activity requests motion again and checks the registration order and thread.

### Home, Pause or an audio change waits for the game or driver

- **Symptom:** the game screen stops answering during a call, a headset change, Home or a quick return.
- **Cause:** suspension had a two-second UI wait per event. The deadline excluded acquisition of the lifecycle mutex. Resume kept it through a thread scan, guest and graphics calls and audio restart. Focus and route callbacks could wait for audio streams to close and open on the main thread. These waits had no common bound.
- **Fix:** `runtime/shell/launcher.c` sends lifecycle, interruption and route changes in order to the lifecycle thread. Its queue lock covers bookkeeping only. Releasing buttons stays ahead of the next press and a new screen reads the requested Pause immediately. A final save or game exit on a worker still waits for its change. During an exit section the lifecycle thread remains free to silence background audio.
- **Check:** `t_android_joypair` models slow audio and graphics, a quick return, Pause and Continue, and an exit section with and without the screen. The UI can deliver the next event while the drivers are busy. Focus still passes through Background before Resume.

### Stop holds the game window open during a pipeline cache save

- **Symptom:** leaving a game keeps the last window unresponsive, especially with a large cache.
- **Cause:** the final main-handler callback joined the background step for up to three seconds. Recording a deliberate stop also took the unfinished-shader lock and wrote to storage on the caller's thread. These waits added to the window and lifecycle waits.
- **Fix:** `ExitWatch.stopped` records the exit once on its own thread. After the cover leaves and the record is complete, `RunGuard.saveBeforeEnd` runs the graphics drain and save on a worker. Completion or the existing three-second cache deadline ends the process once. The deadline only covers the optional pipeline snapshot. The game's exit request remains separate.
- **Check:** `RunGuardTest` holds the record open, blocks the save and delivers completion and the deadline in both orders. The caller can continue while the save runs.

## Thread creation and cores

### Publishing a new thread's scheduler fields

- **Symptom:** TSan reports `thread_main` writing `host_work` while `thr_runnable` reads it during a same-core yield (`t_notify_sched`, issue #411).
- **Cause:** `CreateThread` had already linked the object into `g_all`, but its pthread initialized `host_work` and QoS without the scheduler lock `G`. `StartThread` could make the object runnable before those writes completed.
- **Fix:** initialize those shared fields and read the starting priority under `G`. `CreateThread` publishes the pthread handle and registry link together after `pthread_create` returns, rather than letting that call write a published field. The initial main thread obtains its QoS before publication; the priority getter/setter and deferred QoS updates also hold `G`. Readers keep the same lock, with no added startup wait, timeout or game rule.
- **Check:** the real start/exit and native-wait paths in `t_notify_sched`, both preemption modes, run under TSan with the `thr_runnable` suppression removed. The unsuppressed original reported the startup race. Changing priority before start and consuming the deferred update at a real gate also exposed the unlocked priority setter; the extended test covers that path with `DM_QOS_MAP=1`.
- **Found on:** host unit tests; no particular game's hang was attributed to this race.

### The cores a game may use

- **Symptom:** Red Dead Redemption's Switch 2 program stays on a black screen.
- **Cause:** `GetInfo(CoreMask)` answered cores 0 to 2 to every game. The game's `main.npdm` names the cores it may use, 0 to 5 there. Its `SaveDataManager` thread takes the next of six cores until one is in (the cores wanted for a thread & the answer); that was 0, so it turned forever without a system call.
- **Fix:** for every game (`DM_GAME_CORES=0`: as before): the answer is the mask in the played version's own `main.npdm` (`hle_svc.c` `core_mask`; the launcher reads it at each start, `DumpLayout.coreMask`). A file that is missing, damaged or does not say keeps cores 0 to 2. One log line gives both: `the game asked which cores it may use: its file says 0x3f, answered 0x7`.
- **Open:** Ocarina of Time's file says cores 0 to 5 as well. Told so, a game may place its threads otherwise; the speed on a phone is not measured.
- **Found on:** Red Dead Redemption (040000B0196AA000), also by BananaNative (dff7c0c5af22) and 3decker-NX (d3e1f6348, a profile key there).
- **Check:** `t_svc_memory` (the answers), `test_nup.py` `test_jvm` (whole, cut and damaged files). Thor, Dev 804, 2026-12-24: black screen with the old answer, the language and policy pages at 60 fps with `DM_GAME_CORES=1` (one start each).

### What the kernel answers about threads

- **Symptom:** a game that chooses from what it is allowed, or that relies on a refusal, waits forever or takes another path than on a console. No game is known yet: found by comparing the answers.
- **Cause:** the host said that no thread priority is allowed (`GetInfo` 1), that no thread ever ran (`GetInfo` 25), put every main thread at priority 44 on core 0, and accepted every core, priority and mask. `WaitSynchronization` reported a cancel although an object was signalled.
- **Fix:** priorities, main thread and process core come from the game's `main.npdm` (`Pack.npdmEnv`: `DM_NPDM_PRIO`, `DM_NPDM_MAIN`), and the calls refuse what Horizon refuses, with its results: `CreateThread`, `StartThread`, `SetThreadPriority`, `SetThreadCoreMask`, `SetThreadActivity`, `GetThreadContext3`, `WaitSynchronization`. Cores and priorities are refused only when the file is known. The host's own threads are exempt. A refusal is logged: `refused as Horizon does`.
- **Open:** thread, event and handle limits are not enforced (their size on a Switch 2 is not known).
- **Source:** Atmosphère libmesosphere `svc/kern_svc_thread.cpp`, `kern_svc_info.cpp`, `kern_svc_activity.cpp`, `kern_svc_synchronization.cpp`, `kern_k_capabilities.cpp`; switchbrew.org/wiki/NPDM. Switch 1; a Switch 2 is assumed to answer the same.
- **Check:** `t_thread_answers`, `t_svc_memory`, `test_nup.py` `test_jvm`. Not run on a device.

### A closed handle names a new object

- **Symptom:** signalling a closed event wakes a waiter on an unrelated event, or a second close takes away the new owner's handle.
- **Cause:** the number was the first free table slot plus a constant. A thread or event could reuse it while a caller still held a copy. Even a close of an unused slot reported success.
- **Fix:** `handle_table.h` gives the slot a new generation on each use. Lookups, waits and closes check the complete number under the scheduler lock. The upper two bits stay free for mutex tags and pseudo handles. A stale handle returns `InvalidHandle` (0xe401), except from a close, which still answers success and logs a `[RED]` line: the SDK ends the game on a failed close. A wait already registered retains the original object. The host retires a slot at the end of its 15-bit generation range.
- **Check:** `t_thread_answers` signals, waits, copies and closes through stale handles and exhausts one slot's generations. `t_sync_wait` and `t_sync_stress` replace a handle during a wait.

### Thread time uses a different rate from the system counter

- **Symptom:** a Switch 2 thread reports about 61 percent of its actual CPU time through `GetInfo(ThreadTickCount)`.
- **Cause:** one second of CPU time always became 19,200,000 ticks. The Switch 2 SDK interprets those ticks at 31,250,000 Hz.
- **Fix:** use the system counter's SDK selection when converting microseconds, both at a move between cores and when reading a thread's time.
- **Check:** `t_thread_answers.c` supplies exactly one CPU second for each SDK and checks both the current core and all cores. It also compares totals across real moves.

### Starting a higher-priority thread on the caller's core

- **Symptom:** a parent returns from `StartThread` before a newly runnable higher-priority child pinned to its core finishes its work (deterministic regression, not attributed to a game failure).
- **Cause:** `StartThread` signalled the child's pthread but did not request the priority handoff already used when waking a waiter. Atmosphère's [`KThread::Run`](https://github.com/Atmosphere-NX/Atmosphere/blob/master/libraries/libmesosphere/source/kern_k_thread.cpp) makes the child runnable; scheduler priority rules then apply. It does not promise that an equal-priority or other-core child has entered its function before the call returns.
- **Fix:** `note_runnable` records the same handoff for starts and wakes (`hle_thread.c`). No unconditional child-entry handshake or timeout.
- **Check:** `make -C runtime/tests GAME=010038B015560000 preempt` delays the child's host dispatch by 1 ms and 20 ms. With `DM_PREEMPT=0`, both delayed starts failed before the fix. Afterward both `DM_PREEMPT=0` and `1` pass; the broader mode already supplied the handoff before this correction. Equal-priority, other-core, migratable, host-helper, suspended and host-GPU-work children do not hold up the caller.
- **Found on:** the threading audit of [FINAL FANTASY TACTICS](../../titles/010038B015560000/README.md#threads); its affected workers are lower priority and initially migratable, so this correction does not remove its local wake cut.

### Core mask changes move the ideal core into the new mask

- **Symptom:** per-core job queues never drained.
- **Cause:** a `SetThreadCoreMask` that pins a thread to other cores (ideal core −3 = keep) left the ideal core outside the new mask, so `GetCurrentProcessorNumber` reported a core the thread cannot run on.
- **Fix:** the host moves the ideal core into the new mask, as Horizon does, so `GetCurrentProcessorNumber` reports a core the thread can run on.

### Ideal core −2 resolves to the process default core

- **Symptom:** crash indexing a per-core table with a huge offset (index −2).
- **Cause:** threads created with ideal core −2 (*use process default*) were recorded as core −2, and `GetCurrentProcessorNumber` returned −2.
- **Fix:** −2 resolves to the process default core (0), and a negative core is never returned (`hle_thread.c`).
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md), in its font engine (`main+0x107dbc0`).

### Thread handle queries hold the scheduler lock

- **Symptom:** ASan reports a heap-use-after-free in `svc_thread_impl` reading `t->id`; TSan reports a race between `GetThreadId` and `CloseHandle`, or between `SetThreadCoreMask` and the target's `GetCurrentProcessorNumber`.
- **Cause:** `GetThreadId` (0x25), `GetThreadCoreMask` (0x0E) and `SetThreadCoreMask` (0x0F) looked up the handle table without `G`, the only thread SVCs that did. `CloseHandle` frees an exited thread under `G` at once when no wait holds it, so a query racing the close read a freed object. `SetThreadCoreMask` also wrote the ideal core in steps that `GetCurrentProcessorNumber` read without a lock.
- **Fix:** the three handle SVCs hold `G` across lookup and read, as the priority SVCs do; on Horizon a query racing a close returns either the value or invalid handle. `SetThreadCoreMask` computes the final core and mask first and stores each once with a relaxed atomic. `GetCurrentProcessorNumber` and `dm_yield_to_core_peers` load them the same way without `G`: games call it often (Pokémon Scarlet about 7,400 times a second), and only the thread's own pair is read.
- **Check:** `t_sync_wait` query-close (a query thread against `CloseHandle` of an exited thread, 200 rounds) and core-mask (`SetThreadCoreMask` against the target's own `GetCurrentProcessorNumber`). Before, ASan found the use-after-free in about one run in three and TSan the race in each; after, ASan and TSan are clean.
- **Found on:** a code audit, with host unit tests; no game failure is known.

### Free thread count (`svcGetInfo` type 24)

- **Symptom:** the main thread waits forever on an event right after `nnMain` starts, with only three or four threads created; `DM_THR=1` shows no `CreateThread` for the thread it waits on.
- **Cause:** Unity's thread start (`main+0x3e1a50`) creates a thread only when `nn::os::GetFreeThreadCount()` is at least 1. That is `svcGetInfo` type 24 (FreeThreadCount, Horizon 11 and later), which the host answered 0 like every type it did not know, so the thread was never asked for. The kernel answers the thread resource limit less the threads alive (Atmosphère `kern_svc_info.cpp`); `pm` gives an application 96 threads (`pm_spec.cpp`, 256 with a boost).
- **Fix:** the host answers 96 less the game's threads that have not exited (`thr_limit_used`; guest threads the host spawns for itself are left out).
- **Found on:** [Monster Train 2](../../titles/010051701FB46000/README.md) (Unity 2022.3.54f1 on SDK 18.3.5: `main+0x3e7288` starts a thread and waits for it to signal `main+0x539cf80`). With the fix the game creates 40 threads and reaches its title.
- **Note:** of the 20 games extracted on this machine, only this `main` imports the function.

### Pausing threads and reading their context for garbage collectors

- **Symptom:** in garbage-collected titles (Unity / IL2CPP), live objects freed, with their finalizers releasing native resources.
- **Cause:** the Boehm collector pauses each thread, reads its registers for roots and scans its stack. `SetThreadActivity` (0x32) and `GetThreadContext3` (0x33) were placeholders that only reported success: threads kept running and the context was empty, so roots held only in registers were missed.
- **Fix:** both really pause and report registers (`hle_thread.c`). A thread inside an SVC counts as paused at once, with the gate frame as its context (`thr_svc_enter` / `thr_svc_leave` around every gate SVC; it waits at the SVC exit while paused). A thread in guest code gets SIGUSR2, and the handler saves the ucontext and waits there. A thread in host code is retried every 100 µs. The context is Horizon's 0x320-byte `ThreadContext`.
- **Found on:** Unity / IL2CPP titles in general.

### A thread enters a wait during a register dump

- **Symptom:** a full thread dump stops in `svc_thread_dump` with a second fault at address `0x98`, or a live diagnostic dump crashes the game.
- **Cause:** a thread entered a blocking SVC after the dump saw no gate frame. The stack scan found the new frame but the register print still read x19 through the old null pointer. A frame could also disappear before the print.
- **Fix:** `svc_frames` in `hle_thread.c` copies the stack pointer and registers from the same frame through the kernel and checks that the wait still owns that frame. The print uses only the copy.
- **Check:** `t_svc_dump` enters a wait between reads, checks a stable frame and supplies an unreadable frame.
### A pause inside ExitThread

- **Symptom:** a collector reading registers after a worker exits can get stale registers or fault in `ctx_fill`.
- **Cause:** `SetThreadActivity` can acknowledge a pause in the gate for `ExitThread`. That call never returns through `thr_svc_leave`. The thread handle stayed open with its paused flag set and its frame pointing into a retired pthread stack.
- **Fix:** `thread_exit` clears the paused flag and frame under the scheduler lock before signalling waiters. `GetThreadContext3` then returns InvalidState for the ended thread.
- **Check:** `t_thread_activity` reads a known register during the pause, joins the worker and tries again through the same open handle.

### SVCs leave the stack below sp untouched

- **Symptom:** in a garbage-collected title whose collector stops threads cooperatively, live objects freed while their thread sleeps, and their memory reused: a crash in the collected runtime's code on a pointer made of another object's bytes (Streets of Rage 4: `CRASH sig=11` at `main+0x46a4`, BRUTE's `SyncBlock::GetSyncBlock`, on `0x5b005b00000002`, a string's length 2 and "[["), in about two boots of three, during the first seconds of loading.
- **Cause:** Horizon's kernel never writes a thread's stack during an SVC. The host's SVC gate opened its 800-byte register frame below the guest's sp and ran the SVC's host code there. BRUTE's Boehm-style collector parks a thread entering a blocking call (`main+0x2ff4c80`: setjmp, then the sp, published) and scans that stack from the recorded sp up. In `Thread.Sleep` the SDK path to `svc 0xB` is all tail calls, so the parking function's frame, which holds the caller's x20 (a loop's only reference to an array), is popped but not overwritten. The scan finds the array there on the Switch; the gate's frame overwrote that word (with the saved `fpcr`), the collector freed the array, and another thread's `string[]` took its memory.
- **Fix:** the gate runs on a stack of the thread's own (`entry.S` `dm_gate`, `thread.c` `guest_gate_stack`): each thread's KGATE slot points to a static stub that loads its gate-stack top, and the register frame and the host's SVC code go there. A guest thread's gate stack is the idle rest of its own pthread stack, so it outlives the thread's exit from inside `ExitThread`; the guest main thread, whose guest code runs on its pthread's stack, gets a mapped one. Below the guest's sp only the rewriter's gate block writes, its 16-byte push of x29 / x30. The frame records the block's sp at `regs[99]`, where the thread dump, `GetThreadContext3`'s sp and `guest_caller` read the guest's stack and return address. No rewriter or game change.
- **Found on:** [Streets of Rage 4](../../titles/0100EC9010258000/README.md) (MonoGame through Sickhead's BRUTE, SDK 9.3.1): after the change, six boots in six reached the frame loop (before, two in three crashed).

### Same-core wake handoffs

- **Symptom:** crashes around movie changes in the game's own player threads, about one run in two: `SignalEvent` → `MultiWaitImpl::NotifyAndWakeupThread` on a null MultiWait at address 0x20; `WaitAny` walking freed holders; a worker reading a freed object at `main+0x225338`. The other way round, a handoff that waits too widely: a black screen at boot that never loads a texture (`packaged textures: first uploads 0`), or a load that never ends behind an animated loading screen, with the thread dump's `same-core handoffs N, total T ms` larger than the run itself.
- **Cause:** Horizon schedules the highest-priority runnable thread on a core ([Mesosphere's scheduler](https://github.com/Atmosphere-NX/Atmosphere/blob/master/libraries/libmesosphere/source/kern_k_scheduler.cpp)). A lower-priority thread that wakes a higher-priority thread pinned to its core cannot continue until that work blocks. The host's pthreads run in parallel. The earlier approximation also confused host dispatch state with guest readiness: `wake()` cleared the guest wait before the pthread resumed, but `thread_info` could still report that pthread waiting. The caller then continued too soon. Its 5 ms timeout opened the same hole under a longer host delay; the recorded `yield_pending` flag was unused unless the profile enabled checks after every thread SVC. The first unbounded handoff then waited for every runnable higher-priority thread pinned to the caller's core, not only the ones its wake made runnable. The host runs a lower-priority thread beside such threads at all other times, and a core's busy loaders, job workers and pollers are seldom all blocked at the same moment, so a wake could hold its caller for minutes.
- **Fix:** every game's thread SVC honours `yield_pending`. Before returning, it waits for the threads its wakes made runnable that are higher priority and pinned to the caller's core, and for those such a thread makes runnable in turn while the handoff lasts (Dread's dispatcher wakes the worker), until each blocks, sleeps, yields to any thread (`SleepThread(-2)`, which takes it off its core so that lower-priority threads run there), exits, is suspended, or enters explicit host GPU work (`svc_thread` / `dm_yield_to_core_peers` in `hle_thread.c`). A wake records the thread in the waker's current handoff and in those the waker belongs to (`note_runnable`, at most four); blocking ends that (`hand_leave`), and a handoff ends when its caller's thread SVC returns (`hand_epoch`). Guest runnable state is authoritative, including the wake-to-pthread-resume interval; a host dispatch snapshot cannot release the handoff, and there is no timeout that lets unfinished work through. A higher-priority peer the wake did not make runnable does not hold the caller, as at every other point on the host. Host-created helpers and threads that can run on another core are excluded.
- **Check:** `make -C runtime/tests GAME=010093801237C000 preempt` delays a woken pthread's dispatch by 1 ms and 20 ms through real event, mutex and condition-variable SVCs. The worker's payload and exit must precede the signaller's return. The original implementation failed both delays; changing readiness alone fixed 1 ms but still failed 20 ms. Equal-priority, other-core, migratable, host-helper, suspended and host-GPU-work peers do not block the caller. Its handoff-scope cases add a busy higher-priority peer that nobody woke: the woken worker must still finish first and the signaller must return (the whole-core wait never returns), a worker woken by the woken dispatcher must finish before the signaller returns (fails without the recorded chain), and a woken thread that yields to any thread releases the signaller (never returns without that rule). The native-mutex case wakes a higher-priority pinned peer while holding the mutex it needs; the signal must return at that native block, and the peer finishes after unlock (hangs without the wait annotation).
- **Found on:** [Metroid Dread](../../titles/010093801237C000/README.md), whose per-build movie request-ring gates and `core_preempt on` setting are now removed; the whole-core wait on [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md) ([issue #247](https://github.com/seedds/nxnative/issues/247)) and Donkey Kong Country: Tropical Freeze ([issue #259](https://github.com/seedds/nxnative/issues/259), section 6; no profile here).
- **Native helper joins:** `dm_host_thread_join` also releases the guest core
  during a native helper's lifetime, preserving an enclosing host-work scope.
  [Xenoblade Chronicles 3](../../titles/010074F013262000/README.md) exposed an
  audio-unit setup join in `AKEventManager` during a later stall. That sample
  establishes the missing scheduler annotation.
  The preemption regression
  gates a native helper, verifies that a same-core signaller returns while the
  peer joins it, then checks completion, the join result and nested host work.
- **Scope:** these are cooperative thread-SVC handoffs, not a complete asynchronous guest scheduler. The optional `core_preempt` profile key (`DM_PREEMPT=0` / `1` overrides it) additionally checks already-runnable peers after every thread SVC; it defaults off. Historically that broader policy moved [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md)'s first frame from 0.6 s to 2.9 s by waiting for busy decompression threads. Wake-triggered handoffs apply with either setting.

### Loading threads compete with the threads that make the frame

- **Symptom:** single frames of 50 ms and more while a game streams files, with normal GPU time, no new pipelines and full clocks. In Ocarina of Time's Castle Town the replay and the encoder then wait about 5 and 7 ms a frame for a core (0.6 and 1.7 ms otherwise) and need more processor time for the same work.
- **Cause (from logs, not proven by a scheduler trace):** a console never runs a thread while one of higher priority is ready on its core. `DM_QOS_MAP` gives priorities 45 to 59 Android's normal nice value (0), against -4 for the workers and -8 for the renderer, so five or more loading threads still take a good part of the few fast cores. In that game's market the threads of priority 45 and more had used about 35 s of processor time, the others 12 s.
- **Switch (not the default, not yet run on a phone):** `DM_QOS_EDGES=44,44` gives every thread behind the main thread's priority nice 10. It can be set while the game runs, so one start compares both. The thread that presents and those that feed the sound keep at least nice 0 whatever their priority (`dm_host_helper_qos`; 45 and 59 in the games looked at). Nice values count between the threads of one process only: in a trace of a Snapdragon 8 Gen 2, a waking game thread pushed a nice 10 thread of its own process off at once in 83 % of 69 cases, and waited over 1 ms in 1 %; behind the shader preparation, also nice 10 but a process of its own, it waited over 1 ms in 27 % of 2,204.
- **Lock owners:** a thread that waits for a lock (`ArbitrateLock`) lends its class to the owner, as the console's kernel does. On Android this did nothing before; now an owner at nice 10 gets the waiter's nice value until the lock is handed over (`plat_android.c`); one at nice 0 is left alone, as before.
- **Check:** `make -C runtime/tests GAME=<id> qos-edges`.

### Workers on different cores start milliseconds apart

- **Symptom:** a game's equal-priority workers, one pinned to each Switch core, start a phase up to about 3.5 ms apart and in changing order on a phone. A game that relies on them starting together, with nothing that makes one wait for the other, reads data that is not there yet (Mario Kart World's distance haze flashes for single frames; in its bad frames the late worker is ready to run and waits about 1 ms for a core).
- **Cause (measured in the test):** the host only records core masks. The same wake pattern with bare futexes and none of the host's code waits as long, so most of the delay is the phone's scheduler: it queues woken threads behind each other on a few cores for a scheduling slice, even with cores free. On a console each of these threads has its core to itself among threads of its priority.
- **Not covered by** the [same-core handoff](#same-core-wake-handoffs) or `DM_PREEMPT`: both concern higher-priority threads on the caller's own core.
- **On a Snapdragon 8 Gen 2 (Thor, scheduler trace):** the late worker waits behind the other workers and the renderer's two busy threads on the four middle cores, while the fastest core is idle for about two thirds of the wait. The game gives all these workers priority 44, and its lower-priority threads run in 3 % of the wait, so passing game priorities to the scheduler would not help here.
- **Fix (on by default, measured in Mario Kart World only; `DM_VK_LEAD_NICE=0` is the state before):** `DM_VK_LEAD_NICE=-14` puts the game's threads of Switch core 0 (at the main thread's priority or better) ahead of the workers of the other cores. The order between them is what counts: Mario Kart World's distance haze, which also covers the sky and the mountains and whose constants worker 0 writes and worker 1 reads, was empty in 17 to 18 % of the frames, in 0.2 % with worker 0 alone at -14, still in 11.9 % with all six workers at -9 and in 8.2 % with a grade from -9 to -4. `DM_VK_AFF_REPLAY=-1` keeps the replay thread on the fastest cores, which leaves the middle ones to the game: 5 to 6 % together with `DM_VK_ENC_SPIN=50`, 43 to 44 instead of 42 fps; with all three 0.6 %. That gain in speed did not hold in Dev 765, so only `DM_VK_LEAD_NICE` is on by default. Thor, one start, start line, 20 s for each setting, fps and frames with empty haze: nothing on 43.3 and 10.5 %; `DM_VK_LEAD_NICE=-14` alone 44.4 and 1.1 %; `DM_VK_AFF_REPLAY=-1` alone 34.7 and 4.6 %; both 34.9 and 0.1 %. `DM_VK_ENC_SPIN=50` gave nothing in any of them. The rest is a race in the game itself: worker 1 checks a ready flag and draws with zeros when worker 0 has not set it, so no wait in the renderer can bring the constants back. With `DM_VK_AFF_REPLAY=-1` Android parks the fastest core at times and then refuses it (`errno 22`), so the thread tries again. A core 0 thread that used more than half a core in the last second keeps its own priority (`lead_nice`, `vka_worker.c`): one that waits by spinning would hold up the workers it waits for (bare threads on a Pixel 9 Pro: rounds of 9.5 instead of 4.7 ms). A spin of a few ms a frame passes this guard. `runtime/tests/test_vka_completion.py` checks the rules.
- **Lock owners (not measured on a phone):** with `DM_VK_LEAD_NICE` on, some of Mario Kart World's frames were still empty (0.8 to 1.1 %). In the scheduler traces of 2026-12-22 (before `DM_VK_LEAD_NICE`), 112 of 121 late frames would not have been late had worker 0 never waited for a core. In 4 of the other 9 worker 0 sleeps until worker 1 wakes it, most likely on a lock (`ArbitrateLock`) worker 1 holds, while worker 1 itself is ready without a core, so putting worker 0 first can't help there. A lead thread therefore lends its place to the owner of a lock it waits for, one step behind its own, until it has the lock (`dm_lead_locks`; `DM_VK_LEAD_LOCK=0` turns it off while the game runs). Horizon lends the waiter's priority the same way. Not covered: a lock taken again after a condition variable.
- **Tried, slower:** `DM_VK_AFF_LANES=<digits>` (live, off by default) gives each Switch core one phone core. In Mario Kart World it took the frame rate from 42.5 to 35.8, and to 28.0 with the other threads kept off those cores. It stays a diagnostic.
- **Check:** `make -C runtime/tests GAME=<id> wakeorder` (the times count on a phone: `wakeorder-android`). Pixel 9 Pro, six workers, 300 rounds, three runs each: a worker started more than 1 ms late in 77 to 97 % of the rounds, with a phone core each in 2 to 10 %.

### A same-core handoff holds only a waker pinned to that core

- **Symptom:** the picture stops for good while sound goes on; the main thread spins in the game's own wait loop (a `sample` of the process shows it in guest code, no SVC), the other guest threads wait, and the job workers it waits for sit in `svc_thread` → `dm_yield_to_core_peers` → `nanosleep`.
- **Cause:** the [same-core handoff](#same-core-wake-handoffs) held the waker until every higher-priority thread its wake made runnable on its core had blocked, whatever the waker's own affinity mask. Batman: Arkham Knight's job workers (priority 43, mask 0x5) finish a job and signal the main thread (priority 29, pinned to core 0), which right away hands them two more jobs and spins on a counter until both are done (`main+0x12f8010`, the counter `main+0x511c0f0`); it never blocks, so the worker that signalled it never came back, and as New Story loaded neither job ran. Horizon's scheduler moves a thread preempted on one core to another core of its mask that runs nothing of higher priority (Mesosphere's `KScheduler` migrates suggested threads), so there the worker goes on on core 2. The host also gave the guest main thread an affinity mask of 7, where Horizon creates every thread, the main thread too, with its ideal core alone (`KThread::Initialize`).
- **Fix:** `dm_yield_to_core_peers` returns at once for a caller whose mask allows another core, and such a waker is not marked for the handoff (`note_runnable`, `hle_thread.c`); the main thread's mask is 1 (core 0). A pinned waker keeps the handoff as before. `make -C runtime/tests GAME=<id> preempt` has the case (exclusion 7: the signaller's mask is 0x5, and it returns before the woken worker's payload).
- **Found on:** [Batman: Arkham Knight](../../titles/0100ACD0163D0000/README.md): every route run froze at New Story (frame 7,800 in one, 11,700 in another); with the fix the opening cutscene plays.

### Changing the waker's core during a handoff

- **Symptom:** a worker moves its starter to a free core and waits for work, but the starter never returns from `StartThread`.
- **Cause:** `dm_yield_to_core_peers` checked the starter's core and affinity only on entry. Even after `SetThreadCoreMask` moved the starter, the worker on the old core still held it. Horizon can schedule both threads once they have separate cores.
- **Fix:** read the current affinity on each pass. A single bit identifies the only core that can hold the caller. A mask with several bits releases it as in the [ordinary handoff](#a-same-core-handoff-holds-only-a-waker-pinned-to-that-core).
- **Check:** `t_preempt` changes mask 1 to 2 and to 3 inside the handoff. The starter must return with the higher-priority worker still runnable. The pinned cases still require the worker to finish or block first.

### Lock-free queues published without barriers

- **Symptom:** the picture stops and stays (sound goes on) at random places, about one run in two: every task worker waits on its own event, and the task a waiter waits for counts a subtask that is marked queued but is in no queue (the ring's head equals its tail).
- **Cause:** a game's task ring publishes an item with two plain stores, the item and then the new tail, with no lock on that side, and its pop reads the tail and then the item with no barrier between. ARMv8 lets another core see those stores, and satisfy those loads, out of order; the Switch's Cortex-A57 cores practically never show it. A worker sees the new tail with the slot's old null, takes the empty slot (head + 1, the slot cleared) and the item is lost.
- **Fix:** the game's own code is wrong, so a per-build cut (its `patches.py`) puts a `dmb ishst` between the push's two stores and a `dmb ishld` between the pop's two loads, in the place of reloads of the tail and the head whose values the instructions around them take from registers instead.
- **Found on:** [Batman: Arkham Knight](../../titles/0100ACD0163D0000/README.md) (push `main+0xc5adbc`, pop `main+0xc5ab30`), by [pull request #340](https://github.com/seedds/nxnative/pull/340), whose runs froze in 2 of 3 before the cuts and in none of 5 after; another engine's queue of the same shape can drop items the same way.

### A host lock held across a same-core handoff

- **Symptom:** the game freezes when a movie starts playing beside the game (a guide movie in a corner of the screen): the last frame stays, the process idles at a few percent of a core, and the thread dump shows a lower-priority job thread `running/not waiting` with its backtrace in the movie player (`ReleaseOutputBufferIndex`), the main thread waiting for it, and the movie's input thread `running/not waiting` too. A `sample` of the process shows the job thread in `md_pump` → `md_event` → `dm_yield_to_core_peers`, and the input thread in `h_movie_SendIn` → `md_pump` waiting for a pthread mutex.
- **Cause:** the host's movie decoder holds its decode lock (`dmu`) across guest code: the "input available" and "output ready" events are signalled with the SDK's `SignalEvent` from inside `md_pump`. The signal woke the movie's higher-priority threads pinned to the signaller's core, so the signaller's [same-core wake handoff](#same-core-wake-handoffs) waited for them to block before its SVC returned. One of them, the input thread, had called `SendInputBufferForDecode` and was waiting for `dmu` in host code. A thread waiting for a host lock still counted as runnable, so the handoff never ended and the lock was never released. On Horizon that lock is guest-visible (the SDK's decoder holds an `nn::os` mutex there), and a thread waiting for it is blocked.
- **Fix:** `dm_host_lock` (`hle_thread.c`) takes a host lock that HLE code holds while it runs guest code. A guest thread that has to wait for it is in a [native HLE wait](#native-hle-waits-release-the-guest-core) (`dm_thread_native_wait`) while it waits: blocked for `thr_runnable`, and out of the handoff that made it runnable, so the handoff does not wait for it. The movie decoder takes `dmu` and the deferred-event lock `g_dfmu` with it (`hle_movie.c`). Releasing `dmu` before signalling instead would let a signal land after `Stop` has returned, on events the game is tearing down (the reason `md_defer_body` signals under its lock).
- **Check:** `make -C runtime/tests GAME=010093801237C000 preempt`, handoff scope "woken thread waiting for the signaller's host lock": the signaller holds a host lock across its signal and the woken higher-priority worker waits for it with `dm_host_lock`. The signaller must return before the worker finishes; without the native wait around the lock the test never returns.
- **Found on:** [Kirby and the Forgotten Land](../../titles/01004D300C5AE000/README.md): the first guide movie ("A Jump", 480×270 VP9) froze the game on the first walk from the beach, every time. The job worker (priority 46) and the movie threads (priority 44) are all pinned to core 0.
- **Found on:** [Xenoblade Chronicles 3](../../titles/010074F013262000/README.md), whose 140-second opening VP9 movie stopped at its first output release. A live stack sample identified the input thread in `md_pump` waiting on `dmu`, and the output thread holding it inside `SignalEvent` → `dm_yield_to_core_peers`.

### Simultaneous crashes of several threads

- **Symptom:** several threads crash at once and the dumps interleave, then the process hangs instead of exiting.
- **Cause:** Unity's job threads tend to crash together.
- **Fix:** `crash.c` lets only the first crashing thread print (`crash_gate`); the others stop in `pause()`, and a 15 s alarm ends the process if the dump itself stalls.
- **Found on:** Unity titles in general.

### Identifying the worker that took a fault

- **Symptom:** several workers are running when a crash is reported. Matching the faulting registers to one worker's last system calls is ambiguous.
- **Cause:** the thread taking the dump cannot suspend itself for a second backtrace. Another thread can also have no backtrace if suspension fails.
- **Check:** `thr_bt` in `hle_thread.c` prints the guest handle running the dump. On a fatal signal that handle identifies the worker whose registers are at the top. Use its history for the last completed waits and wakeups. A dump taken on a host watchdog has no guest caller.
- **Test:** `t_thread_answers` checks that only the live caller gets the marker even when an exited thread has the same host thread identifier.

### Arguments at a write to address zero

- **Symptom:** a store to zero at the same instruction on each launch. Some argument registers have different addresses each time and no corresponding memory dump.
- **Cause:** the image moves between runs. The register dump reads only aligned words, so it can miss a pointer to a message. A deliberate failure path and an absent object can both end in this store.
- **Check:** for a fatal write to zero, `crash.c` gives the module offsets of x0 through x7 that point into images. `(ro)` marks the interval from the read-only segment to the start of writable data. It never reads the message. Check the instructions up to the fault for where the address and value came from. A repeated offset alone does not identify the reason for the failure.
- **Test:** `t_stall_dump` passes a synthetic fault to the handler with an unaligned read-only pointer, a writable pointer and one just outside the image. A read fault leaves out the line.

### The game's process ends and the player sees nothing (Android)

- **Symptom:** on Android the game "crashes instantly with no error": its screen goes away and the launcher shows as if nothing happened. The game's log has no line about the end (a Java exception in `dev.nxnative.android:game` is only in logcat's crash buffer), or ends in `CRASH sig=`, `FATAL`, `GPU hang` lines nobody sees; Android's own kills (out of memory, not responding) leave nothing at all.
- **Cause:** the game runs in a process of its own (`:game`); when it dies its activity goes with it and the launcher's screen comes back, which knew nothing of the end. Android's handler for an uncaught exception writes only to logcat, and its kills write nowhere the app reads unless it asks.
- **Fix:** the run's exit record, `<app files>/last-exit.txt` (`ExitWatch.java`, keys in `ExitNotice.java`): `state=running` at the start, `state=stopped` on Stop; an uncaught-exception handler installed first in `GameActivity.onCreate` appends `state=java` and writes the trace into the run's log as `[RED] crash:` lines (a log of its own when none was started), then hands on to Android's; `nxlaunch.c` installs a signal handler before the host's (SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGABRT, SIGFPE: `crash.c`'s `on_crash` prints the crash into the log and hands the signal on to it, and it to debuggerd's) that appends `state=native`, the signal, the fault address and pc with `open` / `write` only; the host's return appends `state=host_exit`. The launcher reads the record on every resume and every 2 s while it shows and a game runs; once the `:game` process is gone it adds Android's `ApplicationExitInfo` for that pid and the end of the run's log (`GPU hang`, `FATAL`, `CRASH sig=`, `out of memory`), and shows "The game stopped unexpectedly" with one sentence of cause, **Share log** (that run's log) and **OK**, once (`shown=1`). The player's own ends (Stop, swiping it away, an app update, the game's own exit) show nothing. `DM_TEST_CRASH=java|native` in the test app tries it.
- **Found on:** every game; first an overlay `NullPointerException` (`Overlay$Block.draw` from `GameActivity.fpsTick`, fixed separately).

### Two game instances, and a host left without its screen (Android)

- **Symptom:** players see "two instances" of Asterwake: Recents shows two cards (Home and the game, or an old game card that starts the game again); crashes when a game is started after the app's icon was used during play, which go away once the extra card is closed. `dumpsys activity` shows a `:game` process alive (gigabytes, holding the save's lock) with no game screen, or a recent task with `Activities=[]`.
- **Cause:** `GameActivity` (singleTask, process `:game`) had the package's default task affinity. Home started it into Home's own task, a frontend (`FrontendLaunch`, `FLAG_ACTIVITY_NEW_TASK`) into Home's task when Home was alive, else into a new one; so the cards depended on what ran before. The launcher's icon brings singleTask Home forward and Android finishes the game's screen above it in that task, but the host (a native thread) ran on, suspended, in `:game`. `onDestroy` only let go of the screen's listeners. Play on another game then created a new `GameActivity` in that process: `hostRunning` was true, so it attached to the old title's host (the "stop it first" check was only in `onNewIntent`). Stop killed the process without finishing the activity, which left its task in Recents with no activity; tapping it started the game from the stored intent.
- **Fix:** `GameActivity` has `taskAffinity="${applicationId}.game"` and `autoRemoveFromRecents="true"`: always its own task, never torn down by the icon (`GameReturn` brings it back), and the card goes when the screen finishes. A screen that goes for good (`RunGuard.endsProcess`: finishing, not a configuration change) ends the process as Stop does (`GameActivity.endProcess`, `state=stopped` in the exit record); Stop and `end()` finish the screen and its task (`finishAndRemoveTask`) first. A screen created for another title while a host runs shows the running game and the "stop it first" dialog (`RunGuard.otherRunning`). Home's task is left out of Recents while the game's screen shows (`GameReturn.homeInRecents`), so one card shows. Tests: `app/tests/java/play/GameReturnTest.java`.
- **Found on:** every game (player reports; seen on the test phone with `dumpsys activity`).

## Synchronization and address arbitration

### Unknown address arbiter operations

- **Symptom:** a refused operation changes a synchronization word or puts a thread to sleep.
- **Cause:** an unknown `WaitForAddress` type fell through to the less-than test. An unknown `SignalToAddress` type followed the increment-and-wake path.
- **Fix:** check the 32-bit operation before accessing the word or wait queue. Types outside 0–3 for a wait or 0–2 for a signal return InvalidEnumValue (0xF001).
- **Check:** `t_thread_answers` exercises each upper bound and −1, checks that a refused signal leaves the word alone, then decrements and increments it with supported operations.

### `SignalToAddress` type 2 with count ≤ 0

- **Symptom:** none seen; found while investigating [Fire Emblem Engage](../../titles/0100A6301214E000/README.md)'s demo crash, which it did not change (that was the address-space shortage, [Size-aligned regions exhaust the alias address space](memory.md#size-aligned-regions-exhaust-the-alias-address-space)).
- **Cause:** for `SignalToAddress` type 2 (`SignalAndModifyByWaitingCountIfEqual`) with count ≤ 0 and waiters present, the new value is `value − 2`, not `value − 1` (mesosphere `KAddressArbiter`; Ryujinx and yuzu agree). The host had −1.
- **Fix:** the host writes `value − 2`, the specified behaviour.

### `WaitForAddress` type 3: 64-bit wait if equal

- **Symptom:** a 64-bit wait could return at once or block when it should not (not met in a game).
- **Cause:** Horizon 18 added a 64-bit "wait if equal" arbitration type, which SDK 19 exports as `nn::os::WaitForAddress(const long*, long)`; the host used to fall into its 32-bit "wait if less than" test.
- **Fix:** type 3 compares the 64-bit value (`hle_thread.c`).
- **Found on:** [Pokémon Legends: Z-A](../../titles/0100F43008C44000/README.md) (SDK 19.3.11): Z-A does not call it, but the SDK has it.

### Unity's stream buffer handshake loses a wake-up

- **Symptom:** boot stops before or soon after the first frame with the CPU at 0% and every guest thread waiting on a condition variable: the main thread in `nn::os::AcquireSemaphore` after posting a command to `UnityGfxDeviceWorker`, the worker in `AcquireSemaphore` too, one condition wait after it (`wait #` one higher).
- **Cause:** a memory-order race in the game's code, not a host bug. Unity 2018.4's `ThreadedStreamBuffer` (the ring buffer every Unity worker thread is fed through) wakes a sleeping side with a Dekker handshake: the reader that finds nothing sets "reader sleeping" with a store-release and loads the write position again before sleeping on its semaphore; a writer stores the write position with a store-release and then checks that flag (and the mirror pair for a writer short of space). The second access of each side is a plain `ldr`, and AArch64 lets a plain load complete before an earlier store-release is visible, so both sides can read the old value and neither signals. The Switch's Cortex-A57 allows it too.
- **Fix:** `patch_nso.py` turns the first plain load after a store-release into a load-acquire (`ldar`), which the store-release orders after the store (`store_load_sites`), in every module of every game, by shape: a zero-offset load of a general register within 8 instructions, in a straight line. `prepare/tests/test_store_load_order.py` checks the shape. Until 2026-12-22 this was a rule that recognised the four functions of Unity 2018.3 and 2018.4 by fingerprint; one function that differed made it skip all four.
- **Found on:** [FINAL FANTASY CRYSTAL CHRONICLES Remastered Edition](../../titles/0100CE4010AAC000/README.md) 1.0.0 and 1.0.3 (Unity 2018.4.2f1). Pokemon Mystery Dungeon: Rescue Team DX 1.0.0 on the AYN Thor: a black screen at its second start, with the write position at 0x750f4, the worker's last look at it 0x750f0 and its "sleeping" flag set. The rule finds the eight known places there and 148 more.
- **Check:** the two instruction sequences alone, 5 million rounds on the Thor: both threads missed each other 594,152 times on cores 3 and 7 and 1,424 times on cores 4 and 3 with `ldr`, never with `ldar`; the small cores 0 and 1 never did.

### A task ring hands out an empty slot on newer cores

- **Symptom:** the game waits for good on a task that never ran (Batman: Arkham Knight: at the menus, in the opening, in Pauli's Diner; 2 of 3 runs, pull request #340).
- **Cause:** the push stores the item and then the new tail with plain stores, the pop reads the tail and then the item with plain loads. Armv8 lets a worker see the new tail with the slot still empty. The Switch's Cortex-A57 practically never shows it.
- **Fix:** `patch_nso.py` puts `dmb ish` after the item's store and after the load of the tail (`ring_sites`), in every module of every game, by shape: 8-byte items at an index masked to its low bits, two 32-bit counters side by side. `prepare/tests/test_ring_fill_sites.py` checks it. **Open:** checked on the words the game's patch names, with the ones between them assumed, not on the game's program; the patch in its profile stays until a run without it.

### Trinity's rendezvous loses its release

- **Symptom:** the picture stops and sound goes on, at a random frame (3,000 to 51,300, about 100 s at the quickest), with no `[RED]` line and the GPU idle and caught up. `main` is parked in `nn::os::WaitConditionVariable`, called from the park in Trinity's submit loop. The release flag is set, the state word is 1, the mutex is free, and no `SignalProcessWideKey` was ever issued for that key.
- **Cause:** a memory-order race in the game's code, not a host bug. The completer sets the release flag with a plain `strb`, then reads the main thread's state word with `ldar`, and returns without a wake if it is 2. A load-acquire does not order an earlier plain store, so the flag can stay invisible after that read. Main left the state at 2 when it woke its own participant at the start of the submit, and it runs out of work about when the completer runs. It resets the state to 0, reads the flag as 0, sets the state to 1 and parks; then the flag lands and nothing wakes it. Main's side is ordered (its `stlr` is followed by a spinlock's `ldaxr`), so the completer's pair alone allows this. Armv8 allows it on the Switch's Cortex-A57 too; whether it happens there is not known.
- **Fix:** `patch_nso.py` puts `dmb ish` after the store (`flag_store_sites`), in every module of every game, at every place of this shape: a plain store of a constant outside the stack, then within a few instructions a load-acquire whose value a branch tests, with no barrier, call or store-release in between. The store moves to the patch area with the barrier behind it, so no register or frame word is given up. No build ID, address or fingerprint, and one place that cannot be rewritten does not stop the others (it is logged: `no barrier after N flag stores`). The statistics line counts them as `flag_store_ordered`. `prepare/tests/test_flag_store_order.py` checks the shape on hand-assembled words, Scarlet's completer among them. No host change can do this: TSO allows the same reordering, and a spurious wake only re-checks the event, which stays signalled.
- **Check:** a standalone test of the two instruction sequences on an M4 Pro lost the release in 13,515 of 2,000,000 rounds with main's path about 110 ns longer, in 15 at about 1.6 µs and in none at about 6 µs; with the barrier, in none of 15,000,000. **Open:** this is the code and that test, not a run of the game. Proving it takes long clean runs of a build that froze, past the 94,800 frames an earlier clean run reached.
- **Found on:** [Pokémon Scarlet](../../titles/0100A3D008C5C000/README.md#threads) 4.0.0 ([issue #1250](https://github.com/seedds/nxnative/issues/1250)); the completer read in 1.0.0 (`main+0x28f872c`), and 4.0.0's at `main+0x2d0010c` by the issue's addresses. The same park appears in a [Violet 1.0.0 report](https://github.com/seedds/nxnative/issues/271#issuecomment-6549600165). Issue #1250 says Legends: Z-A has the same rendezvous; its code was not checked.

### Lock acquire without acquire ordering runs a queue item twice

- **Symptom:** a game that runs on the Switch crashes 10 to 60 s into a scene, at a different place each run, with garbage in a list the game just built (Breath of the Wild 1.6.0: `h_nvnBufferGetAddress` called with a row's metadata word as the buffer pointer, `main+0x14ef6e0`; also faults in `main+0x12970dc`, `+0x13615f4`, `+0x1445d48`, `+0x1472470`). A trace of the draw-list builders shows two threads inside the same view at once, running the same job descriptor.
- **Cause:** the game's own spin lock takes the lock with `ldxr w9,[x23]; cbnz w9,<ldxr>; stxr w9,w8,[x23]; cbnz w9,<ldxr>`: an exclusive load with no acquire ordering, and no barrier after the loop. The architecture lets the loads that follow (the queue's count, head and ring) be satisfied before the lock is held; the game ran on the Switch's Cortex-A57 without that showing (why is not known). Two workers read the same head, both pop it and both run the job. The unlock is ordered (`dmb ish` before the store), and Nintendo's SDK locks use `ldaxr`. The same loop followed by `dmb ish` is ordered and harmless: Tears of the Kingdom's main has 32 such, Super Mario Bros. Wonder's 33, all fenced. In Breath of the Wild 1.6.0 the job queue pop (`main+0x13a0784`) and submit (`main+0x13a0068`) have the bare form, 412 loops of this shape in the module (counted without the barrier check; 1.9.0 has none of either form); Super Mario 3D All-Stars' main has 7.
- **Fix:** `patch_nso.py` makes every such acquire an `ldaxr` (`acquire_lock_sites`), in every module of every game, found by the instruction shape (an exclusive load, a `cbnz` back to it, a store-exclusive of a non-zero value to the same address, a `cbnz` back to the load), unless a `dmb ish` or `dmb ishld` follows the loop. No address list.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md) 1.6.0 ([issue #251](https://github.com/seedds/nxnative/issues/251)): the same job descriptor ran on two threads 8 us apart.
- **Check:** another game that fails like this: trace which job a worker takes (a branch slot at the job entry, a lock-free per-thread ring); the same descriptor on two threads at once is this bug. Count the unfenced bare `ldxr` acquires (`acquire_lock` in the rewriter's statistics line).

### Late PhysX task destructor after the unlock

- **Symptom:** a PhysX worker crashes in a task's `removeReference` with a null task manager, right as the game switches to 30 fps (`pc=main+0x10ccf28`, `lr=main+0x13c236c`).
- **Cause:** the game publishes completion before task teardown ends, then reuses the same task. Its main thread rebuilds each world's completion task before `simulate`; the worker sets done, notifies and unlocks inside `run`, then calls `release`, whose destructor clears `mTm`. Another core may rebuild it in between. This is a guest lifetime race: an unlock cannot protect subsequent destructor writes. PhysX's [task contract](https://github.com/NVIDIAGameWorks/PhysX-3.4/blob/master/PxShared/include/task/PxTask.h) places recycling in `release`, after `run`, and its `PxLightCpuTask` destructor clears `mTm`. There is no measured Switch timing guarantee that makes the ordering safe. The game's offsets, affinities and replay evidence are in its note.
- **Fix:** a per-build cut makes that one `release` a `ret` (its `patches.py`); the destructor frees nothing and the step rewrites every field.
- **Check:** with a forced late release the original faults at the recorded null-manager load; normal release-before-rebuild succeeds; the registered cut preserves the new task. This controlled replay has no host mutex or graphics implementation in its failure path.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md). How it was found is in [05](../agents/05-debugging.md#racy-crashes-load-trace-gates).

### The thread handle at ThreadLocalRegion+0x110 (SDK 22)

- **Symptom:** `game called nn::diag abort: Result 0, call site sdk+0x153c34` during `main`'s static initialisers, `bt: sdk+0x153c34 sdk+0x137eb4 sdk+0x13dc50 sdk+0x13fa90 sdk+0xa4d64 main+0x134 run_module_inits+0xa8 guest_main+0x15c main+0xfc start+0x1a20`, and no game code on the stack at all.
- **Cause:** those frames are `pthread_mutex_lock+0xa4`, `nn::nlibsdk::heap::TlsHeapCentral::LockMutexSlow`, `nn::nlibsdk::heap::CentralHeap::MakeCache` and `nn::mem::StandardAllocator::Allocate`, called out of `__nnmusl_init_dso`: the first heap lock of the SDK's own allocator. `pthread_mutex_lock` takes a slow path when `InternalCriticalSection::IsLockedByCurrentThread` reports the mutex is the caller's, and that check is `mrs tpidrro_el0; ldr w8,[x8,#0x110]; ldr w9,[x0]; and w9,w9,#0xbfffffff; cmp w8,w9; cset w0,eq` — **the owner is the 32-bit thread handle at `ThreadLocalRegion+0x110`**, which SDK 22's `InternalCriticalSection::Enter` (`sdk+0x14b560`) writes from there. The host wrote only +0x1F8 (the thread object pointer), which is what SDK 16's mutexes compared, so +0x110 stayed 0, which is the owner word of an unlocked mutex: every unlocked mutex read as the caller's, and the abort fired on the first one.
- **Fix:** the host stores each thread's handle (`thr_t` handle, never 0; until 2026-12-24 its kernel ID, which `ArbitrateLock` cannot look an owner up by) at `ThreadLocalRegion+0x110` as well as the thread object at +0x1F8: `guest_thread_set_handle` in `thread.c`, called by `hle_thread.c` when a guest thread starts and for the main thread before any guest code runs. SDK 22 still wants +0x1F8 for the current thread: `ThreadManager::CreateThread` (`sdk+0x149a78`) and its thread init (`sdk+0x149ff0`) both `str x0,[tpidrro_el0+0x1f8]`.
- **Check:** during the bring-up the thread's ThreadLocalRegion showed +0x110 at 0 with +0x1F8 set; with the fix the allocator's first lock takes the fast path and the boot reaches `nnMain`.
- **Found on:** [Well Dweller](../../titles/0100217023F6C000/README.md) (SDK 22.2.0). Any SDK 22+ game that locks a mutex before `nnMain` would hit this; a game whose mutexes are all taken by a thread that already owns them would not notice.

### Lock words that name no thread

- **Symptom:** a thread waits forever in `ArbitrateLock` or, after a signal, on the lock of its condition variable; `[RED] ArbitrateLock: the lock word ... names no thread` now says so.
- **Cause:** the host compared only the lock word and queued the caller, whatever the owner handle named. Nobody hands over a lock that no thread owns.
- **Fix:** as Horizon: `ArbitrateLock` answers `InvalidHandle` at once when the owner handle names no thread, and `SignalProcessWideKey` ends such a waiter's wait with `InvalidState` (`lock_acquire_for` in `hle_thread.c`). An owner that exited with its handle still open is waited for, as on the console.
- **Check:** `t_arbitrate_lock`.

### A new thread takes its creator's floating-point state

- **Symptom:** arithmetic in a worker differs from its creator's (denormals flushed in one and kept in the other).
- **Cause:** Horizon copies FPCR and FPSR at `CreateThread`. The host's new thread had whatever its creating pthread held at that moment.
- **Fix:** `CreateThread` keeps both values from the SVC gate frame and `thread_main` sets them before the guest's first instruction.
- **Check:** `t_arbitrate_lock` (`check_create_thread_fp_status`).

## Yields and spin waits

The yield back-off (`DM_YIELD_BACKOFF`) and the rewriter's spin waits (`patch_nso.py` "Spin waits", `dm_spin_wait` in `hle_thread.c`), with their measurements, are in [development.md](../development.md#power) ("Yield loops", "Spin loops").

### Timer slack in guest sleeps (`sleep_precise`)

- **Symptom:** a 30 Hz game thread runs at 27 Hz, and whatever it paces comes out slow (cutscenes at 36 ms per frame instead of 33.3; gameplay was fine at 60).
- **Cause:** Dread's sound thread (`main+0xf95b0`) reads a millisecond clock, updates, then sleeps "33 ms minus this round's work", so on the host its period was 36.9 ms. The cutscene loop renders a frame whenever the audio play position, which that thread refreshes, moves (`main+0x119a3d0`; the position is played samples ÷ sample rate of the cutscene's stream), so cutscenes ran at about 27 fps.
- **Fix:** `SleepThread` sleeps three quarters of the remaining time per step until within 20 µs (`sleep_precise` in `sleepers.h`). That tolerance applies after the first host sleep. The old check skipped the first sleep for a 20 µs request and let the game poll continuously in [Ocarina of Time on Thor](../../titles/0400486024DEC000/README.md#asterwake-on-adreno-740).
- **Found on:** [Metroid Dread](../../titles/010093801237C000/README.md): cutscenes at 33.3 ms, the sound thread at 33.2 ms. [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md)'s frame-time p95 also went from 19.7 to 18.4 ms.
- **Note:** timed waits (`WaitSynchronization`, condition variables) still use the host's own timeouts.

### Memory given back while a short sleep ends

- **Symptom:** one crash in many runs, a read of a block that was just given back (`fault alias: decommit NONE` with a start a moment before the fault), often when a film or a scene ends.
- **Cause:** a worker polls a "finished" byte with `SleepThread(100 µs)`. Another thread sets the byte and the game then gives the block that holds it back (`UnmapPhysicalMemory`). The last read can race the release. Host timer slack or scheduling could delay the worker. The fault time in the log is taken after the fault hooks run and does not tell when the sleep ended.
- **Mitigation:** `guest_release` (`hle_svc.c`) first gives threads whose sleep is over or ends within 0.2 ms a chance to run (`dm_guest_sleepers_pass` in `sleepers.h`). A worker leaves its slot before returning to the game, so the wait cannot guarantee that the last read has happened.
- **Found on:** Kirby Air Riders, `main+0x2ecff20`, at the end of a tutorial film. `t_release_sleepers` exercises the race with the real system calls.
- **Not covered:** a thread that polls with timed waits (an event or condition variable with a timeout) instead of sleeps.

### Release waits over their budget

- **Symptom:** a burst of memory releases beside a sleeping worker can ask for more than 1 ms of sleeps in one 16 ms period, even when every host sleep ends on time.
- **Cause:** `dm_guest_sleepers_pass` checked the budget before each 20 µs sleep, then always asked for one more to let the worker return from its system call. A worker still asleep at 1 ms cost 1.02 ms. A step could also start with less than 20 µs left.
- **Fix:** each step, including the last, uses only the time left in the shared budget. Once it is spent, releases skip the sleeper scan until the next period. The host can still wake a thread late. `t_pollwait` checks both punctual and late wakes with a controlled clock.

### Sleeps under 20 µs take the yield path

- **Symptom:** a guest thread keeps a core at 100% with billions of `SleepThread` calls.
- **Cause:** The original `sleep_precise` tolerance let sub-20 µs requests return immediately, so loops using them could run continuously.
- **Fix:** sleeps under 20 µs take the yield path and its back-off (plain yields for the first 2 ms of a run, then short sleeps).
- **Found on:** [Super Mario Galaxy](../../titles/010099C022B96000/README.md): Hagi polls with `SleepThread(100 ns)` (`main+0x517c`), 1.4 billion calls in 200 s, and the render thread nearly as busy. The two threads went from 199 s and 171 s of CPU per 200 s to 5 s and 19 s per 120 s, at the same frame rate.

### Short timed waits are polls

- **Symptom:** a thread polls at full speed although the power line's yields (if any) show no back-off sleeps; a `sample` of the host shows it in `svc_thread` → `block` → `pthread_cond_wait` with timeouts of nanoseconds, between plain `cthread_yield`s.
- **Cause:** a guest loop that waits with a timeout of a few hundred nanoseconds (a condition variable, an event) until another thread signals. Each wait times out at once, as it would on Horizon, so the loop spins. When it also sleeps under 20 µs between its waits, those sleeps take the yield path ([Sleeps under 20 µs take the yield path](#sleeps-under-20-µs-take-the-yield-path)), but each wait was another SVC between two yields, so every yield began a new run and the back-off never started; a loop of waits alone had no yield at all.
- **Fix:** a wait with a timeout under 20 µs (`WaitProcessWideKeyAtomic`, `WaitSynchronization`, `WaitForAddress`) is a step of the run of yields (`poll_wait_begin` / `poll_wait_end` in `hle_thread.c`): it continues the run when the SVC before it was one of the run's steps and under `SPIN_GAP_NS` (20 µs) of guest work came after it, and once the run has lasted the back-off's start (2 ms) its timeout becomes the back-off's sleep. A lengthened wait still ends at once when it is signalled. A wait that is signalled ends the run. The yields' register test does not apply to waits, since the SDK's own frames hold the time left at the SVC (SDK 3.5.1's `InternalConditionVariableImplByHorizon::TimedWait` keeps it in x21); a loop that works more than 20 µs between its waits starts a new run at each one.
- **Found on:** [Hyrule Warriors: Definitive Edition](../../titles/0100AE00096EA000/README.md#power) (KTGL, SDK 3.5.1): its main thread waits for its frame's event with `TimedWaitEvent(30 ns)` and `SleepThread(1 µs)` in turn, its update thread with `TimedWaitEvent(500 ns)` alone.
- **Check:** `make -C runtime/tests GAME=<id> build/t_pollwait && runtime/tests/build/t_pollwait`: loops of waits alone and of waits between short sleeps (condition variable and `WaitSynchronization`) back off after 2 ms, a loop with 30 µs of work between its waits does not, and a lengthened wait returns at the signal.

### Waits with a timeout of 0 are polls

- **Symptom:** a guest thread keeps a core busy with millions of `WaitForAddress` or `WaitSynchronization` calls a second, all with a timeout of 0 and all timing out; no yields and no back-off sleeps in the power line.
- **Cause:** the loop asks for an event or a light event with a timeout of 0 (`TryWaitSystemEvent`, `TimedWaitLightEvent(ev, 0)`) until another thread sets it. Such a wait answers at once, as on Horizon, and was no step of any run ([Short timed waits are polls](#short-timed-waits-are-polls) takes timeouts from 1 ns).
- **Fix:** `zero_poll_end` in `hle_thread.c`: once a run of them has lasted the back-off's start (2 ms), the thread sleeps the back-off's length after a poll that timed out. The answer does not change, a poll that finds its object ready never sleeps, and the thread is no waiter while it sleeps. The run starts again when another SVC came between, when x19–x28, the return address or the polled object differ from the last two polls' (a loop that moves on), or after more than 2 µs of guest work: a worker that looks at a stop event between two pieces of work must not be slowed down.
- **Found on:** no game run here: written from reports of audio and loading threads that poll this way.
- **Check:** `t_pollwait`: such a loop sleeps from 2 ms on and not before; a changed value or a signalled event is answered at once; loops that move on, poll several objects in turn or work between their polls never sleep. A power line of a game on a device is still to be measured.

### A host timeout lasts until the clock catches up

- **Symptom:** moving the phone's clock back during a load can leave a fence, a film buffer or a save waiting for the whole adjustment. The UI timeout on pause or surface destruction can also be missed.
- **Cause:** the kernel's timed guest waits already used elapsed time on Android. Host condition variables still used calendar deadlines. Even the replay worker's 1 ms check for a store to a mapped event could wait an hour when no signal accompanied the store.
- **Fix:** `base/cond_wait.h` makes deadlines on `CLOCK_MONOTONIC` and waits on the same clock. The host, file, service, video and Vulkan waits keep their budgets across unrelated wake-ups. Calendar and file timestamps keep their wall time.
- **Check:** `test_vka_completion` moves the clock back one hour between the deadline calculation and a fence wait without a producer. It must time out in 2 ms. `t_net_eventfd` checks the 100 ms poll interval. `test_android_motion_async` and `test_vk_compute_layout` check the gate and pipeline deadlines.

### Timed waits on the wall clock (Android)

- **Symptom:** after the phone's clock is set back during play (network time, the user), a game thread that waits with a timeout sleeps for the time the clock went back; a game that polls with timed waits stops, as if a wake-up were lost.
- **Cause:** a guest wait's timeout was a `pthread_cond_timedwait` deadline taken on `CLOCK_REALTIME`, the condition variable's default clock. Set back by an hour during a 2 ms `TimedWait`, the timeout came an hour late.
- **Fix:** on Android a thread's condition variables (`cv`, `pcv`) are made for `CLOCK_MONOTONIC` (`wait_cv_init` in `hle_thread.c`) and their deadlines are taken on it (`WAIT_CLOCK`).
- **Found on:** no game run: found in a fork's stress test of the host's waits, written while looking for a rare freeze of [The Legend of Zelda: Echoes of Wisdom](../../titles/01008CF01BAAC000/README.md) (this was not shown to be that freeze's cause).
- **Check:** `t_pollwait` on Android (NDK build, run on the phone): a thread's wait condition variable keeps a deadline of the monotonic clock's now + 50 ms (it returns at once without the fix).

### Yields that make progress return at once (`thr_yield`)

- **Symptom:** a loading screen sits for a minute with the CPU nearly idle; one thread yields thousands of times a second, every yield a back-off sleep (the power line's top yielder, with as many back-off sleeps).
- **Cause:** the thread was working, not waiting: its loop calls `nn::os::YieldThread` once per item, and the back-off made each yield a 250 µs sleep.
- **Fix:** a yield whose caller's x19–x28 changed since the last one is progress (`thr_yield` in `hle_thread.c`; the SDK reaches the SVC through tail branches, so those registers are the loop's own): it returns at once with no host call, and the run starts again. Polls keep those registers (Three Houses' limiter, Galaxy 2's Hagi sleep poll at `main+0x11ec`); counters move them.
- **Found on:** [Animal Crossing: New Horizons](../../titles/01006F8002326000/README.md): a black screen with the plane icon for 77 s after the opening movie, `SaveProc` at about 2,600 yields a second, its grid walks over the new island (`main+0x157d020`) yielding once per cell; also about 40 s of the same at boot. The island now shows about 10 s after the movie, as with `DM_YIELD_BACKOFF=0`. Polls that keep their registers: [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md), [Super Mario Galaxy 2](../../titles/0100FD8022DAA000/README.md).
- **Check:** check such a change on [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md) outdoors: its `PlacementMgr` and `RadarMgr` turned out to yield per item too, and a `sched_yield` on each of their 200,000 yields a second cost a third of a core more than the back-off had; with no host call, CPU energy fell instead (numbers in [development.md](../development.md) "Yield loops").
- **Note:** a temporary log of which of x19–x28 move at each yield, per thread, is what told the two kinds apart.

### A wait at two yields is not progress

- **Symptom:** one guest thread keeps a host core at 100% with about a billion yields a minute (`SVC 0xb` in `DM_HLECOUNT`), none of them a back-off sleep, while the game itself plays normally.
- **Cause:** the loop waits at two yields whose callee-saved registers differ, so each yield looked as if the loop had moved on since the last one, and returned at once. Hades' `NetworkPollThread` (`main+0x27aaa0`) yields between its passes with w23 = 0, and in each pass yields while the nifm request is on hold with w23 = 2,000, its retry count.
- **Fix:** a yield is progress only when x19–x28 differ from both of the last two yields (`thr_yield` in `hle_thread.c`): a loop that comes back to the registers of the yield before last is waiting, and the run goes on to the back-off. Counters and cursors (Animal Crossing's grid walk, Breath of the Wild's batches) never come back, so they still return at once.
- **Found on:** [Hades](../../titles/0100535012974000/README.md), with [Network requests stay on hold before they settle](services.md#network-requests-stay-on-hold-before-they-settle). Neither change alone was enough: in 60 s of its smoke route the process used 117 s of CPU on `main`, 119 s with only the nifm change (627 million submits, a pass now ended at the second query) and 122 s with only this one (1.38 billion queries, the 50 ms hold still timed out). With both it used 62 s, as with the poll thread's yields turned into sleeps: 216,000 yields, most of them back-off sleeps.
- **Check:** a temporary per-thread count of the yields only this rule keeps in a run, and of the back-off sleeps those runs then took, on boots and play of other games: Tears of the Kingdom's main thread and ModuleSystem workers about 0.1% of their yields (761 of 926,116 on the main thread in 120 s) and no back-off sleep; Breath of the Wild outdoors at most 7 per thread in 150 s, no back-off sleep; Three Houses up to 95 per thread, Donkey Kong Country: Tropical Freeze about 1,000 on the main thread, neither with a back-off sleep from them; Kirby at most 1; Celeste, BALL x PIT, Bayonetta and Ghost Trick none. Their frame rates matched `main` in runs that kept the window's focus (a run whose window loses focus to another app drops to about 30 fps, on `main` as well).

## Events and notifications

### Creating an event with one handle left

- **Symptom:** creating an event stops the process with `FATAL handle table full` or faults in the host if allocation fails.
- **Cause:** a kernel event needs two handles. SVC 0x45 assumed the event allocation succeeded and used a fatal allocation for each handle, even when only one slot remained.
- **Fix:** `event_handles` in `hle_thread.c` gives the game both ends together. It releases a lone slot before unlocking and returns `OutOfHandles` (0xd201) or `OutOfResource` (0xce01) if the event itself could not be allocated.
- **Check:** `t_thread_close` leaves one free slot, then none, fails the allocation separately and checks that the next event can still be signalled, reset and closed.
### Two first requests for a service event lose its signal

- **Symptom:** two threads ask for the same notification event at startup. A later notification arrives but a wait on the returned event never finishes.
- **Cause:** both callers saw an empty slot before calling the SDK. Each created a kernel event. The second creation overwrote the guest's handles while the service signalled the first binding.
- **Fix:** `hle_bind_system_event` reserves the address under the binding lock and releases the lock for the SDK call. Other callers for that address wait for publication. Unrelated creation and close can still proceed.
- **Check:** `t_system_event` overlaps the first two requests, closes an earlier event and binds another. One signal must satisfy a zero-timeout wait on the guest's actual read handle. Closing it must leave no extra binding.

### A delayed service notification wakes a different waiter

- **Symptom:** a controller or sound device change, network request, audio buffer release or Opus completion wakes an unrelated service after the game reuses event storage.
- **Cause:** the producer saved the address and looked for a live event there when it had work to report. Destruction closes the original handle. A later event at that address has a different lifetime even if its handle number also matches.
- **Fix:** `hle_hid.c`, `hle_audren.c`, `hle_nifm.c`, `hle_audio.c` and `hle_codec.c` keep the binding ID from registration. The kernel checks that ID at signal time. A completed buffer or packet remains available to its owner.
- **Check:** `t_hid`, `t_audren_service`, `t_nifm`, `t_audio_spsc` and `t_opus_hw` replace the event before delivery. `t_system_event` covers handle reuse through the kernel.

### Service-event producers follow the binding lifetime

- **Symptom:** a host helper thread aborts when signalling a destroyed `SystemEvent`; repeated `vi::GetDisplayVsyncEvent` calls double the event's tick rate. Rapid replacement can abort with `too many vsync events`, or a retired vsync worker can signal another service's event at reused storage.
- **Cause:** lazy binding calls the SDK's `CreateSystemEvent`, which requires a guest thread. Checking only the guest address also mistakes a replacement binding for the original event, even if its kernel handle number is checked: both can be reused before the next tick. An eight-slot worker table counts destroyed events until their workers next run.
- **Fix:** `hle_signal_system_event` retains lazy binding on guest threads; host threads skip an unbound event and log once. Each service-event binding gets a monotonically increasing identity. `hle_signal_system_event_binding` matches that identity and signals under the same lock as `CloseHandle`, so a stale producer cannot signal a replacement. The vi registry keeps one worker per binding identity in an allocated list; a worker whose binding closed removes only its own entry and exits. A new vi binding at reused storage gets its own worker, while repeated requests for a live binding share the existing one.
- **Found on:** synthetic host regression cases in [`t_system_event.c`](../../runtime/tests/t_system_event.c), using real binding and event SVCs with worker startup held until after destruction and handle reuse; no game failure is claimed.
- **Check:** duplicate vi registration, nine rapid replacements before the first tick, storage and handle reuse by a different service, vi rebinding at reused storage, host signalling after destruction, and guest lazy binding. The capacity and unrelated-service cases fail on the original PR #202 and pass with lifetime identities and the allocated registry.

### One auto-clear event shared by a pool's workers

- **Symptom:** the main thread waits forever on a job's done event at boot while every worker sleeps, two of them on one event (`main+0x1426c` waiting on `Job::m_doneEvent`).
- **Cause:** the engine puts a job in worker k's private queue but signals one shared SDK auto-clear event. Its condition wake chooses by priority, then FIFO; it has no target-worker identity. The wrong worker checks only its own queue and sleeps again. This is a guest assumption about waiter order, exposed by host timing. Host `pick` / `wseq` agrees with Atmosphère's [condition-tree comparator](https://github.com/Atmosphere-NX/Atmosphere/blob/master/libraries/libmesosphere/include/mesosphere/kern_k_thread.hpp) and [`Signal`](https://github.com/Atmosphere-NX/Atmosphere/blob/master/libraries/libmesosphere/source/kern_k_condition_variable.cpp), including the historic 0.19.0 implementation. This describes the SDK's condition-based auto-clear event; kernel readable events instead notify all synchronization waiters. Game offsets and observations belong in its note.
- **Fix:** the game's own wait wrapper (`main+0x12500`, `{event, pending}`) signals the event once more when it takes a nonzero pending word after waking, and nothing set it: a build cut makes the signal set it first (its `patches.py`), so a worker woken in another's place passes the wake on; 6 of 6 runs boot.
- **Found on:** [FINAL FANTASY TACTICS - The Ivalice Chronicles](../../titles/010038B015560000/README.md).
- **Check:** `t_preempt` checks priority/FIFO selection and mutex reacquisition through real condition SVCs.
- **Note:** an unconditional `StartThread` child-entry handshake changed the timing but did not eliminate the hang and is not a kernel guarantee. The separate [same-core start handoff](#starting-a-higher-priority-thread-on-the-callers-core) applies only when priority and affinity require it.

### The oe notification event and its queue

- **Symptom:** abort in `os::WaitSystemEvent` under `oe::PopNotificationMessage` (The Legend of Zelda: Link's Awakening); one guest thread at about 1000 ms/s, the phone hot, CPU energy 5–7 W (Monster Hunter Rise's `MessageSuperviseThread`, priority 32, in the `[nvn] threads` lines).
- **Cause:** the host keeps the notifications in a queue of its own. The blocking pop waits on the system event `oe::Initialize` would have created, and the host's `Initialize` is a no-op. Monster Hunter Rise's thread waits on `oe::GetNotificationMessageEvent()` with `os::WaitAny`, which does not clear an event, then pops notifications until the queue is empty. The host only ever signalled its notification event, so after the first focus change it stayed set and the loop never blocked again.
- **Fix:** the host now implements the blocking pop on its notification queue (a condition variable, then the `TryPop` path), and the event follows the queue as the am service's does: set while a notification is queued, cleared when the last one is popped (`hle_oe.c` `mq_ev_sync`, `hle_clear_system_event`).
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md) (SDK 8.2.0, the blocking pop); [Monster Hunter Rise](../../titles/0100B04011742000/README.md) (the event).
- **Check:** `DM_OE_SCRIPT=focus=2@5,focus=1@6` (the script also starts at the game's first `GetNotificationMessageEvent`, since such a game pops only once the event fires).

### Native HLE waits release the guest core

- **Symptom:** Paper Mario: The Thousand-Year Door 1.0.1 stays black before its first frame. The main thread stops at `main+0x32796c`, after starting `SYS_Notification`; the priority-28 notifier is in `oe::PopNotificationMessage`, while the priority-44 main thread waits for its same-core wake handoff.
- **Cause:** the notification HLE blocks in a host `pthread_cond_wait`, outside the guest kernel's wait bookkeeping. The notifier remains classified as runnable and retains its inherited handoff, so its lower-priority waker cannot continue even though the notifier has no work.
- **Fix:** `dm_thread_native_wait` marks the blocked native-wait interval under the scheduler lock and drops the inherited handoff. `PopNotificationMessage` enters that state while holding the queue mutex, waits, and restores runnable state after reacquiring the mutex. Ordinary native execution is still runnable.
- **Found on:** [Paper Mario: The Thousand-Year Door](../../titles/0100ECD018EBE000/README.md#startup).
- **Check:** the original PR #291 reproducer on upstream `1402ded2` blocks until its watchdog exits with code 99. `make -C runtime/tests GAME=0100ECD018EBE000 notify-scheduler` now uses real `CreateThread`, `StartThread`, wait-for-exit and close SVCs; only the assembly transition to a guest stack is replaced by a C test entry. The original notification HLE strands `StartThread` until the watchdog exits with code 99. The fixed HLE passes 100 runs in each scheduling mode, including a wake without a queued message, runnable-state restoration and delivery of focus notification 15.

### File system calls are service requests

- **Symptom:** every save slot shows NO DATA and `Play Time 0 mins`, right after "Save was successful" and with a save imported from elsewhere, though the files are there and a commit is logged. Reopening the save screen reads no save file (`DM_FS=1`). The terms of service come back at every boot, since the system data save is refused too.
- **Cause:** a game's worker that sets a flag after `StartThread` returns and clears it as its last act relies on Horizon's order. Digimon Story Cyber Sleuth's save manager (`main+0x16cdf0` and its neighbours) sets its busy byte after the thread call, and its priority-38 worker on the priority-44 main thread's core clears it at its end. On Horizon the worker preempts main, its first file system call blocks in `svcSendSyncRequest` until fsp-srv replies, and main sets the byte meanwhile. The host answered in the worker's own thread, and the [same-core handoff](#same-core-wake-handoffs) held main until the worker exited, so main's store came last, on every run, and the byte stayed set. Later starters refused to run, and their callers, which ignore that, read the last status left behind: "no file", shown as NO DATA.
- **Fix:** the file system hooks call `dm_thread_service_request` first (`hle_fs.c`, `hle_thread.c`). The caller leaves any handoff it belongs to, as it would by blocking. Leaving is not enough for a started thread, whose remaining calls can end in microseconds, before its starter's 50 µs poll sees it. So the first request of a thread whose `StartThread` holds its caller also waits until that caller is back in guest code, then 200 µs for a service round trip. The wait is bounded at 5 ms, since the starter may be waiting for a peer that needs this thread.
- **Note:** on Horizon too this order comes from the time a request takes, not from a guarantee; the 200 µs is a model of that, so a starter stopped by the host for longer than that at this exact point would lose the race as before. Only file system calls are service requests here so far; another HLE that stands for a blocking request would call the same function when a game shows it needs that. Waking (not starting) a thread gets the release but no wait, so a reading thread woken for every request does not pay 200 µs each time.
- **Check:** `make -C runtime/tests GAME=<id> preempt` (`service_request_start`): with no request the starter is held to the worker's end and the flag stays set, as the game saw it; with one or two, in both scheduling modes, the worker sees the flag and clears it. On the game: a save, reopening the screen, loading and saving again, twelve overwrites in a row, a restart.
- **Found on:** [Digimon Story Cyber Sleuth: Complete Edition](../../titles/010014E00DB56000/README.md#saves) ([issue #769](https://github.com/seedds/nxnative/issues/769)).

### Workers queue behind a shared mutex

- **Symptom:** long frames while the GPU is idle, and the frame's threads wait in ArbitrateLock on a mutex the workers hand back and forth.
- **Cause:** every handoff that finds the mutex taken sleeps the thread on the host and needs a host wake-up when the owner releases it, even when the owner holds it for only microseconds.
- **Fix:** general, behind `DM_LOCK_SPIN` (off by default; `hle_thread.c` ArbitrateLock, SVC `0x1A`, the same path for Switch 1 and Switch 2 games). With `=<µs>` the caller polls the mutex word outside the scheduler lock while the owner runs, revalidates the owner under the lock, and queues as before when the time runs out; a retry within 1 ms after a spin joins the ordinary queue. `=0` only logs the `[lockspin]` counters (sleeps, spins, spin hits, time spent spinning) every ten seconds. Compare `=0` with `=50` on the same walk.
- **Open:** not yet measured on a Switch 2 game; costs CPU time while it spins.
