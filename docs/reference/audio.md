# Audio

The audio renderer (`runtime/media/hle_audren.c`), AudioOut, audio devices and codecs. Each entry: symptom, cause, fix, the games it was found on. The [symptom index](../agents/symptoms.md) lists every symptom.

## Audio renderer

### Running the SDK's own renderer on the CPU

Check whether the SDK carries the renderer: list the `sdk` module's exports for `nn::audio::server::` and `nn::audio::dsp::CommandListProcessor`. If they are there ([Super Mario Bros. Wonder](../../titles/010015100B514000/README.md), SDK 16), do not write a mixer:

- switch a copy of `AudioRendererParameter` to rendering device = CPU (+0x2c = 1) and execution mode = manual (+0x30 = 1) in `GetAudioRendererWorkBufferSize` and both `OpenAudioRenderer` overloads;
- call the SDK originals (`guest_sym` returns the module's own code even for a forced symbol);
- drive `ExecuteAudioRendererRendering` from a guest thread (`dm_guest_thread_spawn`).

The open then goes through `CreateAudioRendererManagerByDfc`; no IPC.
For a replaced DSP renderer the size query keeps the service's work-buffer contract; a larger local CPU representation is a backend cost. See [A sound engine's heap too small for its renderer and players](#a-sound-engines-heap-too-small-for-its-renderer-and-players).

SDK 1.3.1 ships the audio IPC client alone. LEGO City Undercover queried its work-buffer size at boot and received `0xe15` when service resolution refused `audren:u`. The size, open and close hooks check for a renderer execution method. A client-only SDK receives its original parameters and sends its requests over IPC. A client can also open `audren:u` through the host HIPC service manager. A size query uses the service budget above. Only opening a renderer allocates voices, opens stereo AudioOut and starts a thread.

The service accepts the fixed REV1–REV4 update layout at 32 or 48 kHz. Its CPU mixer decodes interleaved PCM16 and mono DSP-ADPCM, applies the voice pitch, volume and two biquads, routes channels through submix matrices and buffer-mixer effects, and downmixes device sinks to stereo. Each 5 ms frame advances the wave queue and signals the renderer event. Unsupported active effects report a behavior error and disabled status. Splitters, circular sinks and other sample formats return an audio error. Performance status reports zero bytes. An invalid update leaves the previous mix playing. The host test `make -C runtime/tests GAME=<id> audren-service` exercises the IPC, mixer and output queue.

### An audio work-size query refused by the mixer

- **Symptom:** the client calls `Break` with `0x40299` while sizing a renderer, before it has opened one.
- **Cause:** `audren:u` applied the mixer's REV1–REV4 layout and splitter restrictions to `GetAudioRendererWorkBufferSize`. The service budget calculation already handles later revisions and splitter tables.
- **Fix:** decode the IPC parameters and compute the budget independently of opening a renderer. Keep the revision and mode checks for the actual open. The failure line identifies which operation refused the parameters.
- **Check:** `t_audren_service` sends the measured sizes from `t_audren_work` through IPC for both client widths. A query allocates no renderer. A later open can still return unsupported for a layout the mixer cannot process.

### Sample addresses inside a 32-bit renderer update

- **Symptom:** a 32-bit game runs silently. The renderer opens and accepts the empty update, then returns `0x5499` when the first voice supplies a wave.
- **Cause:** HIPC translates the addresses of the input and output buffers. Inside the input, the pool, wave, ADPCM coefficient and context addresses and the auxiliary effect rings are still offsets in the game's 4 GiB window. The checked copy needs host addresses. It refused the first wave and the renderer kept its previous mix.
- **Fix:** keep the fixed-width records and compare sample ranges with their pools in the client's address space. Check the whole range before converting the address. Convert the rings in the renderer's private copy before its thread uses them.
- **Check:** `t_audren_service` runs the same PCM, ADPCM, auxiliary ring, event and AudioOut checks through sessions and domains for both client widths. It also rejects high bits and a range crossing the end of the window.

### Work memory for the renderer service

- **Symptom:** `audren:u` opens a renderer with a closed transfer memory handle, or its client can lend the same work pages again while the renderer still owns them.
- **Cause:** the manager checked the requested size and the number of HIPC copy handles. It never looked up the transfer memory or held a reference to it.
- **Fix:** read the copy handles after the optional process ID. Acquire the transfer memory by handle and check the requested size against its extent. Return the kernel invalid handle result before writing a CMIF reply on a failed copy. Release the reference on an unsuccessful open, an undeliverable reply or the last close.
- **Check:** `t_audren_service` covers closed handles, an overreported size, event exhaustion, an unwritable reply, closing the client's handle and then closing the renderer through a duplicate session or a domain.

### SDK 8's longer `AudioRendererParameter`

- **Symptom:** abort with Result 0x499 in `audio::GetAudioRendererWorkBufferSize`.
- **Cause:** SDK 8's `AudioRendererParameter` is one word longer than SDK 16's: its revision sits at +0x38. The host copies the game's parameter before switching it to CPU rendering with manual execution, and copied only 0x38 bytes, so `CheckValidRevision` read garbage.
- **Fix:** it copies 0x40 now.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md) (SDK 8.2.0).

### A renderer opened without an event

- **Symptom:** the game is silent; only the game's updates render (catch-up frames that nothing plays). The log has `audren: OpenAudioRenderer (no event)` and no `render thread started`.
- **Cause:** the game opens the renderer with `OpenAudioRenderer(handle, parameter, work, size)`, the form with no system event, and paces its own updates, but the renderer must still run every 5 ms. The host used to start its render thread only for the form with an event.
- **Fix:** both forms go through one open that starts the thread (`hle_audren.c` `ar_open`).
- **Found on:** [Balatro](../../titles/0100CD801CE5E000/README.md) (SDK 18.3.2, LÖVE's OpenAL Soft; one boot).

### A game with more than one renderer

- **Symptom:** `[RED] audren: a second renderer (the host drives only one)` with different parameters from the first open, and that renderer's sound is never heard; later, `catch-up renders so far` in the thousands (7,625 in 6 minutes), about 10% of the first renderer's frames.
- **Cause:** a game may open several renderers, as on Horizon. The host kept one set of globals: the second renderer got no render thread, but `AudioRenderSystem::Update` is one hook for all of them, so each update of the second renderer found nothing rendered since the last, rendered a catch-up frame of the second renderer and queued it in the first one's output, in place of a frame of its own. With the wait before a catch-up frame (`DM_AUDREN_WAIT`) such an update also waited for a render of the first renderer.
- **Fix:** `hle_audren.c` keeps each renderer's state in `ar_t`, up to four at once (`AR_MAX`): its render thread with its own clock pacing, its output, the PCM blocks the output plays from, its lock and renderer event (a catch-up queue with its lock and condition until 2026-12-07), its update and render counts, and its upsampler history. Two renderers play through two outputs, which the sound card mixes. An SDK call that names only the `AudioRenderSystem` finds its renderer by `ar_of_sys`. `CloseAudioRenderer` joins that renderer's thread and frees its slot after the SDK's close. One lock (the recursive render lock) still serializes all rendering, since the header layout is decided once, from the first list, by trying each layout in turn; a frame takes about 0.02 ms. The thread dump prints one `audren: renderer N` line per renderer. Upstream's catch-up renders went from 7,625 to 0 or 1 in a run.
- **The blocks are each renderer's own:** AudioOut queues a block's pointer and copies its samples when the sound card asks (`h_au_Append`, `pull` in `hle_audio.c`). Blocks kept in `render_main`'s statics would be filled by every render thread: a block queued for one output is rewritten by the other renderer's thread before it plays (one renderer's waveform on the other, single 5 ms frames between silences; nxnative issue #1336). The slots are static and `CloseAudioRenderer` joins the render thread before a slot is reused, so a block outlives its output.
- **Check:** `runtime/tests/t_audren_layout.c` checks the lookup, the upsampler's separate history and that one renderer's queued blocks keep their samples while the other renders; `t_audren_work.c` opens two renderers at once and closes them one by one.
- **Found on:** Mario & Luigi: Brothership (`01006D0017F7A000`, SDK 12.3.2, upstream): one renderer at 48 kHz, which sounds during the movie, and Unreal's mixer at 32 kHz. Crash Team Racing Nitro-Fueled (`0100F9F00C696000`) opens one at 32 kHz at boot and one at 48 kHz when its intro starts (a fork). Ported from a fork, its hand port of upstream nxnative 18b435ac38 and a334797d12 onto this tree's clock pacing and catch-up queue; not run on a device with this tree.

### The SDK's open with an event calls the open without one (`t_in_open`)

- **Symptom:** `audren: OpenAudioRenderer` logged twice right after the first open, with the same work buffer and "original device 1 mode 1", and a second render thread (the second log line used to be `[RED] audren: a second renderer`, which now means [more than one renderer](#a-game-with-more-than-one-renderer)).
- **Cause:** not a second renderer: SDK 17.5.3's `OpenAudioRenderer` with an event opens it by calling the form without one through the PLT (`sdk+0x1e489c`), which the loader binds to the host's hook since that form has one ([A renderer opened without an event](#a-renderer-opened-without-an-event)), so `ar_open` ran twice for one renderer. The inner call started the render thread before the outer one had created the event, and the outer call took the renderer for a second one.
- **Fix:** a thread-local flag (`t_in_open`) hands the inner call straight to the SDK with the host's CPU / manual copy of the parameter, and only the outer call starts the thread (`hle_audren.c`).
- **Found on:** [ROMANCE OF THE THREE KINGDOMS 8 REMAKE](../../titles/0100C2A01A730000/README.md) (SDK 17.5.3).

### The renderer event as the service gives it: a kernel event

- **Symptom:** the frame loop stops for good as a level loads while audio keeps rendering. The main thread waits in `os::WaitSystemEvent` under `CAudioMemoryPool::Shutdown`, and a sound thread of higher priority waits on the same condition variable.
- **Cause:** with the DSP service (device 0, what the game asks for) `OpenAudioRenderer` attaches the service's renderer event, a kernel readable event (`AttachReadableHandleToSystemEvent`, auto-clear). With CPU rendering and manual execution, which the host switches to ([Running the SDK's own renderer on the CPU](#running-the-sdks-own-renderer-on-the-cpu)), it creates a local one instead (`CreateSystemEvent(event, AutoClear, false)`, SDK 4: `sdk+0x190b6c`). Signalling a local auto-clear event wakes one waiter, the one of highest priority. A kernel event wakes every waiter, and each one tries `ResetSignal`. Donkey Kong Country: Tropical Freeze waits on the event from two threads: its sound thread (priority 29, `main+0x971e8`) every frame, and the main thread while it detaches an audio memory pool (`main+0x6fa8c`: `RequestDetachMemoryPool`, then wait and update until `IsMemoryPoolAttached` is false). The sound thread took every wake, and the main thread never woke again.
- **Fix:** when the game opened the renderer for the service, the host replaces the SDK's local event with an inter-process auto-clear one (`DestroySystemEvent`, then `hle_bind_system_event(event, 1)` in `ar_open`), and the game's event waits on a copy of its read end. That event is the renderer's own, not the game's ([The renderer event belongs to the renderer, not the game](#the-renderer-event-belongs-to-the-renderer-not-the-game)). The SDK's renderer signals through `os::SignalSystemEvent`, which handles either kind. A game that opens a CPU renderer itself keeps the SDK's local event.
- **Found on:** [Donkey Kong Country: Tropical Freeze](../../titles/0100C1F0051B6000/README.md) (SDK 4.4.0): the first level's load after the intro cinematic.

### The renderer event belongs to the renderer, not the game

- **Symptom:** the game exits with 42 on its first rendered audio frame: `Break#1 reason=0` in `os::SignalSystemEvent`, called from the public `ExecuteAudioRendererRendering` on the host's render thread (`render_main`).
- **Cause:** with the DSP service (what the game asks for), no SDK's `OpenAudioRenderer` keeps a pointer to the game's `SystemEventType`. It stores NULL in the handle's event slot and attaches the service's readable handle to the object, so the game may destroy the object or reuse its memory once the open returns. The slot is `handle[1]` in SDKs 3, 5 and 12 (SDK 3 `sdk+0x17e004`, SDK 12 `sdk+0x4d2b4`) and `*handle[1]` in SDK 18. The CPU / manual open the host switches to ([Running the SDK's own renderer on the CPU](#running-the-sdks-own-renderer-on-the-cpu)) stores the object in that slot instead (SDK 3 `sdk+0x17dffc`, SDK 12 `sdk+0x4d274`), and `ExecuteAudioRendererRendering` signals it after every render. LEGO Star Wars: The Skywalker Saga passes an event on its stack, and Little Nightmares reuses the object's memory. The first render found a state byte (+0x28) that was no longer the event's, and the SDK aborted.
- **Fix:** `ar_open` gives the SDK's open an event of the renderer's own (`g_rev` in `hle_audren.c`, alive until `CloseAudioRenderer`, which destroys it), whatever slot the SDK keeps it in. The game's object gets a copy of that kernel event's read end (`hle_dup_readable_handle`), attached as managed and auto-clear, as the service's copied handle is. The renderer never touches the game's object again. The host's binding no longer sits at the game's address either, where a later service event at the same storage would have found it (`hle_bind_system_event` returns early for an address it already holds). Tests: `t_audren_work` (the game's event is overwritten after the open, including the SDK 3 to 12 slot) and `t_system_event` (the copied read end).
- **Found on:** LEGO Star Wars: The Skywalker Saga (`010042D00D900000`, 1.10.0, SDK 12.3.6; issue #632), Little Nightmares (`01002FC00412C000`, 1.0.4, SDK 3.5.1; PR #804), both from provisional profiles. DRAGON BALL FighterZ (`0100A250097F0000`, SDK 4.5.0; issue #771) aborts at the same place, and SDK 5.4's open and `ExecuteAudioRendererRendering` are the same code as SDK 3's and 12's. None of the three is here: the fix awaits their reporters' runs.

### The renderer's update lock (`update_lock`)

- **Symptom:** none of its own; command generation races the game's `Update` on SDKs whose lock is not at SDK 16's offset.
- **Cause:** `AudioRenderSystem::Update` holds a mutex in `AudioRenderSystem`; `GenerateCommand` does not take it, so the host does (the auto-mode system thread does the same in `SendCommandToDsp`). Which mutex depends on the SDK: `nn::os::LockMutex(MutexType *)` at +0x1d0 in SDK 4.4 and at +0x1d8 in 6.4–8.2, `SdkMutexType::Lock` at +0x1d8 in 10.4–11.4, +0x1f0 in 13.3–16.2 and +0x1f8 in 17.5 (the `sdk` builds of 24 games on hand), inlined in 19 and 20 (+0x2d0, the Span layout: [SDK 20's `AudioRenderSystem` layout](#sdk-20s-audiorendersystem-layout)). The host took SDK 16's for every SDK before 20, which wrote a lock word into another field and excluded nothing.
- **Fix:** `update_lock` in `hle_audren.c` reads it off the SDK's own `Update`: the register the prologue adds the offset to and moves into x0 before its first `bl`, whose PLT slot must hold `LockMutex` or `SdkMutexType::Lock`; anything else keeps SDK 16's.
- **Found on:** [Mario Kart 8 Deluxe](../../titles/0100152000022000/README.md) (4.4), the first game it was plainly wrong for.
- **Check:** checked with sound on [Big Brain Academy: Brain vs. Brain](../../titles/0100620012D6E000/README.md) (11.4, +0x1d8), [DRAGON QUEST XI S](../../titles/01006C300E9F0000/README.md) (7.3, `MutexType` +0x1d8) and [Super Mario Odyssey](../../titles/0100000000010000/README.md) (7.3, which is silent for its first minute with either lock).

### No `SdkMutexType` in SDK 3

- **Symptom:** `FATAL audren: missing SDK symbol _ZN2nn2os12SdkMutexType4LockEv` right after the renderer's render thread starts.
- **Cause:** the render path looked up `SdkMutexType::Lock` / `Unlock` before reading which lock the SDK's `Update` takes ([The renderer's update lock](#the-renderers-update-lock-update_lock)); SDK 3.5.1's `sdk` has no `SdkMutexType` and takes `nn::os::LockMutex` at +0x1f8.
- **Fix:** `render_once` looks up the `SdkMutexType` functions only when `update_lock` does not find `LockMutex` (`hle_audren.c`).
- **Found on:** [OCTOPATH TRAVELER](../../titles/010057D006492000/README.md) (SDK 3.5.1), the first SDK 3 game through the audio renderer (Bayonetta 2's 3.6.0 plays through `AudioOut`).

### Where the `AudioRenderSystem` sits in `AudioRendererImpl`

- **Symptom:** the sound is choppy: about two of every three 5 ms blocks are silent (a `DM_AUDIO_DUMP`), with no underruns. The log's `catch-up renders so far` grows by one for each rendered frame (2000 of every 2000), and every update logs `no frame rendered before update N`.
- **Cause:** the host's takeover of `AudioRendererImpl::ExecuteAudioRendererRendering` found the `AudioRenderSystem` at a fixed `+0x60`, where SDK 16 and 20 keep it. SDK 3.4 keeps it at `+0x50` (`add x19, x0, #0x50` in the prologue, `sdk+0x188a10`). With the wrong pointer, the execution mode and rendering device came from other fields, so each render on the 5 ms render thread failed with 0x40299 and played a silent block. Only the game's updates rendered: one catch-up frame each, at 60 Hz instead of 200.
- **Fix:** `impl_sys_off` in `hle_audren.c` reads the offset from the SDK's own function: the first `add xd, x0, #imm` before the first branch. If it finds none, it keeps `+0x60`. Every other `sdk` build on hand (18 games, SDK 4.5 to 21) reads `+0x60`.
- **Found on:** [SteamWorld Dig](../../titles/01009320084A4000/README.md) and [SteamWorld Dig 2](../../titles/0100CA9002322000/README.md) (both ship the same SDK 3.4.0 `sdk` build).
- **Check:** after the fix, the log has `audren: AudioRenderSystem at +0x50 in AudioRendererImpl`, a few dozen catch-up renders per 2000 frames, and a dump with no silent blocks once the music starts.

### The render thread's route through the public `ExecuteAudioRendererRendering` (SDK 20)

- **Symptom:** `CommandListProcessor::Process` crashes now and then (SIGSEGV under `render_main`, once at 60 s and once at 134 s in the shrine); every `RequestUpdate` renders a catch-up frame.
- **Cause:** the public `ExecuteAudioRendererRendering` (`sdk+0x221e90`) reaches `AudioRendererImpl::ExecuteAudioRendererRendering` (`sdk+0x22ca88`, `x0 += 0x60` and a jump through the PLT) through the vtable, so the host's takeover of the `Impl` function was never called. The SDK's own `AudioRenderSystem::ExecuteAudioRendererRendering` ran instead (no update lock), every `RequestUpdate` rendered a catch-up frame because the host's render counter never moved, and the two threads wrote the same command buffer.
- **Fix:** the host also takes over `AudioRenderSystem::ExecuteAudioRendererRendering`, the PLT target (`hle_audren.c`); catch-ups fell from one per update to 3 per run.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md) (SDK 20).
- **Note:** the same SDK's other `AudioRenderSystem` layout is in [SDK 20's `AudioRenderSystem` layout](#sdk-20s-audiorendersystem-layout).

### A renderer below 48 kHz with no upsampler on the CPU

- **Symptom:** SIGSEGV at address 0x18 in `UpsamplerManager::Allocate` on the render thread.
- **Cause:** a DeviceSink below 48 kHz is upsampled by the SDK's upsampler, and `AudioRenderSystem::SetUpRenderResourceSet` allocates the `UpsamplerManager` only for the DSP (`sdk+0x21eb6c`: rate 0x7d00 and rendering device +0x48 == 0); with the host's CPU rendering the manager pointer (`AudioRenderSystem+0x150`, the render context's +0x20) is null.
- **Fix:** the host answers `Allocate` on a null manager with no upsampler, so the generator skips the upsample command (`sdk+0x225b40`), and resamples the DeviceSink's stereo downmix 3:2 itself (a 16-tap windowed sinc in three phases, `up_3_2` in `hle_audren.c`), 240 samples per 5 ms frame for the 48 kHz output.
- **Found on:** [DRAGON QUEST VII Reimagined](../../titles/0100A9D01C446000/README.md): rate 32000, 160 samples per frame, `GenerateSinkCommands` `sdk+0x225a80`.
- **Note:** until then the output code assumed an upsampled buffer at 32 kHz that no game had produced.

### A sound engine's heap too small for its renderer and players

- **Symptom:** the main thread spins at start-up in a resource wait (a `YieldThread` loop, no crash), right after `OpenAudioRenderer`.
- **Cause:** the DSP service and an application's local SDK server use different command/state representations. The host forwarded the local CPU server's work-buffer requirement as the guest's DSP-service requirement. Larger local command structures could then exhaust a fixed sound heap that fits the service's budget. Changing only the device / execution fields in the local sizing routine does not reveal this difference: it still sizes the same compiled structures. The game note records the comparison against Horizon's actual sizing code and the resulting allocation failure.
- **Fix:** `ar_service_work_size` in `hle_audren.c` computes the Horizon service budget through renderer revision 15, with revision gates for graph/splitter storage, effect states, performance frames and command storage. A DSP caller receives that size. On open the host independently asks the SDK for its CPU/manual requirement and supplies a page-aligned, zeroed backend buffer if it exceeds the caller's capacity; a buffer below the declared service requirement is rejected. Both open forms share the allocation, including a nested no-event open. Failed opens free it; close joins the render thread, closes the SDK renderer, then frees it. Explicit CPU renderers keep their SDK contract. A sufficient caller buffer is reused; revisions beyond the verified service model retain the SDK size. No firmware is loaded or distributed at runtime, and no game's heap constants change.
- **Found on:** [Hyrule Warriors: Age of Calamity](../../titles/01002B00111A2000/README.md).
- **Check:** `make -C runtime/tests GAME=<id> audren-work` checks independently obtained Horizon sizing fixtures, both public parameter layouts, uninitialized padding, unsupported revisions, nested opens, undersized buffers, failure cleanup, caller-owned storage and close lifetime. The sizing implementation also matched 360 seeded parameter sets executed through Horizon's original machine code across REV1–REV15. The game note records the original-heap reproduction and audio check.

## Command lists by SDK

### Incomplete startup lists must not select the command layout

- **Symptom:** no sound after boot; `audren: no DeviceSink (ID 0x13) in the command list` and a malformed-command error persist even when later command lists are valid.
- **Cause:** the host's render thread can generate commands before the game's first `RequestUpdate`. Mario Kart 8 Deluxe's first list ended in a zeroed third command, so none of the supported header layouts could walk it. `capture` nevertheless latched the default layout and consumed the one-time sink scan. Later SDK 6 headers were read as SDK 8–20 headers, and SDK 4's DeviceSink was never found. Retrying only header detection still leaves the sink scan consumed.
- **Fix:** select the header only when the whole list walks in a supported layout. Until then, return a silent frame before the sink scan; the first valid list can select both the header and its sink. `t_audren_layout` reproduces the failure and checks stereo PCM for SDK 4, 6, 16 and 21, with valid-first, empty and incomplete startup lists and SDK 21's short first list.
- **Found on:** [Mario Kart 8 Deluxe](../../titles/0100152000022000/README.md) (SDK 4.4.0; [PR #331](https://github.com/seedds/nxnative/pull/331)).

### Malformed later command lists and bounded histogram logging

- **Symptom:** ASan reports a stack-buffer-overflow in `capture` while logging the first full command histogram; a malformed list can also consume sink discovery or return PCM before its invalid tail is checked.
- **Cause:** a short valid list selected the header layout without running the histogram. A later malformed list entered the histogram scan, which stopped at its first invalid command but still logged an uninitialized string or adopted a sink from the valid prefix. Separately, accumulating `snprintf`'s untruncated return value advanced the next write past the 512-byte string.
- **Fix:** validate the entire command list on every capture before histogram, sink discovery or PCM output. Keep discovery pending for rejected lists, initialize the histogram string, and stop appending at the last complete entry that fits.
- **Check:** `t_audren_layout` covers malformed first, middle and trailing commands after layout selection, recovery to valid stereo PCM for SDK 4/5/6/16/21, and 64,000 synthetic commands whose histogram exceeds the log buffer. ASan reproduced both the uninitialized-string read and the truncated-append write before the fix.
- **Found on:** synthetic command lists from the [issue #313 static-analysis audit](https://github.com/seedds/nxnative/issues/313#issuecomment-6543080671); no gameplay failure was attributed to these logging defects.

### The final mix is taken from the DeviceSink's mix buffers

- **Symptom:** the CPU processor drops the final mix.
- **Cause:** `dsp::SendCommandBuffer`, `dsp::Wait` and `dsp::Signal` are stubs in the application build, and DeviceSink (command 0x13) is a no-op in `CommandListProcessor::Process`.
- **Fix:** take the output after `Process` from the mix buffers the DeviceSink command names (layout in `hle_audren.c`).

### SDK 4: DeviceSink is command 0xf of 0x130 bytes

- **Symptom:** no sound: `[RED] audren: no DeviceSink (ID 0x10) in the command list, 0 commands of 0x148 bytes`.
- **Cause:** SDK 4's command list has SDK 6's header, but its DeviceSink (`CommandBuffer::GenerateDeviceSinkCommand`, `sdk+0x19e690`) is ID 0xf and 0x130 bytes: device name +0x14, upsample buffer +0x118, input count +0x120, input indices as bytes from +0x124.
- **Fix:** `capture` takes the one 0x130-byte command with 1 to 6 inputs when there is no 0x148-byte one (`g_sink4` in `hle_audren.c`).
- **Found on:** [Mario Kart 8 Deluxe](../../titles/0100152000022000/README.md) (4.0.0, SDK 4.4.0; one boot).
- **Note:** its `AudioRenderSystem::Update` (`sdk+0x19b77c`) locks an `nn::os::MutexType` at +0x1d0, not SDK 16's `SdkMutexType` at +0x1f0; see [The renderer's update lock (`update_lock`)](#the-renderers-update-lock-update_lock).

### SDK 6: the DSP command header layout

- **Symptom:** no sound; red `audren: command 1 in the command list is malformed (magic 0 size 0)`.
- **Cause:** SDK 6's DSP command header is +0x04 size (s16), +0x06 command ID (s16), +0x10 enabled, where SDK 8–20 have +0x04 enabled, +0x05 ID, +0x06 size (`CommandListProcessor::Process`, `sdk+0xaaa00`); its DeviceSink is ID 0x10.
- **Fix:** `capture` in `hle_audren.c` takes the layout whose walk finds the 0xcafebabe magic on every command of the first valid list; [incomplete startup lists](#incomplete-startup-lists-must-not-select-the-command-layout) leave detection open.
- **Found on:** [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md) (SDK 6.5.0).

### SDK 5: a startup list that walks in two layouts, and a 0x138-byte DeviceSink

- **Symptom:** no sound: `[RED] audren: no DeviceSink (ID 0x13) in the command list, 0 commands of 0x148 bytes` and `[RED] audren: command 2 in the command list is malformed (offset 0x3e, …)`, with `first-frame commands 13, by command ID:  0×2`.
- **Cause:** SDK 5.4.0's command list has SDK 6's header. Its first list holds two commands, the first of ID 0x14 and 0x14 bytes, so it walks in the SDK 8–20 layout as well (the ID read as the size), and that layout was taken because it is tried first. Its DeviceSink (`CommandBuffer::GenerateDeviceSinkCommand`, `sdk+0x233890`) is SDK 4's (ID 0xf, device name +0x14, upsample buffer +0x118, input count +0x120) but 0x138 bytes, with the input indices as s16 from +0x124.
- **Fix:** `capture` in `hle_audren.c` takes a header layout only from a list that walks in exactly one; a list that walks in none or in several is a silent frame. The sink scan takes the one 0x130-byte (s8 indices) or 0x138-byte (s16 indices, `g_sink5`) command with 1 to 6 inputs. `t_audren_layout` covers SDK 5 and Bastion's first list.
- **Found on:** [Bastion](../../titles/010038600B27E000/README.md) (1.0.0, SDK 5.4.0).

### Unaligned command headers during layout probing

- **Symptom:** UBSan reports a misaligned `uint32_t` load in `cmd_ok` while `t_audren_layout` probes SDK 4/6 lists (issue #409).
- **Cause:** interpreting the command ID as another layout's size can advance the candidate pointer off word alignment. Typed header loads then have undefined C behavior even though arm64 supports the machine load. A wrong size could also take the next header outside the generated list.
- **Fix:** `cmd_size`, `cmd_id` and the magic check decode multibyte wire fields with `memcpy`. `cmd_ok` verifies that the complete header and command fit before consuming them; malformed-command diagnostics do not dereference a rejected header. All supported SDK layouts use the same readers, with no game gate.
- **Check:** `t_audren_layout` checks deliberately unaligned headers, every truncated header/body length, invalid signed sizes and stereo PCM for SDK 4/6/16/21, including recovery from incomplete startup lists. The shipped SDK 6 processor reads the enabled byte at +0x10 before dispatching any command, confirming the 0x11-byte minimum used by the parser. Its UBSan alignment suppression was removed.
- **Found on:** the sanitizer audit's SDK 4/6 fixtures, representing [Mario Kart 8 Deluxe](../../titles/0100152000022000/README.md) and [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md); no game crash was attributed to this undefined load.

### SDK 8: command IDs numbered differently

- **Symptom:** no music and no sound effects, only the movies' sound (the log repeats `audren: first-frame commands …` every frame and never prints `DeviceSink inputs`).
- **Cause:** SDK 8 numbers the DSP commands differently: its command list goes 4×6, 7×24, 11×2, 16×1, 21×1 where SDK 20's goes 7×6, 11×24, 15×2, 20×1, 25×1, and the output command (DeviceSink, the same 0x148-byte layout with device name `MainAudioOut`, six inputs) is 0x10, not SDK 16's 0x13. The host never found it and played silence.
- **Fix:** when the expected ID is missing from the first full command list, `capture` in `hle_audren.c` now takes the one 0x148-byte command with 1 to 6 inputs as the sink and logs the ID it adopted.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md) (SDK 8.2.0).

### SDK 20's `AudioRenderSystem` layout

- **Cause:** in SDK 20 the getters the host used (`GetExecutionMode`, `GetRenderingDevice`, `GetCommandBufferWorkBufferSize`) are inlined away, `GenerateCommand` takes and returns a `Span<std::byte>` (the generated list comes back in x0 / x1), the device and mode are words at +0x48 / +0x4c, the command buffer is at +0xf8 / +0x100, and `UpdateImpl` locks the mutex at +0x2d0 instead of +0x1f0. The DeviceSink command became ID 0x14 (SDK 20 inserted a command before it) with the same layout.
- **Fix:** `render_once` picks the layout by whether the Span version of `GenerateCommand` exists (`hle_audren.c`).
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md).
- **Note:** the render thread's call takes another route in this SDK too: see [The render thread's route through the public `ExecuteAudioRendererRendering` (SDK 20)](#the-render-threads-route-through-the-public-executeaudiorendererrendering-sdk-20); the update lock at +0x2d0 is in [The renderer's update lock (`update_lock`)](#the-renderers-update-lock-update_lock).

### SDK 21 DSP command header without a magic

- **Symptom:** no sound; red `audren: command 0 in the command list is malformed (first word 0x181901 size 0)`.
- **Cause:** SDK 21's DSP command header has no magic: +0x00 enabled (bit 0), +0x01 command ID, +0x02 size (s16), +0x04 estimated time, +0x08 node ID (`CommandListProcessor::Process`, `sdk+0x24fd50`), and every command body moved 8 bytes forward. DeviceSink is still ID 0x14 but 0x140 bytes: input count +0x128, input indices +0x12c, upsample buffer +0x120 (written at `sdk+0x23a7b0`). `AudioRenderSystem` keeps SDK 20's offsets (update lock +0x2d0).
- **Fix:** `capture` (`hle_audren.c`) tries this layout when neither magic walk works, bounded by the generated list's length. Its first lists hold 4 commands or fewer, so the layout is now chosen on the first non-empty list.
- **Found on:** [Rhythm Heaven Groove](../../titles/0100D9F01D474000/README.md) (SDK 21.4.0, one boot).

## AudioOut and devices

### Audio route listeners survive a screen change

- **Symptom:** switching the output device after Android recreates the game screen can make the game close and reopen its streams more than once.
- **Cause:** the old screen could unregister its device callback before the background registration finished. Registration could then complete and see the old callback still in the field. The old screen cleared the field and lost the only reference it could use to unregister. Even a queued notification could reach the host after release.
- **Fix:** `GameAudio` transfers responsibility for unregistering to the screen once registration completes. If the screen has already gone, the registering thread removes its callback. The UI accepts device changes only for the current callback after its initial device list.
- **Check:** `test_android_audiofocus` finishes registration during release and delivers old notifications on either side of the initial list. The callback is removed exactly once and only a live screen notifies the host.

### Returning to a game during a phone call

- **Symptom:** the game stays silent after a call ends if another app took audio focus while the game was away and the player returned during the call.
- **Cause:** Android refuses the request while the call holds focus and sends no gain when it ends. Continuing the game clears the pause but leaves the host's audio interruption set.
- **Fix:** when focus is refused in a call, `GameAudio` uses the same audio mode listener as Play with other apps' sound. Hang-up clears the interruption without a new focus request. A later return that gets focus removes the listener.
- **Found on:** simulated Android callbacks in `test_android_audiofocus.py`. Sound on a real device still needs checking.

### Periodic diagnostics outside the audio callback

- **Symptom:** RealtimeSanitizer reports stdio locking in `au_render` at its 2,000-callback diagnostic boundary. A busy log writer can block that callback even when its PCM queue is full.
- **Cause:** `LOG` takes `stderr`'s stream lock and formats its message on the calling thread. The callback previously called it directly for its frame-count, queue-depth and underrun statistics.
- **Fix:** the callback publishes a bounded snapshot for the existing audio watchdog, which copies ready reports under the output-registry lock and writes them after unlocking. Its local copies own every log argument; a slow writer holds neither an output pointer nor the registry lock. The single-slot mailbox uses release/acquire ownership; a busy writer leaves the callback accumulating later windows instead of waiting or overwriting unread data. Reports retain the output ID, total callbacks, frame range, average queue depth and underrun/zero-padding counts, with the actual window length when several windows merge. The release-event notifier remains independent of diagnostics, so an event-driven game can keep refilling PCM while logging is blocked. Close stops the producer and takes any remaining snapshot under the same registry lock before freeing the output.
- **Found on:** the [synthetic real-time audio audit in issue #313](https://github.com/seedds/nxnative/issues/313#issuecomment-6523656102). No particular game's audible failure is attributed to this finding.
- **Check:** `t_audio_stats` calls the real callback with synthetic PCM and traps callback-thread stdio, including its stream lock. With the watchdog's writer deliberately blocked, each PCM buffer still triggers its guest release event and is refilled correctly; queued and merged reports preserve their fields. Close drains a second pending snapshot while the watchdog holds only a local copy, which it logs after the output was freed. Statistics alone cause no guest event. The fixture needs no sound device or game files.

### A played buffer signals the wrong event

- **Symptom:** another wait succeeds after the game has destroyed the release event of an AudioOut or OutputStream.
- **Cause:** the notifier sent each buffer completion to the current event at the address given to Open. A replacement could receive a queued signal.
- **Fix:** record the release event binding at Open and pass that ID to the notifier. Destruction invalidates the ID. The buffer is still returned normally.
- **Check:** `t_audio_spsc` replaces the binding between append and playback. It waits for the notifier to finish dispatching, then checks the signal count and reclaims the buffer.

### AudioOut release notification can sleep with pending work

- **Symptom:** PCM is consumed correctly and its buffer reaches the released queue, but the guest release event never arrives. The notifier is asleep with `notify_pending=1` and `notify_armed=0`.
- **Cause:** the notifier cleared `notify_armed` with a release-only store before checking `notify_pending`. A producer could publish pending work and see the old armed value, leaving the notifier to wake itself; without acquiring that producer's exchange, the notifier could read stale pending state and sleep. Apple-silicon code generated a store-release followed by acquire-PC loads, which permit this ordering.
- **Fix:** disarm with an acquire-release exchange. If the producer's armed exchange precedes it, the notifier acquires the pending publication. Otherwise the producer sees zero and posts, or finds the notifier already re-armed with its own semaphore post. No timeout, polling, callback logging or audio pacing changes are needed.
- **Found on:** shared CI's `t_audio_stats` ASan/UBSan fixture, reproduced locally without a sound device or game. This is a general AudioOut mechanism; no gameplay reproduction is claimed.
- **Check:** the existing blocked-diagnostics cases remain intact. The fixture also renders and individually reclaims 100,000 event-driven PCM buffers, so releases cannot be hidden by bulk notification coalescing. The old notifier naturally strands a release in this case; diagnostics distinguish event delivery, PCM contents and returned-buffer identity without retrying the failed wait.

### Stopping an AudioOut releases its pending buffers

- **Symptom:** FMOD waits for buffer release after stopping an AudioOut, hanging the game during a scene transition.
- **Cause:** the host stopped its backend but left unplayed and partially played buffers in the pending queue, so no callback could release them.
- **Fix:** after stopping a started backend, `out_release_pending` moves the pending buffers to the released queue in order, resets the partial-buffer position and signals the client's release event and the host waiter. Calling Stop on an already stopped output preserves buffers queued for its next Start.
- **Found on:** [Pokémon Brilliant Diamond](../../titles/0100000011D90000/README.md): reported on 1.0.0 in [PR #190](https://github.com/seedds/nxnative/pull/190); the 1.3.0 bring-up passed that transition before this fix.
- **Check:** `t_audio_spsc` covers a partially consumed buffer, queue wraparound, release notification, repeated Stop and buffers queued before Start, then runs its 100,000-buffer producer/consumer stress test.

### Stream construction before output publication

- **Symptom:** TSan reports `out_create` writing `a->stream` while `out_watchdog` reads it under `g_aos_lock` when a second real output opens (issue #410).
- **Cause:** `out_open_at` put the output into the lifecycle/watchdog registry before joining its stream construction helper. The registry lock did not order the helper's writes.
- **Fix:** construct and join while the output is private, then publish it under `g_aos_lock`. Suspend, resume, reset and watchdog readers only discover the completed output. Construction remains outside that lock because joining the helper can yield the guest core.
- **Check:** `t_audio` checks from inside the AAudio stand-in that the output under construction is absent from the registry. It also exercises output lifetimes and watchdog recovery under TSan.
- **Found on:** host unit tests; no particular game's failure was attributed to this race.

### Several outputs at once (`audio #N`)

- **Symptom:** combined numbers mislead: one fully fed output plus one fed by nobody look like "every other callback underruns, 2.0 blocks queued".
- **Cause:** a game may open several outputs. Engage opens one AudioOut from Wwise (`main+0x177d924`, no release event, the game polls); on the phone it opened a second one later. Unity's FMOD also has an output (`main+0x4aec0c` / `0x4aec4c`).
- **Fix:** the host logs each output as `audio #N`: the open with its call site, Start / Stop / Close (the first 32 per output), and the callback statistics normally every 2000 of that output's callbacks, through the [watchdog](#periodic-diagnostics-outside-the-audio-callback).
- **Found on:** [Fire Emblem Engage](../../titles/0100A6301214E000/README.md).

### Checking audio without listening

`DM_AUDIO_DUMP=file` writes the PCM the host plays (16-bit, 48 kHz, stereo). RMS per second, clipping share, spectral flatness (music ≈ 0.1–0.5, white noise ≈ 0.85) and the strongest FFT peaks (they should land on musical notes) tell real music from noise or silence.

### AudioOut volume kept per output

- **Symptom:** a null read at `sdk+0x1f2314` as the first movie starts (the title menu's background, right after the first press), in `nn::audio::SetAudioOutVolume`, called from `main+0x1c4fbc`.
- **Cause:** the call is on the AudioOut the game opens for the movie's AAC sound (`OpenDefaultAudioOut` without an event, `main+0x1c48c0`). The SDK's version calls the audout session's virtual method, and the host never made the session. The game sets the volume every frame while a movie plays.
- **Fix:** the host keeps the volume per output and scales the PCM16 it plays, saturating; `GetAudioOutVolume` reads it back (`hle_audio.c`).
- **Found on:** [STEINS;GATE RE:BOOT](../../titles/01008BC024FDE000/README.md) (SDK 20.5.17, M2's ADV engine; the one call it needed).

### AudioOut buffer count from the host queue

- **Symptom:** a null read in `audio::GetAudioOutBufferCount` on Wwise's sink wakeup thread (`sdk+0x1e7ed0`, from `main+0x30faae8`).
- **Cause:** after every release event Wwise asks how many buffers are still queued and marks the sink starved at 0; the SDK's version read the audout session the host never made.
- **Fix:** it answers from the host queue: appended and not yet played to the end (`hle_audio.c`).
- **Found on:** [Pokémon Legends: Z-A](../../titles/0100F43008C44000/README.md) (19.3.11; one boot).

### `FlushAudioOutBuffers`

- **Symptom:** a null read at `sdk+0x9a3e4` in `nn::audio::FlushAudioOutBuffers`, right after `StopAudioOut`.
- **Cause:** the SDK's version reads the audout session, which the host never made.
- **Fix:** the host takes the call (`hle_audio.c`, on the big host stack as Start and Stop are): on a playing output the consumer stops, the queued buffers (the one partly played included) go to the released queue in order with the release event, the consumer starts again as Start starts it, and the call answers true; on a stopped output it changes nothing and answers false, since Stop has already released what was queued before it ([Stopping an AudioOut releases its pending buffers](#stopping-an-audioout-releases-its-pending-buffers)) and buffers appended since belong to the next Start.
- **Found on:** Devil May Cry 3 Special Edition (SDK 8.2.0); no game note in this repository.
- **Check:** `t_audio` (`test_flush`): a flush before the first start, while playing (with and without buffers queued), and right after Stop.

### The app's volume (`DM_AUDIO_VOLUME`)

- **Control:** Settings › Volume (every game and the UI sounds), Game settings › Volume (a game's own) and the in-game panel's General slider (live, kept as the game's own), 0 to 100 % in 5 % steps (`AppVolume.java`). The game's start passes `DM_AUDIO_VOLUME=<percent>` below 100; the panel calls `nxhost_audio_volume(gain)`.
- **Path:** `hle_audio.c` multiplies each output's own volume (`SetAudioOutVolume`) by it in `pull_x`, so it reaches the game's AudioOuts and the audio renderer's output alike; `GetAudioOutVolume` still reads the game's own value. At 0 the outputs play silence at the same pace, so buffers are released as before.
- **Check:** `t_audio` (`test_app_volume`), `PanelJvmTest`.

### A change of output device wakes another waiter

- **Symptom:** a dock or undock signals an unrelated event after the game destroys its output notification.
- **Cause:** the audio device service saved the address of a SystemEvent. A new event in the same storage received the previous event's device changes.
- **Fix:** keep the binding ID from acquisition. Signalling that ID after destruction has no effect.
- **Check:** `t_audren_service` switches modes before and after replacing both the output event and the SDK 7 switch event.

### Audio device output volume and names

- **Symptom:** an abort in `sm::Initialize` under `audio::GetAudioDeviceOutputVolume` (the game thread, `main+0xee8edc`).
- **Fix:** the volume `SetAudioDeviceOutputVolume` sets is now kept and read back (`hle_audren.c`). `audio::GetAudioOutName` is hooked too.
- **Found on:** [DRAGON QUEST VII Reimagined](../../titles/0100A9D01C446000/README.md) (SDK 19.3.1, Unreal Engine 4.27: `GetAudioDeviceOutputVolume`); [13 Sentinels: Aegis Rim](../../titles/01003FC01670C000/README.md) (SDK 11: `GetAudioOutName`).
- **Note:** older SDKs name some device calls differently (`ListAudioDeviceName` / `GetActiveAudioDeviceName`, `OpenDefaultAudioOut` in SDK 12; [Older SDK names for the same calls](services.md#older-sdk-names-for-the-same-calls)), and [Super Mario Odyssey](../../titles/0100000000010000/README.md) (SDK 7) aborted in `audio::AcquireAudioDeviceSwitchNotification` ([SDK calls that open a system service through sm](services.md#sdk-calls-that-open-a-system-service-through-sm)).

### No audio input devices

- **Symptom:** SDL3's audio driver lists the input devices (AudioIn) when its audio starts. `[RED] sf: the game connects to service audren:u itself`, then `nn::diag abort: Result 0xe15` under `audio::AcquireAudioDeviceNotificationForInput` (`sdk+0x5633c`).
- **Cause:** the host has no microphone. The input device-change notification goes through the audio device service, like the output one the host answers.
- **Fix:** `ListAudioIns` reports none, both opens fail, and the calls that need an open AudioIn answer without touching the game's object (`hle_audio.c`). `AcquireAudioDeviceNotificationForInput` binds an event that is never signaled and returns 0x499 when acquired again, as the SDK does with a flag of its own (SDK 13.3.0 `sdk+0x56300`: `+0x851`, the output's `+0x852`; `hle_audren.c`).
- **Found on:** [Absolum](../../titles/0100A83022A22000/README.md) (SDK 18.3.2, FNA on .NET NativeAOT with SDL3; one boot each); [Portal 2](../../titles/0100ABD01785C000/README.md) (SDK 13.3.0: its audio thread at start, `main+0x19f37c`).

### `OpenAudioOut` without a release event (SDK 22)

- **Symptom:** `game called nn::diag abort: Result 0xe15, call site sdk+0x1f8704`, i.e. inside `nn::audio::CreateAudioOutManagerByHipc+0xb4`, before any audio device opened.
- **Cause:** SDK 22 calls **`nn::audio::OpenAudioOut(AudioOut*, const char*, const AudioOutParameter&)`** (`sdk+0x1f7914`, `nn::audio::OpenAudioOut(AudioOut*, const char*, const AudioOutParameter&)`'s failure path) — the overload without the `SystemEvent` the host implemented (`_ZN2nn5audio12OpenAudioOutEPNS0_8AudioOutEPKcRKNS0_17AudioOutParameterEPNS_2os11SystemEventE`). With no hook the SDK's own IPC path ran and the audout service is not there.
- **Fix:** `hle_audio.c` gained the 4-argument hook, which opens through the same `out_open_at` and leaves the release event NULL (`out_open_at(g, NULL, name, param, __builtin_return_address(0))`), so the output polls its released buffers. The log then reads `OpenAudioOut … , no release event (the game polls)`.
- **Found on:** [Well Dweller](../../titles/0100217023F6C000/README.md) (SDK 22.2.0); the game's first `AudioOut` is the "DeviceOut" form, the second its 48 kHz music output.

### Two opens for the last AudioOut slot

- **Symptom:** opening an output ends the process with `more than 8 AudioOuts open at once`.
- **Cause:** two opens could see the same free slot, both start their workers and both publish a guest object. The second then had no slot to put its output in.
- **Fix:** reserve the slot under the registry lock before setup. Keep the unfinished output private until the helper returns. An overlapping open with no room gets ResultOutOfResource.
- **Check:** `t_audio.c` starts a second open during the last output's event binding, checks the result and object map, then closes and reuses the slot.

### Output channel counts beyond the device capacity

- **Symptom:** a wide output can corrupt the silent sink's stack as playback starts or the device disconnects.
- **Cause:** the output advertised any positive channel count. At 96 kHz, five milliseconds of nine-channel PCM16 take 8,640 bytes. The sink held 7,696 bytes and the resampler could process eight channels. The stream interface also narrowed the count to 16 bits before opening its AudioOut.
- **Fix:** use the resampler's channel limit for the sink, feeder, format query and both opens. Refuse wider outputs with InvalidChannelCount before allocating a stream or narrowing the count. AudioOut still takes zero as the stereo default.
- **Check:** `t_audio` opens eight channels and refuses nine at the maximum rate. `t_output_stream` checks both the query and the open, including a count that would narrow to two.

### AudioOut at another rate than 48 kHz

- **Symptom:** `AudioOut sample rate 44100 not supported`, and the game ends at boot.
- **Cause:** games on early SDKs open their output at their own rate; the host took 48 kHz only.
- **Fix:** 8 to 96 kHz open (`hle_audio.c`). The queue plays at the game's rate; the existing resampler or the device converts on Android, and the silent sink keeps the rate's pace.
- **Check:** `t_output_stream` (44.1 kHz on the silent sink).
- **Found on:** Mega Man Legacy Collection (SDK 3.7), from a player's report; not run here.

### The host's order of `AudioOutBuffer`'s fields

- **Symptom:** a game with its own resampler or mixer writes nothing and stays silent.
- **Cause:** the host kept data, buffer size and data size in the first 24 bytes. The SDK's struct has a next pointer in front (40 bytes in all), and accessors the host does not take over read it by the SDK's offsets: `GetAudioOutBufferBufferSize` returned the data size.
- **Fix:** the host's `gbuf` is the SDK's layout, checked at compile time (`hle_audio.c`, `hle_audren.c`).
- **Check:** `t_output_stream`, `t_audio`.
- **Found on:** players' reports; not run here.

### One release event for several played buffers

- **Symptom:** after a stall the sound stays one or more buffers late, or stops.
- **Cause:** the release event clears itself, and one signal can stand for several buffers. A game that takes one buffer per wait never catches up.
- **Fix:** taking a buffer back while others wait fires the event again (`hle_audio.c`). A stream that starts fires its event too, as all its room is free: eFootball Kick-Off! waits for it before its first write.
- **Check:** `t_output_stream`.
- **Found on:** eFootball Kick-Off! and others, from players' reports; not run here.

### Audio device and recording calls that reached the services

- **Symptom:** `[RED] sf: the game connects to service audin:u` or `auddmg:u itself`, then an abort.
- **Cause:** some forms were not taken over.
- **Fix:** recording: `OpenDefaultAudioIn` without an event fails, and the name, state, buffer count, `Contains` and `Flush` answer for an input that is not open. Output streams: `OpenOutputStream` without an event and flags, `GetOutputStreamFormat`, `ListVirtualOutputDevices` (one), `IsVirtualOutputDeviceStreamFormatSupported`. Devices: `AcquireAudioInputDeviceNotification`, and both `Release…DeviceNotification` calls, which destroy the event. `GetAudioOutPlayedSampleCount` counts the frames played (`hle_audio.c`, `hle_audren.c`).
- **Check:** `t_output_stream` for the streams and the count.
- **Found on:** players' reports; not run here.

### SDK 21's OutputStream on a virtual output device

- **Symptom:** `[RED] sf: the game connects to service auddmg:u itself, which the host does not serve`, then `game called nn::diag abort: Result 0xa99` under `nn::audio::GetDefaultVirtualOutputDevice` (`sdk+0x221520`, `audio::detail::GetVirtualOutputDeviceProperties`).
- **Cause:** SDK 21 has a second output interface beside AudioOut: `GetDefaultVirtualOutputDevice` names a virtual device, `OpenOutputStream` opens a stream on it with a `StreamFormat` {sample format, channels, sample rate} (5, float), a capacity in frames and, in one overload, a system event; the game writes a period at a time with `WriteOutputStream` once `GetOutputStreamFreeFrameCount` covers it, waiting on the event with a short timeout between writes. States as games read them: 0 not open (the SDK's own answer for a null stream), 1 stopped, 2 started: a game's close path stops a stream in state 2 and purges and closes one in state 1, so a wrong answer leaves it open for good. `GetOutputStreamStatistics` returns a 24-byte struct through x8. Every call reaches the service.
- **Fix:** `hle_audio.c` opens one AudioOut per stream, its release event the stream's: each write becomes a 16-bit interleaved block (float clamped and scaled), the free count is the capacity less the frames still queued, `Purge` drops the queued blocks, `SetOutputStreamGain` is the AudioOut's volume (no fade), `StartOutputStreams` starts several, and the statistics report nothing. Input streams answer as AudioIn does: no device, and an open fails. The default virtual device is `AudioVirtualOutput`, a name of the host's.
- **The frames are interleaved:** `WriteOutputStream` takes L, R, L, R, although the game's code that zeroes an unfilled tail (`main+0xad1684`) steps by a period per channel. Read as planar, each 10 ms block's first half played as left and its second half as right, each at half speed: all sound an octave low (voices very deep) with a jump at every block (crackling). In `DM_AUDIO_DUMP` that shows as a spectrum mirrored about 12 kHz (33-39 % of the energy above 20 kHz where 0.00 % belongs) and channels whose samples alternate between two signals (lag-1 autocorrelation 0.18, lag-2 0.99). `t_output_stream` checks the order.
- **A larger statistics result ends the game:** Star Fox keeps its 24 bytes at `sp` with its stack canary right behind them (`main+0xbce9b90`), so a 32-byte result ended in `__stack_chk_fail` on the audio thread (`CRASH sig=4`, `lr=main+0xbce9f98`).
- **Focus:** Star Fox closes its stream when its window loses focus and opens a new one when it regains it; 14 rounds went by with the sound intact.
- **Found on:** Xenoblade Chronicles 2, Nintendo Switch 2 Edition (`0400E95004038001`) (SDK 21.4.4, one or two 2-channel streams at 48 kHz, 10 ms periods, 40 ms capacity; the second when the active device is `AudioExternalOutput`); [Star Fox](../../titles/0400E88025B1A000/README.md) (Wwise 2024.1, SDK 21.4.4).

### OutputStream in other sample formats and rates

- **Symptom:** `[RED] OutputStream sample rate 44100: not supported (48 kHz only), the open fails`, or the same line for a sample format, then no sound; a crash in `audio::detail::OutputStreamImpl` when the game asks for a stream's gain, name or capacity.
- **Cause:** the host's streams took float and PCM16 at 48 kHz only, though its AudioOut already plays 8 to 96 kHz, and `GetOutputStreamGain`, `GetOutputStreamCapacityFrameCount`, `Get`/`SetOutputStreamName` and `StopOutputStreams` had no handler.
- **Fix:** `os_pcm16` in `hle_audio.c` converts every linear format (PCM8, 16, 24, 32, float), a stream plays at its own rate, and `IsVirtualOutputDeviceStreamFormatSupported` gives the same answer as the open. The five calls are answered.
- **Check:** `t_output_stream`.
- **Found on:** no game run: from comparing the SDK's calls with the host's (2026-12-22).

### Underruns on an output whose burst is longer than the game's queue (Android)

- **Symptom:** (Android) one of a game's outputs crackles at a steady frame rate; the output's statistics show about one underrun per callback (Octopath Traveler 0: 2,500 underruns per 2,000 callbacks on its six-channel output, 11 % of the stream zero-padded), while its other output, with longer blocks, has none.
- **Cause:** an AAudio stream that is not low latency calls back for a whole burst at once (960 frames, 20 ms on a Snapdragon 8 Gen 2 phone). A game that keeps about three small blocks queued (Octopath Traveler 0: 2.9 blocks of 5 ms) has less than that queued at the callback, although it keeps up with the sound card's pace.
- **Fix:** for such a stream a feeder thread takes the game's blocks at the pace the sound card plays them (looks every 1.5 ms) into a ring of downmixed frames holding one burst and 5 ms (`hle_audio.c` `aa_feeder`); the callback plays from the ring (`aa_take`) and comes up short only when the game itself has nothing queued. A low-latency stream (a burst under 10 ms) and the audio renderer's own output, which paces itself (Metroid Dread's cutscenes stalled behind the ring), are left as they were. `DM_AUDIO_FEED=0` / `1` turns the ring off / on for any stream.
- **Found on:** [Octopath Traveler 0](../../titles/01005270232F2000/README.md).
- **Check:** `make -C runtime/tests GAME=<id> audio-feed` (Linux; `t_audio_feed`: a six-channel output through the stereo callback, 50 underruns in 25 callbacks without the ring and none with it).

## Codecs

### Hardware Opus decoders built on the SDK's software decoders

- **Symptom:** an abort in `sm::Initialize` under the hardware Opus decoder's C interface; for the multi-stream one, under `nn::codec::GetHardwareOpusMultiStreamDecoderWorkBufferSize(int, int, int, int, int)` (at `nnMain`, CRI's Opus streams). An abort in `sf::hipc::InitializeHipcServiceResolution` under `codec::GetHardwareOpusDecoderWorkBufferSize(int, int)` (`main+0x31f8e8`, early in `nnMain`). A game that builds `HardwareOpusMultiStreamDecoder` with the imported constructor and then calls it through its vtable.
- **Cause:** the hardware decoders are a service. The `HardwareOpusMultiStreamDecoder` class's 12 vtable slots match the SDK's software `OpusMultiStreamDecoder` one by one. SDK 11 has a work buffer size form without the option argument; the host had only the three-argument one.
- **Fix** (`hle_codec.c`):
  - the classes: the constructor binds to the software class's, which builds the software decoder in place (0x38 of the 0x48 bytes), as for the single-stream `HardwareOpusDecoder`, and so do the members ([A hardware Opus class's members called directly](#a-hardware-opus-classs-members-called-directly)); `GetHardwareOpusMultiStreamDecoderWorkBufferSize` returns the software size. Both destructors are a bare `ret`.
  - the single-stream C interface (`GetHardwareOpusDecoderWorkBufferSize`, `InitializeHardwareOpusDecoder`, `DecodeOpusInterleavedWithHardware`, …) is forwarded to the `sdk`'s software `OpusDecoder` C interface with a host-held decoder state per game object.
  - the multi-stream C interface, including the SDK 12+ overload with an option argument, goes to the `sdk`'s software `OpusMultiStreamDecoder` C interface, with a host-held state per game object as for the single-stream decoder. `GetHardwareOpusMultiStreamDecoderProcessingTime` reports 0.
  - the two-argument `GetHardwareOpusDecoderWorkBufferSize` is hooked beside the three-argument one.
- **Found on:** [Hyrule Warriors: Age of Calamity](../../titles/01002B00111A2000/README.md) (SDK 9.6: only the `HardwareOpusMultiStreamDecoder` class and the four-argument size); [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md) (1.4.3, the single-stream C interface); [Big Brain Academy: Brain vs. Brain](../../titles/0100620012D6E000/README.md) (SDK 11.4.3, the two-argument size); [Unicorn Overlord](../../titles/010069401ADB8000/README.md) (SDK 16.2.4, the multi-stream C interface; one boot).

### A hardware Opus class's members called directly

- **Symptom:** an abort under `hwopus` (or a second, uninitialized decoder) in movie or audio setup, from a game that calls `nn::codec::HardwareOpusDecoder`'s members itself (`Initialize`, `GetWorkBufferSize`, `Finalize`, `DecodeInterleaved`, the destructors), not through `IOpusDecoder`'s vtable.
- **Cause:** the host took over only the constructor, which builds the SDK's software `OpusDecoder` in the object. Calls through the vtable then reach the software members, but a game that holds the decoder by value or by its own class calls the hardware members directly (the compiler devirtualizes them), and they ran on the software object: `Initialize`, `DecodeInterleaved` and `GetWorkBufferSize` went to the hardware C interface (a second decoder state beside the object), and `Finalize` and the getters read the hardware layout. The multi-stream class had only its constructor taken over the same way.
- **Fix:** every member of both classes, the constructors and destructors included, binds to the software class's member of the same signature: a guest alias (`HLE_FORCE_ALIAS`, `hle.h`), an entry in the forced take-over table that binds every reference to the loaded modules' definition of another name, with no host code and no restated signature (`loader.c` `force_lookup`). `C2` and `D2` bind to `C1` and `D1`; the constructor's option in `w1` has no software counterpart. A target no loaded module defines leaves the reference bound as before, with a `[RED] forced alias` line; an alias whose target the host itself takes over stops loading. Covered by `t_symbols`.
- **Found on:** Just Dance 2022 (`0100EA6014BB8000`, SDK 11.4.0) and Rayman Legends: Definitive Edition (`01005FF002E2A000`, SDK 1.3.1), neither in the games table; not run here.

### A hardware Opus class decoded through the C interface

- **Symptom:** `FATAL Opus decoder <addr> was not initialized by the host` in `DecodeOpusInterleavedWithHardware` when an Opus track plays, in a game that constructs and initializes `nn::codec::HardwareOpusDecoder` through the C++ class.
- **Cause:** the class's constructor and `Initialize` bind to the software class ([above](#a-hardware-opus-classs-members-called-directly)), which builds the software `OpusDecoderType` (or `OpusMultiStreamDecoderType`) in guest memory at `this + 0x08`, behind the vtable pointer, and registers nothing in `objmap`. Just Dance 2022 then passes that embedded decoder to the C decode function (`HardwareOpusDecoder::Initialize` at `main+0x843498`, then `DecodeOpusInterleavedWithHardware(this + 0x08)` at `main+0x843738`).
- **Fix:** when `objmap` holds no host state for the object, `opus_class_member` (`hle_codec.c`) reads the word at `hw - 8` through the kernel (`plat_mem_read`, so an object at the start of a mapping fails the check instead of faulting) and compares it with the software class's vtable (`_ZTVN2nn5codec11OpusDecoderE` or `_ZTVN2nn5codec22OpusMultiStreamDecoderE`, + 0x10). On a match the C hooks run the `sdk`'s software C functions on the game's object in place, and `Finalize` does not free it; the decoder statistics count only the C interface's own decoders. Decoders of the game's own libopus (a game module that exports it) keep their host state and are not looked up this way. Covered by `t_opus_hw`.
- **Found on:** Just Dance 2022 (`0100EA6014BB8000` v0, SDK 11.4.0), not in the games table; not run here.

### An Opus packet wakes an unrelated event

- **Symptom:** a waiter on a reused event wakes when a decoder manager completes a packet.
- **Cause:** Execute looked up the event at the manager's original address each time. Reusing its storage gave the new event the previous manager's completions.
- **Fix:** save the completion binding when initializing the manager. Execute signals only that binding.
- **Check:** `t_opus_hw` replaces the event between Enqueue and Execute, then retrieves the decoded PCM without signalling the replacement.

### SDK 21's hardware Opus decoder manager

- **Symptom:** `game called nn::diag abort: Result 0xe15` under `nn::codec::GetHardwareOpusDecoderManagerWorkBufferSize` (`sdk+0x323180`), the game's sound setup.
- **Cause:** SDK 21's asynchronous interface to the hardware decoder: a manager (`HardwareOpusDecoderManagerType`, with a system event, a decoder count and an I/O buffer count) owns decoders (`InitializeHardwareOpusDecoder` with a manager). The game enqueues one packet per call (`EnqueueOpusDataToHardwareOpusDecoder`, Nintendo's 8-byte header and the packet, as `DecodeOpusInterleaved` takes it; it expects all of it consumed), calls `ExecuteHardwareOpusDecoderDecoding` once per audio frame, dequeues finished frames (`DequeuePcmInterleavedDataFromHardwareOpusDecoder`) as many as the completed count, and reads the waiting / executing / completed counts and the free I/O buffers. It tells an initialized manager by the struct's first word.
- **Fix:** `hle_codec.c` keeps the manager in host state (its pointer in that first word) and decodes with the `sdk`'s software `OpusDecoder`: Enqueue queues the packet and takes an I/O buffer, Execute decodes every waiting packet on the caller's thread and signals the event, Dequeue hands back a frame and its buffer. So a request is never "executing". A packet the decoder refuses completes as 20 ms of silence, with a red line. `ResetHardwareOpusDecoder` and `FinalizeHardwareOpusDecoder` serve both interfaces.
- **Found on:** Xenoblade Chronicles 2, Nintendo Switch 2 Edition (`0400E95004038001`) (SDK 21.4.4: a mono manager of 128 decoders and 255 I/O buffers, a stereo one of 72 and 160, 48 kHz, 20 ms frames); [Star Fox](../../titles/0400E88025B1A000/README.md) (the same figures).

### The decoder manager's other counts

- **Symptom:** `CRASH sig=11` in `HardwareAudioCodecManager::UpdateProcessResult` under `codec::GetHardwareOpusDecoderManagerUsingIoBufferCount`, about two seconds after launch, as the sound engine starts decoding.
- **Cause:** only the free I/O buffer count was taken over. The SDK's other count getters followed the host's state pointer in the manager's first word as an object of their own.
- **Fix:** all six count getters (free, used and total, for I/O buffers and for decoders) answer from the host's manager (`hle_codec.c`).
- **Check:** `t_opus_hw`.
- **Found on:** Hogwarts Legacy's Switch 2 program (`04009570209F8000`, SDK 20.5.7), from a player's report; not run here.

### The multi-stream decoder's manager, and the format of a manager's decoder

- **Symptom:** an abort in the service connection under `nn::codec::GetHardwareOpusMultiStreamDecoderManagerWorkBufferSize`, as a game with surround Opus tracks sets up its sound; or `FATAL Opus decoder <addr> was not initialized by the host` when a game asks a manager's decoder for its sample rate or channel count.
- **Cause:** SDK 21's manager interface exists once for `HardwareOpusDecoder` and once for `HardwareOpusMultiStreamDecoder`, and only the first was taken over. `GetHardwareOpusDecoderSampleRate` and `GetHardwareOpusDecoderChannelCount` serve both C interfaces and looked only in the older one's map. The frame duration, the decoder's manager and the check whether a decoder fits a manager had no handler.
- **Fix:** `hle_codec.c`: the multi-stream calls share the manager's host state; a decoder with streams decodes with the `sdk`'s software `OpusMultiStreamDecoder`, and its frames have room for its channels. The format getters look for a manager's decoder first. A decoder fits a manager when the software decoder's size for it is no larger than for the manager's own format, as the SDK compares the service's sizes.
- **Check:** `t_opus_hw`.
- **Found on:** no game: a comparison of the SDK's exported calls with the ones taken over. Not run on a phone yet.

### `AudioOut` queries before the open and after the close

- **Symptom:** `FATAL AudioOut … was not created by the host` as a movie starts.
- **Cause:** MLB The Show 24's movie thread asks for the sample rate, channels and format while its sound thread is still opening the output. The SDK's getters only load the object's front.
- **Fix:** the getters read the object's front as the SDK's do (`hle_audio.c`), and `ContainsAudioOutBuffer`, which nothing answered, looks through the queued and the played buffers.
- **Check:** `t_audio`.
- **Found on:** MLB The Show 24, from a player's report; not run here.

### The older interface's Reset taken for a manager's decoder

- **Symptom:** a game whose sound streams are Opus is nearly silent (cutscene voices and music missing; button sounds remain), with a healthy output: `audren: rendered 12000 frames, 205 of them not silent` where the release before had about 10,000. No `[RED]` codec line.
- **Cause:** `ResetHardwareOpusDecoder` and `FinalizeHardwareOpusDecoder` serve both C interfaces, and the manager form (above) looked its decoder up in `objmap` first, taking any entry whose third word was not zero for one of its own. A decoder of the older interface has the software `OpusDecoderType` there, which the `sdk`'s `InitializeOpusDecoder` fills with the work buffer at +0 and +8 and its size at +0x10 (Ocarina of Time's `sdk+0x327750`). Read as a manager's decoder it had a "manager" (the work buffer), so Reset locked a mutex inside the game's libopus state and called `ResetOpusDecoder` on the work buffer: the decoder's state was overwritten and later frames decoded to silence. Finalize freed host memory at the work buffer's address.
- **Fix:** `hle_codec.c` lists a manager's decoders in a registry of their own, by the game's object; Reset and Finalize take the manager path only for a decoder found there. `objmap` holds only the older interface's states.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md) (imports only the older interface; v0.3.12 and v0.3.13, every driver).
- **Check:** `make -C runtime/tests GAME=<id> run` (`t_opus_hw`: Reset and Finalize of the older interface reach its software state and leave the work buffer alone); on a run log, the `not silent` count of the `audren: rendered` lines.

### A sound report with no line for the symptom

- **Symptom:** a player reports music missing, voices cut after half a second, a cutscene's sound over the previous one's, or a feedback-like distortion, and the log has no `[RED]` audio line; the one `audren: rendered 200 frames, 0 of them not silent` line of a 55 s run says nothing about the music.
- **Cause:** open (2026-11-16): these reports (OoT #309, #282, #324; Star Fox #238) could not be told apart in the logs of 0.3.24 and before, which kept only the renderer's frame counts every 12,000 frames (a minute), nothing about the Opus decoders, the movie decoders or the SDK 21 OutputStream.
- **Fix:** lines that always print, none per frame:
  - `audren: rendered N frames, M of them not silent (the last W: S not silent, peak P of 32767, at T s)` at 200 and 1000 frames and then every 3000 (15 s), so a short run has lines and a silent stretch shows as `S` 0. The digest lists the stretches that were silent from end to end.
  - `[codec] Opus at T s, the last 10 s: …` while any Opus decoder works: frames decoded, failures, all-zero frames, the loudest sample, packets enqueued and refused, the I/O buffers in use, resets, finalizes and inits. Frames decoded but all zero or peak 0 means the decoder gives silence; no frames decoded means the game does not feed it; refused packets or a full I/O pool means the host stops it.
  - `[codec] Opus decoder initialized|reset|finalized at T s (older|manager interface, N decoders alive)` for the first 32 of each.
  - `[codec] AV1|VP9|… decoder N at T s`, `started at`, `stopped or flushed at`, `finalized at`: a movie's start and end (a movie's sound is the game's own, not the host's: these times, the Opus lines and the renderer windows together show whether the first movie's sound stopped when the second began).
  - `audio #N OutputStream at T s, the last 5 s: W writes (F frames), R refused; the game asked for room Y times, none left on Z; P purges (Q frames dropped); starts, stops; queued now …` for SDK 21's stream (Star Fox): voice writes that stop show the game side, refusals and a full queue the host side.
- **Phone run (2026-11-16, 0.3.24's source plus these lines, system driver, new save, 176 s of the opening movies):** the lines print as described. Every movie decoded its sound with six older-interface Opus decoders (3,072 frames per 10 s, none failed, none all zero, peak 3,000 to 10,000), the renderer was not silent in any 15 s window, and each AV1 decoder was stopped, flushed and finalized before the next movie began, with no overlap or mute second movie. So #324 did not reproduce here, and no host fault shows in this path. The game never finalizes its Opus decoders (24 alive after four movies, 0 finalizes): the host keeps a 512-byte state for each, a small leak, not a cause.
- **Check:** Ask for a 60 s+ log in a music area; with `DM_AUDIO_DUMP=<file>` the output is also recorded (the check in [Checking audio without listening](#checking-audio-without-listening)).
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md) (#309 no music on Snapdragon 8 Elite Gen 5, #282 distortion on the Odin 3, #324 the second opening cutscene); [Star Fox](../../titles/0400E88025B1A000/README.md) (#238).

## Timing and catch-up

### At least one rendered frame between two updates

- **Symptom:** the light limiter crashed on a null state pointer (`ApplyLightLimiterEffect`, `sdk+0x228494` / `sdk+0x228614`).
- **Cause:** an effect's "needs init" parameter state (`LightLimiterInfo::Update`) is set only in the update where the game flags it new and is consumed by the next command generation; a second `RequestUpdate` before any render copies the game's value over it. On Horizon, `AudioRenderSystem::Update` clears the renderer's `SystemEvent` under its update lock before it returns success (SDK 16 `sdk+0x20c264`), so a signal from a frame rendered before the update is dropped and the game's next `WaitSystemEvent` blocks for a render of the updated state. The host opens the renderer as CPU + manual (`ar_open`): `ExecuteAudioRendererRendering` signals the renderer event the game waits on (`a->ev`), while the SDK's `Update` clears only its own internal event, which nothing signals in that mode. A frame rendered before an update (the render thread's first frame before the game's first update, or one rendered while the sound thread worked between its wait and its update) left a stale signal, the wait returned at once, and the second update came with no render in between.
- **Fix:** `h_ars_Update` (`hle_audren.c`) runs the SDK's `Update` holding the renderer's lock (`a->mu`, which `render_main` holds over its render and the SDK's signal) and, on success, clears `a->ev`: `hle_clear_system_event` for the bound kernel event (device 0), `nn::os::ClearSystemEvent` for an explicit CPU renderer's local event in auto mode. An explicit CPU + manual renderer's event is left to the game. Since 2026-12-07 this replaces the catch-up frame the hook used to render when nothing was rendered since the last update (and its queue and waits, [An update that waited for the catch-up queue](#an-update-that-waited-for-the-catch-up-queue)).
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md). Not run on a phone yet.
- **Check:** `t_audren_work` (the event an open records, cleared by a successful update and kept on a failed one or for a manual renderer; an update waiting for the renderer's lock counts as host work) and `t_audren_layout` (polling updates neither render nor block; an event-paced sound thread with a stale signal and a slow step between wait and update always has a render between two updates). `DM_AUDREN_TRACE=1` logs each of the first 200 updates with the number of frames rendered since the previous one.

### A sound driver that never waits on the renderer event

- **Symptom:** the sound runs about 50 times faster than the output; the loop runs 11,000 updates a second on one core.
- **Cause:** Square Enix's `SQEX::Sd::Driver::Core::CoreAudioOut` (its loop at `main+0x442c5c0`) appends a wave buffer, mixes the next block on the same thread, calls `RequestUpdate` and takes the next released buffer. It waits on the renderer event only when no buffer is released. With the former catch-up frames, every update there found no frame rendered since the last one and rendered one, which released the buffer just appended, so the loop never waited. When a full catch-up queue discarded the frame, the loop ran unchecked.
- **Fix:** updates no longer render (`hle_audren.c`, [At least one rendered frame between two updates](#at-least-one-rendered-frame-between-two-updates)): `RequestUpdate` releases no buffer early and clears the renderer event, so the driver waits on it and runs at the render thread's 5 ms, as on the console. Until 2026-12-07 an update with a full catch-up queue waited (at most 50 ms) for the render thread to play one queued frame, and a queued frame did not signal the renderer event: signalled, an ordinary game woke, updated with nothing rendered since and rendered the next catch-up frame, so every frame became one ([Big Brain Academy: Brain vs. Brain](../../titles/0100620012D6E000/README.md), about 38,000 catch-up renders instead of 37).
- **Found on:** [DRAGON QUEST XI S: Echoes of an Elusive Age – Definitive Edition](../../titles/01006C300E9F0000/README.md). Not run again since the catch-up frames were removed (`t_audren_layout` models an event-paced driver).
- **Check:** `audren: rendered N frames, M of them not silent` (every 15 s of a run since the line gained its window) shows whether a game's sound reaches the output.

### An update that waited for the catch-up queue

- **Symptom:** movies play at about half their rate (16 fps for a 29.97 fps Bink movie), frames of about 62 ms with the GPU at 0.4 ms and the CPU nearly idle; `catch-up renders so far` grows by about 1,800 per 2,000 renders while a movie plays.
- **Cause:** Bink's sound driver polls the renderer from the game's rendering thread, several times per movie frame: `RequestUpdateAudioRenderer`, then `GetReleasedWaveBuffer` (Batman: Arkham Asylum 1.0.1, `main+0x950a0`). Each poll found nothing rendered since the last, so `h_ars_Update` rendered a catch-up frame; with the 4-frame queue full it waited for the render thread to play one (about 5 ms, at most 50 ms), and before that it waited up to 15 ms for the render thread's next frame (`DM_AUDREN_WAIT`). The rendering thread stalled in those waits. On the console an update never renders or waits for a frame.
- **Fix:** `h_ars_Update` no longer renders or waits (`hle_audren.c`); the event clear in [At least one rendered frame between two updates](#at-least-one-rendered-frame-between-two-updates) takes the catch-up frames' place, and `render_main` renders every frame. The catch-up queue, its counts (`catch-up renders so far` in the `audren: render time` line, `catch-up` in the thread dump's `audren: renderer` line) and `DM_AUDREN_WAIT` are gone since 2026-12-07.
- **Found on:** Batman: Arkham Asylum (`0100E870163CA000`, 1.0.1, SDK 14.3.0; not in the games table). Not run with this tree.
- **Check:** `t_audren_layout` (twelve polling updates neither render nor block). On a run log, the `audren: render time` lines no longer carry a catch-up count.

### Sound that drags and crackles: frames rendered in the output's bursts (Android)

- **Symptom:** (Android) the sound drags and crackles under load; the log's `audren: render time mean … / max … ms … catch-up renders so far N` (a count logged until 2026-12-07) climbs (Fire Emblem: Three Houses: 550 catch-up frames per 2,000), and a recording shows many 5 ms blocks that are exact copies of the block 20 ms before.
- **Cause:** four, one behind the other. The render thread rendered when the output handed a block back; AAudio without a fast track hands back a 20 ms burst, four blocks at once, so the thread rendered four frames in 1.6 ms and then nothing for 18 ms: the renderer event fired in bursts and the game's updates between them rendered catch-up frames. Each catch-up frame ran the voices 5 ms ahead of the clock, so a game that streams through a voice's four 5 ms wave buffers and refills them by the clock reached buffers not refilled yet. The thread chose a frame and then waited for a catch-up render in progress, so two blocks could be queued out of order; and it copied the chosen frame after releasing the queue, so a catch-up render could overwrite it first (the block four before played again). And the thread ran at the same OS priority as every game thread.
- **Fix:** `hle_audren.c`: the render thread renders one frame per 5 ms by the clock (0.5 % fast, so the sound card stays the master; the cadence starts afresh after the output held it back), with 8 blocks in flight on Android; at Android's audio priority (nice −16). One recursive render lock covers the thread's choice, its render and the copy of the frame, and an update's catch-up render through its queuing. An update with nothing rendered since the one before first waits up to 15 ms for the render thread's next frame and renders a catch-up frame only when none came (`DM_AUDREN_WAIT=0`: no wait, as before). Since 2026-12-07 updates render no catch-up frames at all and do not wait ([An update that waited for the catch-up queue](#an-update-that-waited-for-the-catch-up-queue)); the render lock covers the render thread's render and the copy of its frame.
- **Found on:** [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md) (its music); [Animal Crossing: New Horizons](../../titles/01006F8002326000/README.md).
- **Check:** `t_audren_work`; on a run log, the render time in the `audren: render time` lines.

### The audio renderer stops for good: a wait for the render lock counted as running

- **Symptom:** the sound stops and a cutscene that runs by the audio clock freezes (Metroid Dread, at the game's 45,692nd render); the thread dump's `audren:` line shows the render count stopped while the updates go on.
- **Cause:** the render thread holds the render lock through the SDK's signal of the game's renderer event. The signal wakes the game's sound thread, a higher priority on the same core, and the same-core handoff (`hle_thread.c`) waits until that thread blocks. Its update then waited for the render lock for a catch-up render, a wait the host counted as running: neither side went on.
- **Fix:** the render lock is taken with `dm_host_mutex_lock`, and the update's waits for the render thread raise `dm_host_work`, so a guest thread waiting there counts as blocked (`hle_audren.c`). Updates no longer render or wait for the render thread; they take the renderer's own lock (`a->mu`, held by the render thread through its signal) with `dm_host_mutex_lock` the same way. `svc_thread_dump` prints the renderer's state (`dm_audren_dump`) and marks the host's own threads `(host-created)`.
- **Found on:** [Metroid Dread](../../titles/010093801237C000/README.md).
- **Check:** `t_audren_work` (a thread waiting for the render lock, and an update waiting for the renderer's lock, count as host work).

### A game that keeps its sound in step with its frames

- **Symptom:** short dropouts in cutscenes and heavy scenes, 85–115 ms of exact zeros every few seconds (every 0.5 s at 47 fps), each with a one-frame volume ramp down before and up after; the output has no underruns and every rendered frame sounds.
- **Cause:** the game's timeline counts frames, while its sound plays in real time. Below its frame rate (a panel slower than 60 Hz: the AYN Thor's measures 59.84 Hz; dropped frames) the timeline falls behind the sound, and the game resyncs: it sets the volume of a synced stream's voices to 0, pauses them (`nn::audio::SetVoicePlayState`) and starts them again about 70 ms later, each time the sound is about 100 ms ahead.
- **Fix:** the render thread plays the renderer's output at the game's pace (`audio_sync.c`; presented frames from the present thread over the game's frame rate, against real time, and the sound's lead), and the next render moves by the frames it gave out. By default (`DM_AUDIO_FOLLOW=1`) it follows within 1 % only, through a resampler (inaudible). Following in full (a WSOLA time-stretch, pitch kept, down to 0.5) is `DM_AUDIO_FOLLOW=2` only: turned on automatically for a game seen pausing and restarting a group of voices within 300 ms twice within 60 s while it ran slow, it slowed and stretched the sound under a frame rate cap below the game's own rate (Breath of the Wild, Tears of the Kingdom at a 30 to 45 fps cap), which makes a game do exactly that. That sign is now only logged once (`audio sync: the game paused and restarted its sound twice`). `DM_AUDIO_FOLLOW=0` off.
- **Found on:** [Super Mario Odyssey](../../titles/0100000000010000/README.md) 1.4.1 on the AYN Thor. Not run with this tree yet.
- **Check:** `t_audio_sync` (`make -C runtime/tests GAME=<id> audio-sync`: fixed tempos keep length and pitch with no clicks, a tempo of 1 is sample-exact, the default stays within 1 %); on the phone, with `DM_LOG=audio`, the `audio sync: game … of real time` lines give the pace, the lead and the tempo, and a `DM_AUDIO_DUMP` shows no runs of exact zeros inside the sound.

### Reading the input stream format

- **Symptom:** a game faults on the first load through the result of `GetInputStreamFormat`. The address contains the sample format and channel count.
- **Cause:** the caller expects a reference to `StreamFormat`. Returning the 12-byte structure by value puts its first two fields in x0 and the rate in w1. The caller then uses those fields as a pointer.
- **Fix:** return the address of the opened stream's format, as in `GetOutputStreamFormat`. An unopened stream has a constant default format with a stable address.
- **Check:** `t_audio` keeps a reference across a query on a second stream with another format and checks the default before opening and after closing.

### The Switch 2's built-in microphone, muted

- **Symptom:** abort at boot in SDK 22's audio input subsystem when listing virtual audio input devices; with an empty list, `game called nn::diag abort: Result 0` a few seconds after boot (Pikmin 4's Switch 2 program).
- **Cause:** `nn::audio::ListVirtualInputDevices` and the related calls reach `auddmg:u`. A Switch 2 always lists its built-in microphone, `RawAudioIn`; Pikmin 4 looks for that name, reads its properties and opens a 48 kHz stereo stream, and each failure is an abort.
- **Fix:** `hle_audio.c` lists `RawAudioIn` with its properties. Its streams open, start, stop and close like any other and never have a frame, as a muted microphone's; the host records nothing.
- **Open:** Ocarina of Time opened no stream while the list was empty and now can; it has not been run since.
- **Check:** `t_audio`.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md); Pikmin 4's Switch 2 program (SDK 21.4.1), from a player's report, not run here.
