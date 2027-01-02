# NVN objects

NVN object layouts, memory pools, command memory, queues, syncs and entry points (`runtime/nvn/hle_nvn.c`). Each entry: symptom, cause, fix, the games it was found on. The [symptom index](../agents/symptoms.md) lists every symptom.

## Object sizes

### Host records must fit the game's SDK object sizes

The game allocates NVN objects with the sizes of *its* SDK's headers, which shrank in newer SDKs. A host record larger than the game's allocation overwrites neighbouring memory (memory corruption):

- **Symptom:** heap corruption; a stack smash where a function returned to `0x100000000`; a crash in SHA-256 on the code address 0x16300.
- **Cause:**
  - `NVNtexture` is 0x80 bytes in SDK 16 (heap corruption: the old 0x88 record overwrote the next heap block's links).
  - `NVNtextureView` is 16 bytes in SDK 16 (stack smash: a 16-byte local next to the saved frame pointer; the function returned to `0x100000000`).
  - `NVNprogram` is smaller in Mario than the 0xC0 bytes in `nvn.h`: growing the host record from 112 to 168 bytes corrupted the next object (a crash in SHA-256 on the code address 0x16300).
- **Fix:** keep `prog_t` at 112 bytes; per-program host data goes in a side table (`prog_key`).
- **Found on:** SDK 16 games (`NVNtexture`, `NVNtextureView`); [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (`NVNprogram`).
- **Check:** check every host object against the new SDK: `_Static_assert(sizeof(host) <= N)` next to the struct, and when a crash returns to a nonsense address, look at the 0x100 bytes below `sp` in the crash report for a zeroed frame.

### A command list keeps the program it bound

- **Symptom:** (Android) SIGSEGV on the replay thread in `keys_hash`, from `prog_key` and `vka_prog_shaders`, minutes into play, right after `[RED] shader 0000000000000000 (program stage N) is not in the shader library`.
- **Cause:** the `BindProgram` record held the address of the game's program object. NVN reads that object only at the bind, so a game may finalize it and reuse its memory, or give it other shaders, right after. The replay runs up to a frame behind, and a list can be submitted again much later: it read the stages from the reused memory.
- **Fix:** every game. The 16-byte record names a copy the host keeps (`nvn_keys.h` `prog_copy`), one for each `SetShaders` of a program that is bound. The copy survives for the process lifetime because the game can resubmit recorded commands. When the program is replaced or finalized, the copy keeps a compact key table. A bind of an object without shaders is recorded as no program, with a `[RED]` line. A finalize still takes the program out of the queues' bindings, so the title screen of Fire Emblem Fortune's Weave stays as it was.
- The `[nvn] retained at frame` line counts copies and compact keys separately and gives their combined size. It also gives total dirty-page table bytes, including tables left for readers in the fault handler when a slot grows. Both figures are allocation sizes. Resident memory and allocator overhead can differ.
- **Found on:** Assassin's Creed Brotherhood, by 3decker-NX (8909cf097, aab69715c). No game here has crashed so.
- **Check:** `t_nvn` `program_copies`. Not run on a device.

### Dirty tile commands leave an old change map

- **Symptom:** A copy after `ComputeDirtyTileMap` or `ComputeDirtyTileMapEx` still sees the previous bytes. Consumers can skip changed tiles.
- **Cause:** Both entry points returned without recording any writes.
- **Fix:** `hle_nvntiles.c` records every tile as changed. The basic call packs 16 by 16 tiles into bits. Ex can also use one byte per tile. Aligned fills and short inline updates leave row and layer padding intact. The optional statistics block has no verified size, so the host reports it once and leaves it untouched.
- **Found on:** synthetic NVN command lists.
- **Check:** `t_nvn_tiles` copies the map after recording. For a 33 by 17 region with default tile sizes, expect two bytes of 0x07 in packed mode or six bytes of 0x01 in byte mode. Check the bytes around each row and layer and the final partial byte.

### Deferred buffer arrays change between submits

- **Symptom:** draws keep stale uniforms or write to a previous storage buffer after a command list is submitted again.
- **Cause:** Android lacked both deferred buffer array commands. The caller can update the descriptors after recording.
- **Fix:** read the entire array at replay, then update the affected uniform dirty bits or the storage stamp. Each 16-byte descriptor supplies a 64-bit address and a low 32-bit size. Portable captures save the resolved ranges in a private copy and relocate their addresses.
- **Found on:** synthetic Android command lists with mutable descriptor arrays.
- **Check:** run `test_deferred_ranges` in `test_vka_render_gates.py` and resubmit a nested list after changing the last uniform and storage slots. Verify the new color and storage writes, unaffected slots, and relocation of both arrays. A failed read must leave the previous bindings intact. Mesh look-ahead stops at these commands so its separate walks cannot observe different ranges.

### Deferred image and separate descriptor arrays follow replay pools

- **Symptom:** an image, texture or sampler array can be missing after a nested command list or resolve to the first pool with direct pool selection disabled.
- **Cause:** three deferred entry points had no Android handlers. The deferred texture reader copied local IDs into both halves of the handle, even when the low half needed host IDs.
- **Fix:** record caller-owned addresses in groups of up to 32 handles. Reload the low words during replay, preserve zero IDs and use the current texture and sampler pool bases for the recorded IDs. The local IDs remain available for subsequent pool changes. A pending host capture range can grow to include overlapping input while its start stays fixed.
- **Found on:** synthetic Android command lists with two descriptor pool pairs, repeated submissions and changing source arrays.
- **Check:** `test_deferred_handles` in `test_vka_render_gates.py` covers nonzero bases and partial reads. Compare separate texture, sampler and image results on both pool settings.

### NVN2 program builders share fields with inline accessors

- **Symptom:** a stage count, stage pointer or device set through one interface reads back incorrectly through the other.
- **Cause:** a compact host record put the device and shader list at different offsets from the inline fields.
- **Fix:** use offsets 8, 40 and 48 for the device, stage count and stage array. Reset the lists and scalar options while preserving the device, reserved bytes and padding. Borrow the arrays until initialization and capture ordinary shader stages through the shared path. Keep program writes within `prog_t`. The sample shading mode takes effect at draw time, see [Per-sample shading](#per-sample-shading-follows-the-program-then-the-shader-file). Active ray tracing modules and subroutine linkage require unsupported pipeline work, so initialization fails when either count is nonzero.
- **Found on:** synthetic Android NVN2 programs mixing direct field access with procedure calls. Other SDK layouts remain unverified.
- **Check:** `program_builder_state` in `runtime/vulkan/tests/t_nvn.c` covers byte guards, copied builders, unsupported lists and bad counts. Render from directly populated fields after changing the source controls and compare with the procedure path.

### Inlined SDK code writes into `NVNcommandBuffer` +0x10

The game may also write into an NVN object directly, without an NVN call, through code inlined from the SDK headers. Host records stored in place must leave those bytes alone (the same holds for recorded command memory: [Recorded commands patched in place by the game (`OP_BIND_TEX1`)](#recorded-commands-patched-in-place-by-the-game-op_bind_tex1)).

- **Symptom:** out-of-range vertices, NaN, a black band and flicker.
- **Cause:** Mario writes the byte 1 at `NVNcommandBuffer` +0x10 (`main+0x4da5c`, `main+0xb8dec`). In the host record it was the low byte of `end`. Each write shrank the game's 512-byte material setup blocks, so their recordings overflowed into host segments; `GetCommandMemoryUsed` (then `cur − begin`) returned 0, the game marked the setups empty and skipped calling them, and the draws ran with the previous draw's vertex buffers ([What `GetCommandMemoryUsed` counts](#what-getcommandmemoryused-counts)).
- **Fix:** `cmd_t` reserves the byte (`nvn_flag10` in `nvn_obj.h`).
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md).
- **Check:** to find such writes, put the field you suspect behind a guard value and log when it changes outside the host's own code.

### Guest ring allocators write `NVNbuffer` offset and size directly

- **Symptom:** a running game with sound draws a black screen; every uniform buffer returns the same initialized address, with its allocation offset reported as its size.
- **Cause:** an engine can retarget an initialized buffer with direct 64-bit stores to `NVNbuffer` +0x18 (offset) and +0x20 (size), then bind `nvnBufferGetAddress` and `nvnBufferGetSize`. The host previously stored offset at +0x10 and size at +0x18: the guest's offset overwrote the host's size while its address stayed unchanged.
- **Fix:** `buf_t` reserves the bytes before +0x18 and puts offset and size at the guest-written offsets, with compile-time assertions. Initialization and every buffer query use that record; CPU mapping still respects the pool's CPU-access flags. The record fits the existing 0x30-byte `NVNbuffer`; the builder layout and recorded command layouts are unchanged. No meaning is assigned to the reserved driver bytes.
- **Found on:** [LEGO Star Wars: The Skywalker Saga, issue #723](https://github.com/seedds/nxnative/issues/723), 1.10.0, SDK 12.3.6, main build `ec593a5f9552100a9fe95c4ca9e34873` (reporter's trace). This is a general object ABI correction; no game profile is needed.
- **Check:** `t_nvn.c` initializes a buffer through the public API, retargets it repeatedly with raw byte writes, and checks address, size, mapping, pool and offset queries, builder independence and neighbouring-object guards. It also retargets a CPU-inaccessible buffer. Validation uses synthetic memory only; the reported game's rendering has not been retested.

### Games hash a sampler's bytes from 8 on

A game may tell NVN objects apart by their bytes, without an NVN call. A host record stored in place must then keep all of its state in the bytes the game reads, and the same state must give the same bytes.

- **Symptom:** a game registers the same few sampler states into its sampler pool again and again: Super Mario Odyssey made 3,368 to 5,737 `nvnSamplerPoolRegisterSampler` calls for 168 distinct states in two runs of about 110 s from the regress route's save, against 168 for 168 after the fix. Each re-registration rewrites a pool ID that recorded draws may still use. Its picture on that route (frames 4,500 to 6,300) was the same either way, apart from the hint video's corner, which also varies between runs of one host.
- **Cause:** Odyssey's sampler cache (`main+0x980e20`, 1.4.1) keys its entries by a CRC-16 (reflected polynomial 0xA001, from 0; `main+0x96e400`) of bytes 8 to 0x5f of the `NVNsampler`, and in its hash mode finds an entry by that CRC alone (`main+0x93f730` over the entry's u16 at +0x62); only its other mode calls `nvnSamplerCompare`. `samp_t` held the min and mag filters and the S and T wrap modes at bytes 4 to 7, so samplers that differed only in them had one CRC: 151,626 of 276,480 initializations met a CRC another state already had (for example CRC 0xb911 for wrap modes 6/6, 6/1, 6/7 and 1/6). Which state an ID then held depended on the order the game met them.
- **Fix:** `samp_t` keeps every field from byte 8 on (`magic` and a zero word before it), and `nvnSamplerInitialize` writes every byte of the record (`nvn_obj.h`, `hle_nvn.c`). Bytes 0x30 to 0x5f, past the host record, are the game's own and are not written: the size of a real `NVNsampler` is not known for every SDK ([Host records must fit the game's SDK object sizes](#host-records-must-fit-the-games-sdk-object-sizes)).
- **Found on:** [Super Mario Odyssey](../../titles/0100000000010000/README.md); reported first by the S2Arm project on its copy of this layer. The builder already had its state from byte 8 on, after the device pointer.
- **Check:** `t_nvn.c` initializes samplers over memory with different old bytes and takes the game's CRC of bytes 8 on: equal states must give equal bytes, and a change of filter alone, or wrap alone, a different CRC (the old layout fails all three). Texture, view and state objects were not checked for the same kind of hashing.

### Sizes the hardware never reports as 0 (ZCull save area)

- **Symptom:** sprites broke apart in some runs only, depending on the allocation order; buffers overlapped.
- **Cause:** host answers that size the game's own allocations count too. A size the hardware never reports as 0 must not be 0 on the host, even where the host needs no memory: Cuphead (Unity 2017.4) allocates each depth target's ZCull save area from its NVN pool allocator, which gives a zero-size request the offset of a live block. Its map of allocations then lost that block, and freeing it later released a garbage-sized range.
- **Fix:** the host never reports a ZCull storage size of 0 (`hle_nvn.c` `zcull_size`).
- **Found on:** [Cuphead](../../titles/0100A5C00D162000/README.md). Found by tracking the allocator from observation gates (`OBS` in its `patches.py`) on its free-list push and after its map insert, checking at every event that each block allocated so far was still in the game's map.

### Acceleration structure sizes left unwritten (NVN2 ray tracing)

- **Symptom:** `[RED] NVN unimplemented function called: nvnDeviceCalculateAccelerationStructureMemoryRequirements`, then a memory pool of several GiB made at boot (`MapPhysicalMemory <addr>+0x100001000`, `[mem] alias region mapped` up by 4 GB at once). Later `MapPhysicalMemory … refused: … the application pool is full` and `game called nn::diag abort: Result 0` at an allocator's null check, as the game loads its first textures. On the Android replay the game's one buffer over all of that pool placed it whole as driver memory first ([Large pools placed whole for one buffer in them](memory.md#large-pools-placed-whole-for-one-buffer-in-them-android)), and on a 12 GB phone that stopped the whole phone before the abort could come.
- **Cause:** the call writes three 64-bit sizes (the structure's memory, its build scratch and its update scratch) to pointers the caller passes. As an unimplemented stub it wrote nothing, and Nintendo Switch 2 Welcome Tour's `nn::gfx` wrapper (`main+0x6130cc` in v262144) does not clear its result struct first: the game sized its ray tracing heap from what the stack held, on the phone 4 GiB + 4 KiB (`0x100001000`, a size of `0xffffffff` rounded up to a page, plus one). With the rest of its memory it no longer fitted in the 9 GB application pool.
- **Fix:** the call is implemented (`hle_nvn.c`, `NVN_NOPROTO`: `nvn.h` has no prototype for it) and writes 256 bytes for each size: small, aligned, and not 0 ([above](#sizes-the-hardware-never-reports-as-0-zcull-save-area)). Welcome Tour's placed pools at its first frames went from 4,382 to 700 MiB, and its mapped memory from past 9 GB to 6 GB.
- **Found on:** [Nintendo Switch 2 Welcome Tour](../../titles/040057C02159A000/README.md) v262144 on the AYN Thor: two whole-phone freezes, then the abort once the pool was no longer placed whole.

### Which games use ray tracing (NVN2)

- **Sign:** `[RED] [nvn] the game asks for ray tracing (device flags …)`, once at startup. NVN2 (SDK 21, read in Ocarina of Time's sdk) sets ray tracing up only for a device whose builder has flag `0x200`: it loads a library named `raytracing`, takes its table with `rtcGetExportTable`, and refuses the device if that fails. There is no answer a game could read as "this console has none".
- **State (current):** rays traced from ordinary compute shaders work behind `DM_VK_RAY=1` ([below](#rays-traced-from-compute-shaders-hit-nothing-nvn2-android)), proven with made-up scenes on a software driver only. `DispatchRays` does nothing and a program made of ray tracing modules is refused. Without the switch nothing is built and the rays of compute shaders hit nothing (`vka_spv_norays.c`): the rest of such a shader runs.
- **Build call, read from the driver:** `nvnCommandBufferBuildAccelerationStructures(cmd, count, infos, properties, property array)`. An info is 64 bytes: flags, operation, pointer to the inputs (64 bytes each) at 8, their count at 0x10, five 64-bit values from 0x18. A property is a 64-bit address and a 32-bit type, and structure i's result lies i elements further on.
- **Found on:** read statically; Ocarina of Time passes `0x20`, so it uses none. No game has printed the line yet.

### Rays traced from compute shaders hit nothing (NVN2, Android)

- **Symptom:** a Switch 2 game that asks for ray tracing (the line above) lacks its ray traced reflections, shadows or light. `[vk] shader … traces rays, and ray tracing is off (DM_VK_RAY) or not offered by the driver: they hit nothing`. Up to 2.0.5 the passes that trace them were left out whole, with everything else they draw.
- **Cause:** the console's shaders drive the ray tracing unit themselves (TTU instructions) through structures the driver builds in the game's memory, in NVIDIA's format.
- **Fix:** `DM_VK_RAY=1` (Settings > Advanced, off by default), on drivers with `VK_KHR_acceleration_structure` and `VK_KHR_ray_query`. The layouts and the instructions are after nxnative 319ec4b (MIT).
  - *Builds* (`vka_accel.c`, `OP_AS_BUILD`): the game's descriptors are copied at submit (`vka_as_note`). One compute program decodes every vertex and index format into the corners the game's shaders may read, and Vulkan builds from those. The Vulkan structure is the host's. The game's memory holds the header, the corners or the instances' transforms. `nvnDeviceCalculateAccelerationStructureMemoryRequirements` answers that size.
  - *Finding a structure:* the replay writes a link (device address, magic word, complement) at +0x60 of the game's instance structure. The shader reads it there (`InstEmitAmpereTtu.cs`), so there is no binding kind, no shader pack format change and no limit on structures. Memory without a link, or overwritten since, is a miss.
  - *Slots:* the addresses of a compute shader's bound structures are at `c0 + 0x900 + 8 * slot` (`vka_drv_fill_stage`).
- **Left out, each with one `[RED]` line:** boxes with shapes of the game's own, a primitive offset, unknown vertex formats, relocated structures (`nvnCommandBufferRelocateAccelerationStructure`), and compaction keeps the size. A frame capture refuses a frame with a build.
- **A game prepared before this:** its ray tracing shaders were refused then. Prepare it again to get them; other games are not affected.
- **Found on:** no game yet.
- **Check:** `runtime/tests/test_dmsh_ampere_ttu.py` (translation), and `t_vk_nvn rays` (`t_vk_nvn_rays.h`: indexed, half-float and transformed triangles, masks, copies, updates, unbuilt structures, triangles that ask) on a driver with ray queries, such as lavapipe.

## Memory pools

### Heaps cut from a pool at alignment relative to its GPU address

- **Symptom:** a null write as soon as the main thread starts recording a command buffer (13 Sentinels: a constructor at `main+0x2fa9a0` runs on `this = 0` when the prologue enters its first battle).
- **Cause:** the object came from one of the engine's ring heaps (`main+0x2d83ec`), and that heap had base 0. At startup the engine takes one GPU memory pool, sized as exactly the sum of three ring heaps, and cuts the heaps out at 64 KB alignment *relative to the pool's GPU address* (`main+0x30c118`). On the Switch a pool's GPU address is big-page aligned; the host's GPU address is the CPU address, and the storage came from the game's `malloc` rounded only to 4 KB. Up to 60 KB was lost at the front, the third heap (16 MB) did not fit, and the sub-allocator returned 0.
- **Fix:** the game's `malloc` is `nn::mem::StandardAllocator::Allocate(size)`; on this build the host first routed allocations of 64 KB or more to `Allocate(size, 0x10000)` (`hle_os.c`). The routing is now the profile key `alloc_big_align` (`hle_os.c` `h_mem_SAAllocate`), which [Unicorn Overlord](../../titles/010069401ADB8000/README.md) (the same engine) sets too. On Android every game gets the alignment without the key, and a heap that has no room for it gets the plain request (after [3decker-NX](https://github.com/3decker/3decker-NX)'s `sa_align.h`; host-tested only, `test_console_defaults.py`).
- **Found on:** [13 Sentinels: Aegis Rim](../../titles/01003FC01670C000/README.md). Probing the heap object at the allocation (`DM_PROBE=main:2bec60@x0+8`) showed the zero base directly.

### Virtual memory pools mapped onto one physical pool

- **Symptom:** a buffer is created with a null pool right after a scene change.
- **Cause:** NVN *virtual* memory pools (flag 0x200) have no storage until `nvnMemoryPoolMapVirtual` maps physical pool pages in; if the host returns failure, the game treats the pool as unusable.
- **Fix:** a virtual pool is aliased onto the physical pool named by `MapVirtual` when all requests share one base (`hle_nvn.c`): Mario maps its single 128 MB virtual pool onto one physical pool in one request, so the host aliases it. Other mappings (true sparse) were then unimplemented; they are now [sparse virtual pools](#sparse-virtual-pools-built-from-separate-physical-pools) (next entry).
- **Note:** a null-pool buffer even with virtual pools working means the game's own heap ran out ([A null-pool buffer from a game heap that ran out](memory.md#a-null-pool-buffer-from-a-game-heap-that-ran-out)).
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (all requests share one base).

### Android drops copies to a mapped virtual buffer

- **Symptom:** A storage buffer is unbound, a buffer copy reports a destination outside placed guest RAM, or a GPU indirect draw cannot use its argument range.
- **Cause:** Android records physical pages in the sparse pool's page table. The reserved address has no CPU alias, and looking it up directly misses even a fully mapped buffer.
- **Fix:** Record which pages a GPU buffer uses and place the backing when recording or mapping them. At replay, resolve each current mapping up to the first hole, nonconsecutive page, reservation end or Vulkan buffer boundary. A copy, fill or inline update can use several runs. A storage descriptor with a known length or an indirect argument range needs one run. Keep CPU reads separate.
- **Check:** `test_vka_sparse_buffers.py` covers unaligned page crossings, split copies, remapping and missing pages. It also checks placement of previously unmapped and remapped pages.
- **Found on:** [Monster Hunter Rise](../../titles/0100B04011742000/README.md). A host fixture reproduced the buffer diagnostics. The report does not establish the mapping of those addresses or the cause of the later device loss.

### A storage buffer of unknown length outside a live virtual pool

- **Symptom:** a shader loses a buffer binding. Reads can return zero and stores can miss their destination.
- **Cause:** replay found neither placed memory nor a usable sparse mapping for the address. A size of zero can mean the shader got a pointer from a uniform or push block. It can also come from a direct binding. An address can change owners between recording and replay.
- **Check:** the first unsized miss records the binding's source, register, byte offset, write flag and fallback. Compare the current pool range and placement state with the sparse page status at that address. A deferred pool tracked as shader code can have a valid pointer into it even when no recorded command requested placement.
- **Open:** this is a snapshot. An unowned address might have been released or might never have been a buffer address. The diagnostic reads host metadata only and does not try to place the pointer.

### A storage buffer that starts on an unmapped page

- **Symptom:** A shader reads zero or loses its stores in a mapped part of a virtual buffer when the binding starts in a hole.
- **Cause:** `ssbo_desc` asked for a sparse view only after finding a nonempty first physical run. A buffer address from a uniform can point before the first mapped page. NVN keeps the shader's byte offsets across holes.
- **Fix:** `nvn_sparse_leading_hole` finds the first backing inside the binding and its live reservation. `vka_storage_after_hole` uses the existing storage view at the original offset on devices with strict sparse buffer residency and aliasing. Only the first backed piece counts towards image write tracking, as for split buffers. A range with no backing, an unplaced first piece or a device without those features still reports the missing binding.
- **Check:** `runtime/tests/test_vka_sparse_buffers.py` covers explicit and unknown sizes, a changed mapping, a new recording fence and a missing view.

### Sparse virtual pools built from separate physical pools

- **Symptom:** `[RED] MapVirtual: non-contiguous mapping (true sparse) not implemented`.
- **Cause:** RE Engine's GPU heap is one 64 GB virtual pool built from separately allocated 4 MB physical pools, each mapped at a virtual offset of its own (45 at boot, over the first 180 MB). A virtual pool larger than the application pool cannot be one alias of a physical pool.
- **Fix:** such a pool gets an address range of its own at `MemoryPoolInitialize` (reserved, inaccessible, at most 64 GB). Mario's 128 MB pool, mapped whole onto one physical pool, keeps the alias.
- **Found on:** [Monster Hunter Rise](../../titles/0100B04011742000/README.md).

### Virtual pools of one texture each, mapped before and after the texture

- **Symptom:** `[RED] MapVirtual: non-contiguous mapping (true sparse) not implemented`, on small virtual pools; streamed textures black or missing (OCTOPATH TRAVELER's village ground and plants).
- **Cause:** Unreal Engine 4.18's NVN RHI gives each streamed texture a virtual pool of its own (0x20000 to 0x560000 bytes, flags 0x2a1), creates the texture in it before mapping anything, maps the mip tail from a 4 MB physical pool after writing its texels there on the CPU, and later maps the higher mips from other pages of that pool. Only pools larger than the application pool had [an address range of their own](#sparse-virtual-pools-built-from-separate-physical-pools); the others were aliased onto `physical − offset` at their first mapping, so the texture had no storage (its pool had none when it was created) and every later mapping at another base was refused.
- **Fix:** every virtual pool gets its reserved range at `MemoryPoolInitialize` (`vpool_reserve`; the sparse records are now one per pool, reached through `pool_t.vp`, without the old limit of 4). Its first mapping request decides: one that maps the whole pool from offset 0 keeps the alias (the range is given back; Mario's 128 MB pool), anything else makes the pool sparse, with the page table and the uploads through it ([next entry](#textures-read-through-a-4-kb-page-table-of-a-sparse-pool)).
- **Android:** If a texture captured the virtual address or a command recorded a buffer range before that first whole mapping, keep the reservation and read through the page table. A texture descriptor stores its own address. Releasing the range would leave that copy pointing at unmapped storage. A batch starting with a whole mapping can still unmap or replace pages. Check the remaining requests before publishing a direct address under the lock. A single whole mapping and redundant mappings of the same pages keep the fast path. Remapping a direct alias in a later call remains open. See `test_vka_sparse_buffers.py`.
- **Found on:** [OCTOPATH TRAVELER](../../titles/010057D006492000/README.md): 221 pools by the first village; the same route with the old alias left the ground, plants and props black.
- **Not checked:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (no game files on hand), whose pool should take the alias branch as before.

### The sparse tile layout of a texture

- **Symptom:** `[RED] NVN unimplemented function called: nvnTextureBuilderGetSparseTileLayout`, then an out-of-memory abort in Unreal's allocator (`Failed to allocate 1879113728 bytes from Standard Allocator`, on `DM_DBG=1`).
- **Cause:** the call fills `NVNtextureSparseTileLayout` {numTiledLevels, tile width, height and depth in texels, 16 reserved bytes}; Unreal Engine 4.18 sizes a sparse texture's mip tail as storage(all levels) − storage(numTiledLevels levels) and allocates it from its heap. Unimplemented, the count was stack garbage and the whole 1.75 GB texture counted as tail.
- **Fix:** `nvnTextureBuilderGetSparseTileLayout` and `nvnTextureGetSparseTileLayout` answer from the host's [sparse layout](rendering.md#sparse-textures-laid-out-in-64-kb-tiles) (`nvn_tex_sparse_tiles`: the levels at least one tile wide, high and deep).
- **Found on:** [OCTOPATH TRAVELER](../../titles/010057D006492000/README.md), at boot (`main+0x1f1a688`).

### Textures read through a 4 KB page table of a sparse pool

- **Cause:** the game's streamed textures (flag 0x20, packaged layout) live 32 GB into its virtual pool; it writes their tiles on the CPU into 4 MB physical pools and then maps them, with no GPU copy. NVN maps at 4 KB: the ASTC 6x6 textures' mip tail starts 0x81000 into the texture.
- **Fix:** every request also goes into a 4 KB page table (`vpt_*` in `nvn_sparse.c`: the physical page behind each virtual page and the generation of the request that set it). The replay reads a sparse pool's textures through it (`nvn_sparse_copy`, unmapped pages as 0) and uploads one again only when a mapping in its range changed or the CPU wrote a physical page behind it (`nvn_sparse_since`; the physical pools are dirty-tracked). Before that the untracked alias counted as written on every look: 32 textures, 18 MB, were uploaded again every frame, and those with unaliased tails came out magenta. Plain sampled textures in the pool go the same way: [Sampled textures in a sparse pool uploaded through the page table](#sampled-textures-in-a-sparse-pool-uploaded-through-the-page-table).
- **Found on:** [Monster Hunter Rise](../../titles/0100B04011742000/README.md).

### Sparse pool textures on the Vulkan replay read through the page table

- **Symptom:** Android: `CRASH sig=11` (`SEGV_ACCERR`, a read) on the Presentation Thread in `mem_any` ← `storage_mode` ← `img_first_use` ← `vka_tex_get` (`vka_tex.c`), at an address in a sparse virtual pool's reserved range, after `[RED] virtual pool …: aliasing physical pool pages is not yet on Android`.
- **Cause:** Android has no alias of physical pool pages in a virtual pool's range (`vpool_map` keeps the request in the [4 KB page table](#textures-read-through-a-4-kb-page-table-of-a-sparse-pool) only), so the range stays inaccessible memory. The Vulkan replay decided a new image's content by reading its storage at the texture's address (`mem_any`) and uploaded from there, as for any other pool.
- **Fix:** a texture of a sparse pool takes its content: a sampled one (not linear, compressible or an image) is gathered through the page table (`nvn_sparse_copy`, unmapped pages as 0), uploaded, and uploaded again when a mapping in its range or a physical page behind it changes (`nvn_sparse_since`, checked when the page table's generation or the dirty clock moves; `vka_img.vtrack`); the others start cleared. Nothing reads the reserved range itself.
- **Page checks:** Android checks for any backing when choosing an image level and staging upload bands. Waiting for the end of a contiguous run held the pool lock across as many as 16,384 page lookups for a 64 MiB level. `nvn_sparse_any` now resolves the live pool once and exits on the first mapped page. Full-coverage, write detection and protection checks still use their own stopping conditions.
- **Layer padding:** A sparse 2D array can have 336 KiB of level storage in each 384 KiB stride. Counting the remaining 48 KiB as texture data forced a coarser sampled view when only padding pages were missing. For non-3D sparse textures, Android stops at the end of the final block-linear level and uses the padded stride to locate the next layer. A page shared by texels and padding still counts. The sparse view test covers both cases.
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md), on the arm64 emulator, 2 s into its first frames.

### A finalized sparse pool read through a registered texture

- **Symptom:** Android: `CRASH sig=11` at a non-canonical address (`0x6db6db6db0ff0e`) in `vpool_at` ← `nvn_sparse_any` ← `upload_sparse_parts` ← `img_first_use` ← `vka_tex_get` ← `write_tex` ← `vka_tex_prepare` (`hle_nvn.c`, `vka_tex.c`), a few seconds after the first frames, right after `pool memory … given back as anonymous memory`.
- **Cause:** `pool_t` lives inside the guest's `NVNmemoryPool` object, and a registered texture keeps a pointer to it. The game finalized a sparse virtual pool and reused that memory while a texture ID of the pool was still in the texture registry; the replay wrote the stale ID's descriptor, and `vpool_at` followed `pool->vp`, now the game's new bytes.
- **Fix:** the sparse helpers find the pool by address among the live sparse pools (`g_vp`, kept sorted by base; their reserved ranges are disjoint), preferring the one whose pool pointer matches (compared, never read), which also covers an address past its pool's reservation. A finalized pool's range reads as unmapped, or as a newer pool reserved at the same address: harmless for a texture nothing draws with. `nvn_sparse_pool` still reads the stale `pool_t`'s `vp` as a flag only (guest memory, mapped).
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md), phone run m18 (2026-11-03).

### A registered texture of a finalized pool on the Vulkan replay

- **Symptom:** Android: a few seconds after the first frames, `CRASH sig=11` (`SEGV_ACCERR`, a read in the heap alias region) on `vk-replay`, either in `nvn_sparse_pool` ← `sparse_sampled` ← `vka_tex_get` ← `write_tex` ← `vka_tex_prepare` (the fault 0x18 past the pool object: `pool_t.vp`) or in a first upload (`nvn_deswizzle_rows` ← `upload_fill` ← `img_first_use`), often right after `[RED] vk: texture serial …: N of its M storage pages at … are not mapped by the guest`.
- **Cause:** the texture registry (`vka_tex.c` `treg`, `g_treg`) copies the game's texture object at `nvnTexturePoolRegisterTexture`, with its pool's pointer (a guest address) and its storage, and the replay writes the dirty IDs' descriptors later, at its next render pass. Nothing removed a registration when the game finalized the texture or its pool. The game finalized an ordinary physical pool and unmapped its memory (`UnmapPhysicalMemory`; the pool object sat on the page below its storage) while one of its texture IDs was still waiting; the replay then read the pool object and the storage. The m18 entry above fixed the page-table lookup of the same pattern, not this read.
- **Fix:** `nvn_pools.c` keeps a table of live pools (pool pointer → Initialize serial, set at `nvnMemoryPoolInitialize`, cleared first thing at `nvnMemoryPoolFinalize`); `nvn_pool_live` answers whether a pool is live and reads its flags and page table only under the table's lock. The replay reads pools only through it. A registration keeps its pool's serial; `write_tex`, `id_view` and `vka_tex_id_img` give an ID whose pool is no longer that live pool the null view, and `storage_mode` makes a texture of a pool that is not live zero texels. The check and the image's first upload run under a read lock (`nvn_pool_use`) that `nvnMemoryPoolFinalize` takes for writing, so the game cannot finalize the pool, and then unmap its memory, in between. Sampling a texture of a finalized pool is undefined in NVN. An image already made keeps its pool and serial (`vka_img.pool`, `pgen`): the re-uploads in `vka_tex_prepare` (CPU writes, GPU writes into guest memory, tracked pages, sparse refreshes) and the `DM_VK_NANSCAN` scans run under the same read lock and skip an image whose pool was finalized (`img_pool_dead`, looked up only when `nvn_pool_fin` moved): it keeps its content. The frame replayer notes its pool objects (`nvn_pool_note`). Open: a texture first used by a command after its pool was finalized (render targets, copies, clears: `vka_tex_get` from `vka_draw.c` / `vka_exec.c`, outside the lock) is not checked; a texture registered before its pool's Initialize has no serial and is not tested (its storage reads as zeros while the pool is not live).
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md#found-on-this-game), phone runs m22 / m23 (2026-11-03), at the world-map loading screen.

### An image of a finalized pool taken over with its old content (Vulkan replay)

- **Symptom:** Android: after a scene is left and entered again (out of a cave and back), CPU-filled textures show what the scene before held at the same addresses: terrain tiles with another tile's surface, holes, or flat ground, and they stay that way while the CPU rewrites them. No red line; the log may show `its pool … was finalized: its image keeps its content` for the old textures.
- **Cause:** `vka_tex_get` shares a live image with a new texture of the same storage and shape (`same_shape`). Since a319e773 that included an image whose pool had been finalized (`img_pool_dead`), so a new pool made over the same addresses handed its new textures the old pool's image: its texels were the old storage's, its tracking stamp was from before, and the new pool's pages were never protected for it, so the CPU's writes there never faulted and it was never uploaded again. Before a319e773 such an image was never shared ("a new pool over the same memory has new content"); the change was made for large GPU-drawn targets, not for images taken from the storage.
- **Fix:** every game (`vka_tex.c` `vka_tex_get`). An image of a finalized pool is taken over only when the GPU drew it (`gpu_owned`: the GPU draws it again, and a large depth buffer is still not made twice); a texture over storage the CPU fills gets an image of its own, whose first use reads the new storage (`first_mode`) and protects its pages. A taken-over image also takes the new pool's generation when the pool object is the same, so it is not judged dead again at the next check.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game): found by reading the code while porting upstream's terrain fixes (the symptom class of upstream's [storage beside storage the GPU writes](https://github.com/seedds/nxnative/blob/main/docs/reference/nvn-objects.md#uncompressed-storage-beside-storage-the-gpu-writes), nxnative e2b76d4e); pending a phone check.

### Textures that share storage, and storage written after a draw (Vulkan replay)

- **Symptom:** Android: an old picture where the game has put another one. All shown by `runtime/vulkan/tests/t_vk_nvn_sync.h` (groups `rewrite` and `alias`), none tied to a game yet.
- **Cause:** on NVN a texture is a view of its storage. Here it is an image of its own, and four ways into the storage did not reach the image:
  1. The CPU writes the storage of a texture the GPU drew. A new texture object of the same shape there took over the old picture for 30 frames after the first one was finalized, and the drawn texture itself never followed.
  2. Two live texture objects of one storage in different formats of one texel size. The pair was learned for the next run (`vk_view_formats.txt`), but in this run each had its own image and neither saw what was drawn through the other.
  3. `CopyBufferToBuffer` or `ClearBuffer` onto the storage of a texture already used, then the texture in the same submission: it showed the bytes one submission late.
  4. The same onto a texture the GPU drew before: never.
- **Fix:** every game (`vka_tex.c`, `vka_texdrawn.c`).
  1. `drawn_watch`: a drawn texture's storage is write-protected at the draw and 32 bytes of every 4 KB are hashed. A written page alone proves nothing, as one fault releases up to 1 MiB around it; only a changed sample counts. A new texture object then gets an image from the storage; the drawn texture is uploaded again once half of its samples changed (`drawn_follow`), but not a target the game draws every frame. Pools the CPU cannot access are left out, so most render targets cost nothing.
  2. `share_formats`: the first image is remade with both formats (`img_remake`, its content copied) and shared.
  3. and 4. `vka_tex_gw_apply`: before the next draw, dispatch or texture copy the textures over the written ranges are uploaded in place, once for all copies in a row. The upload after the fence is then left out, so it is the same work done earlier. A drawn texture takes only a write over all of it, not from the storage of another drawn texture, and not while it is drawn every frame.
- **Levels (2027-01-01):** a texture with levels the GPU copied in goes level by level, layer by layer (`vka_texdrawn.c`). Unreal games make a streamed texture bigger by copying its small levels over from the old one on the GPU and reading the big ones from their files. The upload of point 1 took the whole texture, so the small levels came back as the old bytes of the storage: zeros, or garbage up to NaN. And a copy into one level made the CPU's write to another look seen, so some textures never got their big levels. Found in a captured frame of Orbitals: 90 of 165 textures with levels ended in empty ones. A level whose content is the GPU's is uploaded once half of it changed, one read from the storage after any write to its pages (a later piece of a big level can lie between the samples). Images that only draws and clears write go by point 1 as before. Check: `t_vk_nvn` group `levels`. Log line: `the CPU wrote N of its levels after the GPU copied others in`.
- **Levels copied at a moment the storage cannot be read (2027-01-01):** the game is finalizing a memory pool, or a buffer write of the memory's last user is still on the GPU. `drawn_watch` then gave the image up for good (`watch` -1), and big levels the CPU wrote later never arrived: old memory in the levels between the finest and the small ones, in some starts only. `drawn_later` now notes which levels are the GPU's and the next prepare goes on from there; a buffer write that lands later has the levels read from the storage read again (`drawn_landed`). Log: `levels copied while its storage could not be read, looked at later`. Call test: group `levels` of `t_vk_nvn.c` (the buffer write; the pool being finalized is not covered). Seen in Orbitals as coloured spots on a market stall: 3 of 5 starts before, none of 4 after on an Adreno phone, with the log line in each of the 4 and the same speed.
- **Open:** a CPU write of less than half of a drawn tiled texture is not shown (the storage around it holds none of the picture); three rarer cases are in rendering.md, "What the NVN layer leaves out". No device run yet: the cost of the hashes on the Thor is not measured.

### Unmapped pages of a virtual pool in buffer copies and fills (Vulkan replay)

- **Symptom:** Android: a buffer copy that starts in or runs over an unmapped page of a virtual pool leaves its destination as it was from there on, with one red line (`is not in placed guest RAM`); a fill stops there too.
- **Cause:** `buf_copy` and `buf_fill` gave up at the first page without memory. On NVN such a page reads as zeros, writes to it are dropped, and the rest of the command goes on.
- **Fix:** `vka_exec.c` `hole_run`: zeros are written for an unmapped source page, an unmapped destination page is skipped. A page that is mapped but has no Vulkan memory is still reported in red.
- **Check:** `t_vk_nvn` group `virtual`.

### GPU-written sparse textures as sparse residency images on the Vulkan replay

- **Symptom:** Android: right after the first frames, `[vk] memory:` lines climb by 171-342 MiB at a time (`large image: texture serial … 16384x16384 … flags 0x28 … pool flags 0x2a1`, `DM_VK_BIGIMG_MB`) and the run stops for low memory, or the low-memory killer ends it.
- **Cause:** a SPARSE texture of a sparse virtual pool that is drawn into (COMPRESSIBLE or IMAGE: render targets, shader images) is not `sparse_sampled`, so `storage_mode` gives it ST_ZERO and `img_create` made a dense image of its full size. On the Switch only its mapped 64 KB pages have memory.
- **Fix:** `vka_tex.c` `sparse_gpu`: such a texture (2D or 2D array, one sample, a live sparse pool) is a sparse residency image (`vka_sparse.c`) from level 0, its attachment and storage use kept in the sparse format query. `sparse_bind` binds its tiles behind the mapped pages and unbinds the others, uploading nothing (`upload_sparse_parts` with `bind_only`), at its first use before the clear and again in `vka_tex_prepare` when its mappings change (`vka_img.vbind`); `upload_` leaves it alone. Writes to unbound tiles are discarded (`residencyNonResidentStrict`). Where the format has no sparse residency at that shape, or the sparse address space is full, it stays a dense image from level 0 (a platform limit, logged). The finding and the approach follow kartnative (pahorema/kartnative, MIT).
- **Open:** a tile bound again starts with what its memory slot held, not the physical page's content as on the Switch; the Adreno 840 gives no sparse residency to any 8-bit-per-texel format (R8 UNORM / SNORM / UINT / SRGB, VkFormat 9, 10, 13, 15) nor to any depth format (D16 to D32S8, 124-130), with any usage and with or without MUTABLE_FORMAT (on-device probe of `vkGetPhysicalDeviceSparseImageFormatProperties`, 2026-11-03; 16-bit and wider colour formats have it, R8G8 with 256x128 tiles), so those stay dense: the four 16384² R8 targets (1.36 GB on Mario Kart World) and its SPARSE | COMPRESSIBLE D16 arrays (512² x 101 and 256² x 401, 143 MiB). A wider format would change the texel layout the game draws and samples, and would take more of the 4 GiB sparse address space than is left; a platform limit.
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md) 1.8.0, phone runs m26 / m27 (2026-11-03): ten terrain render targets, 3.4 GB dense; six of them residency images with 1-4 MiB bound each.

### Sparse texture arrays made at their full size

- **Symptom:** Android: `[RED] vk: texture serial …: 54760829760 bytes of image memory not allocated`, the low-memory killer, and no first present (`watchdog: no progress … stuck at tick 0`).
- **Cause:** the game's virtual textures are large sparse textures in sparse virtual pools, mostly unmapped: 2D arrays of 8192×8192 × 68 layers × 12 levels in ASTC 8×8 (1.45 GB each, 25 MB mapped at the title) and RGBA8SN arrays of 1536² to 6144² × 2 layers (about half mapped). The replay made every texture as one host texture of its whole size, read through the page table, and uploaded all of it, zeros included; SwiftShader, without ASTC, decodes into a 54.7 GB RGBA image.
- **Fix (Vulkan replay):** a sampled texture of a sparse pool is an image of only the levels where pages are mapped (`vka_tex.c` `sparse_base`, `img_create` with a base level): image level 0 is the texture's finest level with a mapped page in any layer, the finer levels are left out, and views, render targets and copies translate texture levels to the image's (`vka_img_lv`). Sampled views start at the finest level from which every level of every layer is wholly mapped (`vka_img.vmin`): the translator drops TEX's level-of-detail clamp and residency predicate, so the unmapped tiles of a partly mapped level would be sampled as zeros where the Switch's clamp keeps to the mapped levels. Each level of each layer is gathered from the page table and deswizzled on its own (`upload_sparse_parts`), only when its pages or mappings changed since the last upload (`nvn_sparse_since` per level and layer); a level with nothing mapped is written as zero texels without reading the table (`nvn_sparse_any`), and an all-zero ASTC block (a reserved mode, the error colour) is replaced by a void-extent block of colour 0, which is what an unmapped tile reads on the Switch. When a finer level is mapped the image is made again from it (`img_rebase`: the old image goes behind the fence and the texture IDs that name it are written again), and when the finest mapped level becomes two or more levels coarser it is made again without the finer ones, which frees them. `DM_VK_SPARSE_LEVELS=0` makes every sparse texture at its full size again.
- **Why not Vulkan sparse residency:** the Adreno 840 has `sparseBinding` and `residencyImage2D`, but its 3 GiB of sparse address space (`sparseAddressSpaceSize`) is under the 6.8 GB these textures span at the title (four 1.45 GB ASTC arrays alone), so full-size sparse images cannot all exist; budgeting the address space would leave the later textures without an image. A shader-side page table (a tile pool and an indirection lookup in every sample, as software virtual texturing does) needs the translator to rewrite each texture read and is a larger change. Leaving out unmapped levels fits the way the game streams (whole levels from the coarsest up, as most mip streaming does) and needs no shader change. Sparse residency inside the kept levels (binding only mapped tiles of a partly mapped level) is the next step if the kept levels grow too large.
- **Phone result (2026-11-02, first run, open):** not enough on its own. The images of serials 31570 (an 8192² × 68 ASTC array, 130.5 MB mapped) and 31571 still asked for 1.45 GB and 6.1 GB, so this game has pages mapped in level 0 of some layer: it maps tiles, not whole levels, and leaving out levels saves nothing there. Tile-granular backing is needed for those (sparse residency within the address-space budget, or a tile pool with a page-table lookup in the shader). The run first stopped on something else: from 262 MiB of images on, every image allocation failed with `VK_ERROR_OUT_OF_DEVICE_MEMORY`, small ones too (7,114 `[RED] vk: texture serial …: … bytes of image memory not allocated (-2; 262 MiB in images)`), beside 1,732 placed pool segments: one `VkDeviceMemory` per image runs into the device's allocation count (an image sub-allocator is open in [platform/android/PORTING.md](../../platform/android/PORTING.md)), then `abort` on the Presentation Thread.
- **Fix, second step (Android, sparse residency; 2026-11-03, partly):** a large sampled 2D / 2D-array texture of a sparse pool is a Vulkan sparse residency image (`runtime/vulkan/vka_sparse.c`; `vka_tex.c` `res_candidate`, `img_create`). NVN's sparse tile is Vulkan's standard 2D block shape, so each mapped 64 KB page of a tiled level is one 64 KiB slot of a 64 MiB tile block, bound with `vkQueueBindSparse` while the page table maps any page of it and unbound when it maps none; levels Vulkan tiles but NVN keeps in its mip tail, and the mip tail, are bound whole. A bind batch goes to the queue right before the next replay or upload submission: an empty `vkQueueSubmit` signals the sparse timeline first (it covers everything submitted before, including replay parts that signal nothing), the bind waits for that and signals the next value, which later submissions wait for. A batch that fails keeps its binds for the next one. The sparse address space (`sparseAddressSpaceSize`, 4095 MiB on the Adreno 840) is budgeted: a texture that does not fit starts at a coarser level (`bfloor`) and tries a finer one again once the address space it asked for is free. Phone (m16): the RGBA8 arrays (format 0x26, 1536² to 6144² × 2) are residency images (448 MiB of tile blocks for 6 of them, bind batches with no errors), but the ASTC 8×8 and BC6H arrays are not: the driver offers no sparse residency for those compressed formats (`[RED] vk: VkFormat 143 … no sparse residency`), so they stay dense (two 1.45 GB ASTC images, the 6.08 GB BC6H one still fails with `-2`) and the run stops on memory 19 s in. `DM_VK_SPARSE_RES=0`: dense images as before.
- **Fix, third step (Android, compressed formats; 2026-11-03):** an on-device probe found that the Adreno 840 gives sparse residency to no block-compressed format: `vkGetPhysicalDeviceSparseImageFormatProperties` returns no properties for any BC, ETC2 or ASTC format with any usage, flags or format list (RGBA8: 128×128 tiles, RGBA16F: 128×64), so neither the sRGB format list nor the usage bits were the cause; the refusal is now logged once per format with both queries' results. An uncompressed residency image is no way out: ASTC 8×8 decoded to RGBA8 takes 16× the bytes per mapped tile, BC6H to RGBA16F 8×, and at full size more address space than the device has. So a sparse texture with no residency image is a dense image from the finest level whose levels take at most `DM_VK_SPARSE_DENSE_MB` (default 128; `vka_tex.c` `dense_floor`), its finer levels left out as for the address space (`dcap` keeps `sparse_refresh` from making it again; a transient refusal still retries residency at the next finer start). Mario Kart World: the 8192² × 68 ASTC arrays from level 2 (94 MiB each instead of 1.45 GB), the BC6H one from level 3 (94 MiB instead of 6.08 GB); Vulkan memory 6.4 GiB instead of 8.9, and the first frames with a cap of 32. Quality cost: the finest 2-4 levels of those textures are missing (blurrier near the camera). Open: a shader-side tile pool (a page-table lookup per sample) would keep them.
- **Recovery after a fence (Android)** A sampled image can start at a coarser level while other images occupy sparse address space. Their retirement now wakes the texture scan when the smallest pending request fits. A successful rebase uploads all levels and refreshes the registered IDs. A competing image waits for the next release without scanning unchanged bands. The old image still counts against the limit during replacement. This does not restore levels excluded by the dense cap on unsupported formats. The host replay in `test_vka_texture_replay.py` controls available space and allocation outcomes.
- **Sparse image usage (Android)** The image keeps the usage accepted by `res_query` with its view format list. Querying the same mutable image again without that list could drop valid attachment and storage use. A refused GPU-written image still falls back to dense storage. Sampled images can still retry without color attachment use. The per-image limit applies to every layer and mip even when only a few tiles have backing. The host checks the minimum block count before creation and the padded size before reserving address space. A sampled image above this limit tries a coarser level. Only a temporary shortage of sparse address space warrants another attempt when other images retire. The replay in `test_vka_texture_replay.py` covers both limits and the legacy query path.
- **Sampled array layers (Android)** The shared mip limit still protects the whole array. A narrower sampled view of a sparse array or cube can use finer levels when every layer it addresses has an uninterrupted mapped tail. A cube view needs all six faces of that cube. An incomplete neighboring cube does not lower its detail. A single face viewed as a 2D texture uses just that face. The upload caches one byte per layer only where the limits can differ or finer levels could justify a retry for space. The page protection walk also detects local remaps. Unrelated remaps plus a local CPU write do not rebuild these limits. Swapping the complete and incomplete layers invalidates sampled descriptors even if the shared limit stays put. Failed uploads discard the extra limits until a successful retry. Storage views, image registrations and the dense allocation cap retain their original behavior. This is a level selection heuristic while the translator lacks the full residency predicate.
- **Limits (open):** a sample with an implicit level of detail picks the same texels as on the Switch (normalized coordinates on an image 2^base times smaller lower its level of detail by base, which is the level the image numbers from 0), except that levels finer than the view's start read that level. An explicit level of detail (`textureLod`), a texel fetch with a level, a size query or a level-of-detail clamp in the shader sees the image's numbering, base levels off.
- **AYN Thor (Adreno 740), 2026-12-08:** neither driver gives the residency images on its own. Turnip (Mesa 944ddb8) exposes `residencyImage2D` only on A750 and newer (`ubwc_all_formats_compatible`), so every sparse texture there was a dense image with its finest levels left out. Residency images never use UBWC, but that condition also covers tiling: before A750 `tu_image_init` makes a `MUTABLE_FORMAT` image linear when its view format list is not UBWC-compatible and holds a swapped format (BGRA beside RGBA) or R8G8 beside R16, or when there is no list, and tiles cannot be bound into a linear image. Qualcomm's 512.676 advertises residency for every format and reports a compressed format's tile in compressed blocks (ASTC 8×8 64×64, BC6H 64×64, BC1 128×64); its uncompressed tiles bind, but every compressed bind fails (`vkQueueBindSparse` -3 and a hung queue, in texels or in blocks), and a tile past the first in texels crashes the driver, so `vka_sparse.c` keeps refusing those (the tile read as texels differs from NVN's). **Fix (Turnip):** `platform/android/tools/thor-turnip/sparse.patch` gives single-sampled residency images to every GPU with partially resident memory, except an image it would make linear: `tu_get_image_format_properties` refuses those, given the format list (`tu_mutable_forces_linear`), `tu_image_init` fails one made without that check instead of binding into a linear layout, and multisampled counts stay A750-only. The host asks with the image's view format list (`vka_tex.c` `res_query`, `vkGetPhysicalDeviceImageFormatProperties2`), so an sRGB-twin list keeps residency and a refused image is dense as before; the bundled `Turnip_944ddb8_aw_sparse` (`build.sh sparse`, `-PnxThorDriverSparse`, a pick in every game's driver list, not a default; not carried over to the c5ef4bd driver at aw404, which left those textures without their finest levels again until `universal/patches/sparse-a740.patch`, on the Adreno 740 only). On the Thor its ASTC 8×8 (512×512), BC6H (256×256) and RGBA8 (128×128) tiles bind, a copy over a whole level lands only in the bound tile and the rest reads 0 (an on-device probe).
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md).

### Memory-pool tracking table grows in blocks

- **Cause:** the memory-pool tracking table had a fixed 4,096 slots; a pool past the end would have its textures re-uploaded at every use.
- **Fix:** it grows in blocks of 1,024 (`nvn_dirty.c`, up to 262,144).
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md): the phone reached 4,006 pools (found while fixing GitHub issue #9).

### Finalizing a copy of a texture object (Vulkan replay)

- **Symptom:** Android: textures that do not change are made and uploaded again and again (the `[longframe]` line's texture uploads stay high in a still scene), and textures the GPU drew once (a terrain tile's normal map, a render target sampled later) come back as zeros or as the stale bytes of their storage. No red line.
- **Cause:** `NVNtexture` is plain data: the engine copies a texture object by value and finalizes the copy while the original stays in use (Ocarina of Time every few frames, Breath of the Wild about 100 a frame). The copy carries the original's serial, and the replay keys its images by serial, so `mtl_tex_release` for the copy dropped the serial's image while the original still drew with it: its next use made a new image (`first_mode`), uploaded from the storage or cleared to zero. A `TextureInitialize` over a live copy released the original's image the same way.
- **Fix:** every game (`vka_tex.c` `mtl_tex_init` / `mtl_tex_release`, `vka_texown.h`). The replay keeps the object each serial was initialized in; a Finalize (or a re-Initialize) of another object is ignored while that owner still holds the texture's magic and serial, read through the guest's mappings (`dm_guest_read_mapped`: the game may have freed and unmapped the owner). An owner the game moved away no longer holds them, so the moved object's Finalize ends the texture. The first four ignored ones are logged (`Finalize of a copy of its texture object`). Open: `nvnTextureFinalize` (`hle_nvn.c`) still drops the serial's `tex_flush_upload` registration (`ft_del`) for a copy, as upstream does; a texture whose image follows its pages is not affected.
- **Check:** `make -C runtime/tests GAME=<id> run` (`t_android_texown`: a copy finalized before and after its original, a re-Initialize of a copy, a moved original, many owners).
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game) (upstream: about 15,000 first uploads a frame in Kokiri Forest); on the phone pending a check.

### A pool registered over memory an earlier pool held counts older stamps as written

- **Symptom:** content kept by its dirty-page stamp is used again after a load although the game wrote new data over it: the game destroyed a memory pool, wrote the next area's data into the same memory and made a new pool over it, and a copy taken from the old data stays, with no red line. A cold start into the same place is right. Upstream found it in a fork that keeps vertex and index bytes on the GPU by these stamps: Skyward Sword HD drew Skyloft with the opening's meshes after a new game (crates one flat grey shape or missing, large flat green, grey or magenta shapes, flat grey sky).
- **Cause:** `nvn_dirty_remove_range` makes a destroyed pool's pages writable and retires its range, so the game's next writes there fault nowhere. A pool registered over that memory reuses a slot with every page's generation back at 0, so a stamp taken in the old pool's time, or while no pool held the memory, saw no newer generation, and `nvn_dirty_since` and its variants answered "not written". A caller that keeps a stamp, or a range handle (`nvn_dirty_span`), past the pool's end meets it.
- **Fix:** each range keeps the clock at its registration (`born`, `nvn_dirty.c`), and `nvn_dirty_since_span` (behind `nvn_dirty_since`) and `nvn_dirty_bounds_since` count a stamp older than it as written (all of the span), through a kept handle too. A stamp taken after the registration is unaffected. Ported from upstream nxnative (b65b9b0f, PR #2356).
- **Check:** `make -C runtime/vulkan/tests GAME=<id> t_dirty_slots`: a pool destroyed, a write with no pool registered, and a new pool over the same memory: the older stamp is dirty through `nvn_dirty_since`, a kept handle and `nvn_dirty_bounds_since` (all of it), and a stamp taken after the new registration is clean.
- **Found on:** The Legend of Zelda: Skyward Sword HD (`01002DA013484000`, no profile here), from a new game into Skyloft, upstream's report; not checked on Android.

### Dead texture serials kept in a ghost table

- **Symptom:** the serial table grows by about 10 entries a frame (276,000 after 25,000 frames).
- **Cause:** a game that records transient render targets and finalizes them before it submits: replay put the dead serials back into the table.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md) (the HUD captures, the 640×360 buffers; found while fixing GitHub issue #9).

### A replay's own objects take serials above a capture's

- **Symptom:** a render target resolves to a program.
- **Cause:** a capture's textures and programs keep the live run's serials, while the replay layer's own objects took theirs from the replayer's counter, which starts at 1.
- **Fix:** `vka_replay.c` raises the counter to 2^61 before it loads a capture (`nvn_serial_floor`).
- **Found on:** [Pokemon Scarlet](../../titles/0100A3D008C5C000/README.md) (frame 3000 of its regression route).

### A captured texture ID whose memory pool was finalized

- **Symptom:** `DM_NVN_CAPTURE` reports `a record names … (0 bytes), outside every pool … texture registry entry …` for some texture IDs, with addresses that look like data; one capture stopped with `a sparse virtual pool (step 1 does not capture page tables): the capture is incomplete`, another with `straddles a region`.
- **Cause:** the game finalizes a texture's memory pool, frees the pool object and reuses its memory, and leaves the texture ID registered. The host marks such an ID `gone` (`treg_drop_pool_views`: nothing makes its texture until the ID is registered again), but the capture did not record that state. It walked the entry's texture fields and read the dead pool object through `tex_t.pool`: the bytes now there (Scarlet: a texture's data, such as `0x2492492492497f80`) became the pool's address, size and mode.
- **Found on:** [Pokemon Scarlet](../../titles/0100A3D008C5C000/README.md) (texture IDs 1726 to 1786 in the bedroom, each texture with a pool of its own).

### Descriptor pools made and finalized as the game goes

- **Symptom:** after a game has made more than 16 texture or sampler pools in all, textures draw from the wrong pool: text or images vanish or show another texture (Mario Tennis Fever: menu text lost after about 15 sub-menus).
- **Cause:** each texture and sampler pool gets its own range of IDs in the host's table (`nvn_dpool.h`, 16 ranges of each kind). Finalizing a pool did not free its range, so a game that makes and finalizes pools as it goes ran out, and the 17th pool was numbered from 0, sharing the first pool's IDs.
- **Fix:** general: `nvnTexturePoolFinalize` and `nvnSamplerPoolFinalize` free the pool's range (`nvn_dpool_release`), and a new pool takes the smallest freed range that holds it before a new range is made at the table's end (`nvn_dpool_add`; test `t_nvn_dpool.c`). A pool that takes a freed range finds the old registrations there until it writes its own, as an NVN pool's new descriptors are whatever its memory held. Sixteen live pools of a kind still fill the table.
- **Found on:** Mario Tennis Fever (`0400D4201C6EA000`, profile in pull request #268) (a texture and a sampler pool per sub-menu), Odin 3 (Adreno 830), Mainline Turnip v32, 2026-11-13.

## Command memory

### Control memory capacity queries

- **Symptom:** `[RED] NVN unimplemented function called: nvnCommandBufferGetControlMemoryFree` (or `…GetControlMemorySize`) once, after the game gives a command buffer control memory.
- **Cause:** Capacity queries originally returned zero. Tracking just the last grant size then left the whole block apparently free even after shader scratch or compute priority calls. The command and control callback switches had no effect.
- **Fix:** Android honors the command callback switch by default. Control memory stays unused by default because repeated write preparation increased recording time on Android. With `DM_NVN_CONTROL_RECORDS=1` at restart, Android tracks control usage across recordings until a new grant. Shader scratch writes 16 bytes and compute priority writes eight, preserving padding. Enabled refills reserve 16 bytes for a link and request a 256-byte block when short. A failed refill cannot write past the grant. With control callbacks disabled, records can use the last 16 bytes. Command refills have their own switch and can still use a linked host segment. Vulkan manages shader storage and queue scheduling independently. These records report the requested range and priority without binding that memory or changing scheduling.
- **Found on:** South Park: The Fractured But Whole 1.05, whose port is [PR #662](https://github.com/seedds/nxnative/pull/662) (not yet in the games table). With the getters implemented it reached the title, menu, a save and character customization; with them returning 0 it also progressed, but submitted commands at a different rate.

### Host-lent command memory segments

- **Symptom:** `FATAL NVN command memory: the game's pool is empty…`.
- **Cause:** our command records are larger than real NVN commands, so command buffers the game sizes for hardware overflow; when the game's out-of-memory callback declines to add memory, the host lends a segment. Many small command buffers each overflowing once per frame exhausted a fixed pool of 64 × 1 MB.
- **Fix** (`hle_nvn.c`): the pool now grows on demand (256 KB segments, abort only beyond 1 GB; `hostseg_take`). A segment is released only when the game re-grants memory overlapping the guest bytes of the recording that jumped into it (`hostseg_release` in `AddCommandMemory`): the game records setup blocks once and keeps `CallCommands`-ing them for many frames, so recycling segments after a fixed number of frames would overwrite live recordings. An empty-pool grant of at most 4 KB outside a recording gets a 4 KB segment, a record larger than 256 KB gets a segment that holds it, and the cap counts every segment's bytes (`hostseg_size`). Such a grant has no guest range, so its segment is never reclaimed. On hardware a null pool cannot be written to, so a game that grants one has run out of the command memory it measured for itself: the host's records were larger than the driver's ([Model heaps sized by the host's command record sizes](memory.md#model-heaps-sized-by-the-hosts-command-record-sizes)). That is fixed in the record sizes; the host does not try to recycle these segments by guessing which recording a grant replaces.
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (the many small command buffers: its opening course, per the comment at `HOSTSEG_SZ` in `hle_nvn.c`), [Super Mario Odyssey](../../titles/0100000000010000/README.md) (it hands out many 512-byte grants before recording, and with no recording to reclaim them by, 256 KB each reached the cap entering the Wooded Kingdom: the 4 KB segments; 1.4.1 still reached it after 11 minutes of play, about 260,000 4 KB segments, because its display-list heap was full and each re-recording took a new one; fixed by the cause, [Model heaps sized by the host's command record sizes](memory.md#model-heaps-sized-by-the-hosts-command-record-sizes)).

### A throwaway command list whose callback calls address 0

- **Symptom:** a jump to pc=0 from the game's command memory callback (`cmd_alloc_keep` in the backtrace), with `x2` the bytes the host asked for.
- **Cause:** our records are larger than NVN's, so a list built on the stack and sized for the console runs out here. There its callback is never needed, and the game leaves the allocator it would call empty.
- **Fix:** a list whose callback data lies on the calling thread's stack is lent a host segment (4 KB where that is enough) without asking the game (`hle_nvncmd.c` `scratch_list`).
- **Check:** `t_nvn`.
- **Found on:** [Super Smash Bros. Ultimate](../../titles/01006A800016E000/README.md) (Spirits), from players' reports; not run here.

### Small command-memory grants lose their guest origin

- **Symptom:** `FATAL NVN command memory: the game's pool is empty` after the host-lent segment pool grows to 1 GiB, despite the game reusing its command-memory ring.
- **Cause:** `AddCommandMemory` rejected non-null grants smaller than 64 bytes, although a callback can legitimately give 40 or 56 bytes. Recording started in host memory instead of the guest grant, so overflow had no guest origin for the game's later grants over it to release ([Host-lent command memory segments](#host-lent-command-memory-segments)).
- **Fix** (`hle_nvn.c`): accept guest grants of at least 24 bytes: the 16-byte JUMP this host writes at the write position when a recording changes segment, after up to 7 bytes of alignment (upstream accepts a record header, 8 bytes, as its segment chain is not written into guest memory). `cmd_alloc_keep` still checks every full record's capacity. The host-segment cap and command-memory accounting are unchanged.
- **Found on:** Borderlands 3 1.0.3 ([PR #826](https://github.com/seedds/nxnative/pull/826)), which has no profile in this repository: the author reports exhaustion near frame 3,005 and an isolated minimum-grant fix stabilizing at 51 segments / 13 MiB through frame 5,909.

### What `GetCommandMemoryUsed` counts

Games read this count as a position in their own command memory and size their heaps and slots from it, so it must be what NVN counts.

- **Symptom:** frames stop after about 15 s; a game thread spins in its command-memory callback (a ring allocator at `main+0x9cc120` waiting for fences that have all signalled).
- **Cause:**
  - NVN counts used bytes from the last `AddCommandMemory`; the host counted from `BeginRecording`. KTGL gives its main command buffer one 16 MB chunk of a ring and, in its callback (`main+0x9ca960`), takes chunk start + `GetCommandMemoryUsed` as the position the GPU has reached, so the position stayed at one frame's size and the ring never freed.
  - `GetCommandMemoryUsed` must count everything the recording used, including the parts that went into host segments (plus 16 bytes for the jump). Mario marks a recorded block as empty when the count is 0 and then skips calling it (how that happened: [Inlined SDK code writes into `NVNcommandBuffer` +0x10](#inlined-sdk-code-writes-into-nvncommandbuffer-0x10)).
  - Games also size their own heaps and slots from this count: [Model heaps sized by the host's command record sizes](memory.md#model-heaps-sized-by-the-hosts-command-record-sizes) (Breath of the Wild's model heaps) and [Prerecorded lists in slots of their measured size](#prerecorded-lists-in-slots-of-their-measured-size) (next entry).
- **Fix:** the count now resets at `AddCommandMemory` (`hle_nvn.c`).
- **Check:** Super Mario Bros. Wonder and Super Mario Odyssey checked unchanged after the reset.
- **Found on:** [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md) (the count from `AddCommandMemory`); [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (host segments counted).

### Prerecorded lists in slots of their measured size

- **Symptom:** `CRASH sig=10` in `mtl_exec` after minutes of play, the fault address equal to `x19` and shaped like `0x1000000003`.
- **Cause:** the fault is the record-header load at the top of `mtl_exec`'s loop, `x19` is the replay pointer, and the address is itself a record header (`{op 3 = OP_CALL, size 16}`): a JUMP's target had been overwritten by the next recording. Tears of the Kingdom gives each model's prerecorded lists fixed slots of the size a recording of that list measured (`GetCommandMemoryUsed`), slot k at base + size × k, and passes `AddCommandMemory` max(size, 512) (`main+0xbb120`); its memory callback is empty. The host kept 24 bytes free after every record for "a JUMP or an END", so a 496-byte list's END went to a host segment and the 16-byte JUMP at 488 reached 8 bytes into the next slot.
- **Fix:** the host now keeps 16 bytes (one JUMP), lets the END take a segment's last bytes, and links only recordings that have records, so a JUMP only stands where a record of 16 bytes or more was to go and never writes past what `GetCommandMemoryUsed` reported (`OP_RESERVE` in `hle_nvn.c`; `t_nvn` "slotted lists").
- **Note:** to read such a crash, `x8` holds the jump-table target of the previous record's case, and the registers a callee saved below `sp` give the previous replay pointer (`x19`) and payload (`x26`).
- **Found on:** [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md) (1.4.3, GitHub issue #61).

### Recorded commands patched in place by the game (`OP_BIND_TEX1`)

- **Symptom:** the title showed one stretched 64×64 icon over the 3D scene, a new game a white screen; post-process passes with stale texture handles; `[RED] bind record … overwritten after recording`.
- **Cause:** the game may write into recorded command memory directly, and host records stored in place must leave those bytes alone. The engine records a command buffer, then rewrites texture handles in it before submitting, as the hardware lays the command out: before `nvnCommandBufferBindTexture` it takes the command memory base + `GetCommandMemoryUsed` (`main+0x7c8964`, the only reader of that NVN entry point), and every frame it stores a 32-bit handle at that address + 0x10 (`main+0xb7d0d4`, on a job worker). In a host bind record that word was the count, and the replay read 535 million handles from whatever followed, so the post-process passes kept stale texture handles in their slots.
- **Fix:** a single texture bind is recorded as `OP_BIND_TEX1`, its handle 16 bytes in, in the hardware's layout (`nvn_obj.h` `p_bind_tex1`, read through `bind_rec`); every game.
- **Found on:** [Luigi's Mansion 3](../../titles/0100DCA0064A6000/README.md). Found with a check that reports a bind record holding more than 32 handles (`[RED] bind record … overwritten after recording`), then `DM_PROBE_WATCH` on that word.
- **Note:** any other command a game patches this way needs the same: find the readers of the `GetCommandMemoryUsed` slot first.

## Queues and syncs

### Primary queue association and completion order on Android

- **Symptom:** An application cannot read its primary queue back from a builder. In separate completion tests a callback could run early when a later submission skipped a timeline value or failed.
- **Cause** — The primary setter discarded its argument. Completion treated a gap as proof that earlier submitted work had finished. Signalling the timeline from the CPU on a recording or submission failure could also overtake GPU work.
- **Fix** — Store the borrowed primary pointer independently of the queue's own backing memory. Defaults retain the device and clear the association. The physical Vulkan queue is still shared. The completion thread checks the earliest outstanding submitted value. On a recoverable error the replay queues an empty signal behind the original wait. This preserves ordering and cannot reconstruct failed draws.
- **Check** — Android synthetic queue bindings and serial submissions, gated timeline pairs and forced errors at begin, end and submit on the system and Turnip drivers. See `queue_primary` in `t_nvn.c` and `test_vka_completion.py`. Concurrent primary scheduling and real device loss remain unverified.

### Multisample state copied by value

- **Symptom:** Sample positions were discarded. Coverage truncation and the position getter were missing. Copying the entire object could also copy an uninitialized tail.
- **Cause** — The guest object was treated as the ten bytes of basic state used by replay.
- **Fix** — `ms_obj` holds the packed flags and sixteen X/Y coordinates in the 24-byte guest object. Reset initializes every byte. Each coordinate occupies four bits in sixteenths of a pixel. Binding writes the ten replay fields directly to the existing 24-byte command. Custom coordinates and coverage truncation are available to queries only.
- **Check** — `sample_queries` in `t_nvn.c` covers individual flags, subranges, copy, reset, bounds and a bind followed by source mutation. The Android recording controls compare both NVN generations.

### Bindings belong to each queue

- **Symptom:** choosing X-2 after the collection launcher crashes in `keys_hash`, reading control address `0x8000000000`; the program object now contains command-buffer data.
- **Cause:** the replay kept one global binding state across queue destruction and creation. X-2 binds its fragment program first, so combining stages dereferenced the launcher's freed vertex program. Distinct live queues could also inherit each other's bindings.
- **Fix:** give every queue initialization a serial. Save and restore draw state and render-target state when submissions switch queues, resolve composite programs again, and invalidate encoder caches. Finalization discards that queue's saved state. Reusing the queue's storage starts with defaults and cannot recover old guest pointers.
- **Found on:** [FINAL FANTASY X/X-2 HD Remaster](../../titles/0100BC300CB48000/README.md), launcher-to-X-2 handoff.

### Fence syncs recorded in command buffers

- **Symptom:** `nvnCommandBufferFenceSync` unimplemented, every `SyncWait` timed out at once.
- **Cause:** Pokémon Legends: Z-A fences once per frame from a command buffer and waits on it; Unreal's RHI records the call in its command buffers too.
- **Fix:** a record (`OP_FENCE_SYNC`) fences the sync at replay with the fence value of the submission segment being encoded, so it signals once everything before it has completed (the replay fences the sync with the submission that reaches it).
- **Found on:** [Pokémon Legends: Z-A](../../titles/0100F43008C44000/README.md) (19.3.11; one boot); [Octopath Traveler 0](../../titles/01005270232F2000/README.md) (new with Unreal).

### GPU event and sync waits order work across queues on the Vulkan replay

- **Symptom:** a pass that reads what another queue's pass writes in the same frame reads last frame's data instead: on Ocarina of Time a pale outline around Link and scene-wide lighting flashes (upstream); on the phone possibly part of its white veil, over-bright picture and white streaks on Link (pending a phone check). No `[RED]` line: the waits were silent no-ops.
- **Cause:** `nvnCommandBufferWaitEvent` and `nvnCommandBufferWaitSync` were registered as empty implementations (`g_nops` in `hle_nvn.c`) and `nvnQueueWaitSync` returned at once. The replay worker (`vka_worker.c`) replays every submission in the order the game made them, on one Vulkan queue: one valid order only while no queue waits for another. A consumer submitted before its producer on another NVN queue ran first. Ocarina of Time's ambient-cache pass (`9e6b00b050e30801`, queue 5) waits for an event its SH lighting pass (`21d9f83e6027c565`, queue 1) signals, and the game submits the consumer first in every frame (upstream's trace).
- **Fix:** the waits are recorded (`OP_WAIT_EVENT`, `OP_WAIT_SYNC`) and the worker honours them (`runtime/vulkan/vka_qsched.h`), after upstream's queue scheduler (seedds/nxnative `ea0c98df`, with its later `04419bc2` and `9b69d27d` behaviour); the Vulkan side is our own. A wait that does not hold parks only its own logical queue, and the other queues go on. A submission whose first wait comes before any event signal of its own, and does not hold when the worker reaches it, is parked whole: nothing of it is replayed yet. Otherwise it is cut at the wait (the part before it goes to the GPU); the rest and that queue's later submissions wait in its list. Once the producer has been replayed, the parked queue goes on after it on the one in-order queue. The predicates are the SDK's: `EQUAL` exact, `GEQUAL_WRAP` `(uint32_t)(current - target) < 0x80000000`. A wait sees an event word as the replay leaves it: a signal replayed but not yet completed counts with the value it writes or adds, so a wait on a queued signal goes on at once; otherwise the word in memory (a completed signal, `nvnEventSignal`, which wakes the worker, or a store through mapped memory, polled every millisecond while parked). A sync wait looks at the sync as it was when the wait was submitted: never fenced, it passes at once (DRAGON BALL Sparking! ZERO waits on a sync before its own queue fences it; parking it hung the game upstream); fenced, it goes on once that fence's submission has been handed to the queue whole. Fences stay one timeline reserved in submission order: a submission replayed while a lower fence is parked goes to the queue without a signal, the first one after which every fence up to some value has been handed over signals that value, and the completion effects (events, counter reports) of the unsignalled ones go with it, in recorded order (`carry_take` in `vka_exec.c`). Safety valves release every park in fence order with its waits passed, as before: a present (it shows what was submitted before it), a queue finalization, a CPU wait (`SyncWait`, `Finish`, a pool's release) for a fence a park holds back, once the worker is stuck (nothing left to replay and no parked wait that holds, for 2 ms), 32 unsignalled commits (their effects wait for a covering signal), and a parked backlog of 256; a park longer than `DM_VK_EVENT_PARK_MS` (default 200) is released with a `[RED] vk: a GPU wait parked queue …` line. The stats line `GPU waits up to present N: … parked, … went on after their producer, …; released early by …` comes every 300 presents. `DM_VK_EVENT_WAIT=0` passes every wait, as before; the inline replay (`DM_VK_WORKER=0`) passes them too.
- **Slow producers (host scheduler test)** A compile can take longer than the 200 ms park time while the producer sits in the worker's input or another parked queue becomes ready. The replay now drains ready queues and checks its input before passing an expired wait. A later wait in the same submission can park again. A continuous stream of other work still triggers the backlog release before the table of 512 outstanding fences overflows. The worker also rechecks its input before releasing a host wait after 2 ms of inactivity.
- **Cost, and the GUI text (2026-11-09):** the first phone runs (Honor, Adreno 840, both drivers) with waits on ran at 22-25 fps instead of about 37, with the replay's recording at 35-42 ms a frame instead of 9.7, almost all of it in the submission start (20 ms instead of 1.5); GPU busy was the same. Every frame about three waits parked, and each was cut, so 9.2 commits a frame instead of 6. A command buffer slot was reused after its timeline fence, and a commit made while a lower fence was parked reaches its timeline value only with the later commit that covers it: the slot waits tied the recording to the GPU (each waited for all work up to the latest commit). And the five-unsignalled-commits valve (from the eight slots) released about a quarter of the parks before their producer, about every other frame, in an order that was neither the game's nor the old one (the consumer's rest after five later commits); on-screen text vanished at times in those runs, not with `DM_VK_EVENT_WAIT=0`. The valve's releases are the likely cause (not proven: the runs had no per-park log and black screenshots). Fix: an unsignalled commit's slot waits for a `VkFence` of its own (`vka_submit_fence`), so slot reuse no longer depends on the timeline and the valve is 32 commits (only the carried effects bound it); a submission whose first wait comes first is parked whole (no cut, no extra commit); a carried counter report takes the completion time (its segment query may be reset with its slot). `DM_VK_EVENT_LOG=n` logs the first n parks and releases. Expected cost: a whole park costs no commit and no wait on the worker; the commits replayed meanwhile are signalled with the consumer, right after the producer. Pending the phone check.
- **Cost, waits for the CPU (2026-11-10):** v0.2.8 (these fixes) still ran Ocarina of Time's house at 22-23 fps on Qualcomm's driver against 37-38 with `DM_VK_EVENT_WAIT=0` (Turnip v32 13 against 22.5), the GPU no busier, the recording start to GPU end 60-70 ms instead of 42: frames no longer overlapped. No valve fired and every park went on after its producer. The cause, from `DM_VK_EVENT_LOG` with `DM_VK_SYNCLOG`: each frame's main submission (queue 1) begins with a wait on an event its CPU sets (`nvnEventSignal`, 0.27-0.53 ms after the game's SyncWait on the previous frame's main fence returns, in all 686 frames), and the ambient-cache queues 5, 6 and 8 wait for events that submission signals. Parked, the whole frame's replay began only at that signal, once the GPU had finished the previous frame (16-20 ms a frame), and the GPU then waited for the recording. On the console the GPU waits; the commands are built already. Fix: an event word whose parks were released twice in a row by memory, with no signal of the replay in flight, is a CPU event; a wait on it that does not hold is a gate (`qs.gate`, `vka_dev.c` "Gates"): the replay records on at once (what it recorded before the wait goes to the queue as a part of its own), and its next `vkQueueSubmit` waits for a value of a second timeline semaphore that the host signals once the word holds: from `nvnEventSignal`'s own thread, every millisecond on a gate thread (stores through mapped memory), when a CPU thread waits for a fence at or after the gated submission (the GPU would wait for that thread), or after `DM_VK_EVENT_PARK_MS` with a `[RED]` line (bans it too); that time runs only once the GPU has done the work handed to the queue before the gate, as the CPU's signal may itself wait for that work (on Turnip v32 heavy frames made the game's SyncWait before its signal take 260-290 ms, so a clock from the gate's start banned the word and the house fell back to parking, 13 fps against 29-30 with `DM_VK_EVENT_PARK_MS=2000`; 2026-11-10, `oot30-waits/runs/gtl-tu`, `gtp-tu`). Gates open in order. A banned word parks as before, and `DM_VK_EVENT_GATE=0` parks every such wait (as in v0.2.8). The stats line `GPU waits for the CPU up to present N: … gated …; opened by their event …, by a CPU wait …, by their time …` counts them. Waits whose producer is GPU work of the replay keep their parks (cheap: the producer is replayed right after). Limits: CPU reads the replay makes while recording (texture uploads from storage, render conditions, indirect counts) see memory as it is before the CPU's signal, as with `DM_VK_EVENT_WAIT=0`; a present the present thread submits after a gated submission waits behind it on the one queue. Phone (2026-11-10, house): Qualcomm's driver 30-31 fps with gates against 20-21 parked (`DM_VK_EVENT_GATE=0`) and 30 with `DM_VK_EVENT_WAIT=0` (warm, the same thermal state), every gate opened by its event; Turnip v32 (with host-signalled timelines) 28.7-29.9 fps with gates once their time no longer banned them, 21-22 parked. Wait-before-signal on the gate semaphore held on both drivers. Donkey Kong Bananza parks about 1.5 waits a frame too (v0.2.8 `dk-sys` / `dk-tu`: about one released early by a CPU wait a frame); not yet measured with and without. Pending the phone check.
- **Dark frames, CPU waits (issue #98, 2026-11-10):** on v0.2.8 Ocarina of Time drew 1-3 whole frames much darker every few seconds while walking (an Adreno 850 phone, Qualcomm's driver; mean luminance 76 → 31), gone with `DM_VK_EVENT_WAIT=0`. Cause: a wait passed at once when a CPU thread had already waited for its submission's fence or a later one (`qs_cpu_passes`, the stats line's `passed for a CPU wait`; 200 per 300 frames in the player's log), and that maximum was kept even after the wait ended. Each frame queues 1 and 5 hand each other events four times (queue 1's main submission and queue 5's ambient cache, `0x422d6c80xx`), and the game's SyncWait on queue 1's fence begins while the worker is still replaying them; queue 5's fence is lower, so its last wait (`0x422d6c8044`) passed and its last part ran before queue 1's part that signals it (`oot30-waits/runs/evl-sys`, frames 1103-1104: no park at that wait, the SyncWait begun 0.1-1 ms earlier; 216 of 697 frames of that run lost one or more of their four parks this way). Fix: no wait passes for a CPU wait; a CPU thread's wait marks the fence it blocks on while it blocks (`vka_worker_cpu_wait` / `_end`), and the worker releases the parks that hold it back only once it is stuck (nothing in its queue, no parked wait that holds, 2 ms), when the producer cannot come while that thread waits. A gate opens for a CPU wait the same way: the GPU idle before it and a CPU thread blocked on a fence at or after it, for 2 ms. Pending the phone check (the reporter's walk; ours did not show it to the eye).
- **Host writes before a gate opens (2026-11-10):** a gated submission goes to the queue before the CPU writes what the GPU reads after the wait: Ocarina of Time clears its lighting sums and writes the frame's light colours (main+0x337608, the 192-byte buffer `1bba09ec4bc8ff67` and `21d9f83e6027c565` add into and every lit material reads) and then signals the event its frame's main submission waits on. A queue submission makes the host's earlier writes visible to the device; a host signal of a semaphore does not (`vkSignalSemaphore`: its second synchronization scope is empty and it has no access scope), and host-coherent memory only spares the flush, not the GPU's caches. So the work after a gate could read the GPU's stale copy of those words. Fix: each gate also makes a `VkEvent`; the host sets it when the gate opens, just before the semaphore, and the gated work begins with `vkCmdWaitEvents` on it (source stage HOST, a memory barrier from `HOST_WRITE` to every read and write), the defined way to make host writes visible to commands already submitted; the event is set by the time the GPU gets there (it passed the semaphore) and is destroyed once the gated submission is done. `DM_VK_GATE_EVENT=0` leaves it out. Not the cause of Ocarina of Time's over-bright house on Qualcomm's driver, which this was first taken for (round v3, 2026-11-10: still over-bright with the events, right without them in another run; the cause was FSR's RCAS writing NaN, on branch oot30-ndsr). Kept as the defined order; pending a phone check of its cost (one event wait a gate).
- **Cost, continuations; a count read too early (2026-11-10):** Mario Kart World 1.8.0 on Turnip V39 parks 6 times a frame (1 whole, 5 after a cut), so its replay made 9 submissions a frame instead of 4 and recorded 18.8-19.9 ms a frame instead of 10.9-12.5 (`v3-mk-v39` against `v4-mkew0-v39`, 1,357 and 1,307 draws): the game's own controller then chose the 2-frame interval (34-39 fps; 52-60 with `DM_VK_EVENT_WAIT=0`). Texture prepare took 6.8 ms a frame instead of 3.9: each continuation of a cut submission began with the whole texture work of a submission's start again (`vka_tex_prepare`: re-uploads, the pool's table, scans over the ~1,900 live images). It is still the game's one submission, whose texture work its first part did, at or after the game submitted it; the CPU's writes since belong to later submissions, whose own start takes them. Fix: a continuation skips it (`vka_rp_sub_cont`, `vka_exec.c`). The rest of the extra time (the walk of the other records, 5.8 ms a frame against 1.2) is not yet broken down. The same runs lost the device: [Indirect-count multi-draws counted on the CPU on the Vulkan replay](rendering.md#indirect-count-multi-draws-counted-on-the-cpu-on-the-vulkan-replay) (a park lets the consumer be recorded right after its producer was replayed, before it ran). Phone check pending.
- **Event words past 256 (2026-11-10):** the replay's view of event words (`qs_ev`: a replayed signal's value until its fence completes) was a table of 256 words; a signal past that was not recorded, so a wait on its word saw memory (the last time's value) and could pass before its producer ran, and every replayed signal searched and pruned the whole table (O(n) a signal, every `ReportValue` included). Now an open-addressing table by word that grows (rebuilt without the completed words at half full), and the stats line gives `event words in flight at most N`. A lead for Mario Kart World's lost device with waits on (its frames ReportValue to many words), not shown: a stats line with N past 256 in a run of the old build would have been the evidence; `t_android_qsched` checks 3,000 words in flight. Ruled out as Mario Kart World's cause (2026-11-10, evening): the peak was sampled only at a rebuild, which comes at half full, and every run printed `at most 0`, so no run ever had 128 distinct words signalled; its waits use four words, two pairs that alternate frames (`v6-mkev-v39`: `0x…7000`/`0x…7040` and `0x…7100`/`0x…7140`). The peak is now sampled at every commit (`qs_ev_peak`).
- **Lost device on Turnip V39 with waits on (open, 2026-11-10):** Mario Kart World 1.8.0 lost the device at random, 7 to 69 s into play, with the release candidate's defaults too (`phone-logs/20261110-crash`, frame 3017), and early with `DM_VK_BAR_NARROW=0`, `DM_VK_UPLOAD_BATCH=0` or `DM_VK_ENC=0`; not with `DM_VK_EVENT_WAIT=0` (a few runs, minutes in all). Every loss has the same shape: each frame passes work between queues 1 and 6 three times (queue 6's submission parked whole at its first wait, then cut twice; queue 1's cut three times), and at the loss queue 6's first part (compute only, 0 draws) and queue 1's next part were the work the GPU had; a submit returned the loss 0.00-0.01 s after queue 6's part went to the queue: too soon for work that waits for ever, so a GPU fault (the replay uses one queue, and no submission waited for a semaphore: no gate was made). Checked by reading the code, and holding with the cuts: the order on the queue (each part's command buffer begins with a full barrier; a cut part's pending dispatch and game barriers are recorded before it ends), the timeline values (they only grow; a commit signals only once every lower fence was handed over whole), each slot's reuse (its own fence after an unsignalled commit), scratch and upload staging (retired at fences no earlier than their last use), the per-slot descriptor pools, image destruction (`fence_last + 1`), carried completion effects, the event view. The parks are right in every stats line (`… went on after their producer`; a CPU-wait release about once a minute, also in runs without a loss). Not known yet: which GPU access faulted, and why only with waits on. Diagnostics added: the stats line counts waits that held when first asked and by whom (a signal queued this frame, one queued in an earlier frame: a double-buffered word seen before this frame's producer, or memory); `DM_VK_QS_TRACE` (default on, 512 events) prints the scheduler's and the submissions' last events at a GPU hang; on a device with `VK_EXT_device_fault` the driver's fault report (faulting address and kind) follows the hang lines (`DM_VK_DEVICE_FAULT`). Phone round 030int (same evening, the trace on): the trace's last frames show a scheduler doing what it should (every park went on after its producer's part, no wait held by an earlier frame's signal, no valve), and the loss is not random but at a point: four runs of five lost the device at frames 609-628, loading into the race (defaults, `DM_VK_ENC=0`, `DM_VK_CHUNK=0` with `DM_VK_CHUNK_PASS=0`), each 15-30 frames after the game's new race targets got memory of their own (`zero-shared image … memory of its own at its first write`, 1 texture ID written again); `DM_VK_EVENT_WAIT=0` passed that point; the driver has no `VK_EXT_device_fault`. Cause taken (not yet proven on the phone): the pool tables (set 1, one update-after-bind set every pending command buffer reads) were rewritten under parts on the GPU. Every direct binding of a texture wrote its slot with the view in that binding's shape and class (a compute pass's storage view in another format, a shader's other type), and the next binding of the other kind wrote it back; a slot that pending work reads through the pool must not change (`VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT` allows only slots no pending command buffer uses), and a shader that reads a view of another type or class, or a descriptor caught half written, reads outside the image. With waits on, each frame alternates queue 1's render parts and queue 6's compute parts six times, each handed over as soon as it is recorded while the GPU idles, so the part running reads the slots the next one, of the other queue, is rewriting. Fix: a slot holds the texture's own view (its registration's type, format and range, what a submission's start writes) and is written only when that changes, judged by the view and its image's serial (`vka_poolslot.h`); a binding's own view goes only into its draw's descriptors. `DM_VK_POOL_SLOT_BIND=1` writes the binding's view as before (the A/B). The stats line `texture pool table up to present N: … slots written, … of them changed the view a slot held` and the trace's slot lines show what changes remain (a first image, an image made again: still written under pending parts; open). Check: `t_android_poolslot`.
- **One queue's completion no longer waits for another's (2026-12-24):** fences were one timeline, so a value covered every fence below it. While one queue was parked, nothing the other queues finished counted as done: a `SyncWait` or `QueueFinish` on another queue released the park before its event (its consumer read old data), an event the GPU signalled reached the CPU only after the park, and a submission that signals an event and then waits for the CPU's answer stood still until the 200 ms limit. Every present released all parks too. Now each commit signals the next value of the timeline (its tick) and lands its own effects, and a fence ends with its submission's last commit (`vka_dev.c` "Fences"). `vka_done` stays the last fence with every earlier one done, for the lifetime of resources; the game's waits ask about their own fence (`vka_fence_ended`) and release no park; `QueueFinish` waits for its own queue, as the console's driver does; a present waits only behind its own queue (`qs_present`). A gate wanted after an event signal in the same part commits that part first (`g_cut`). The covering signals, the carried effects, the slots' own `VkFence` and the valve of 32 commits described above are gone. Shown by the `sync` group of `t_vk_nvn` (8 of 16 checks failed before) on two drivers; no device run yet.
- **What the CPU writes before it answers (2026-12-24):** two things the replay took from memory before the wait ended. Indirect arguments of quads and mesh draws are copied ahead of the pass, also those of draws behind a wait, so a gate now drops the copies. And the part after a park skipped the texture uploads of a submission's start; when the CPU ended the park, what it wrote before its signal belongs to that part, which now does them (`qs_sub.cpu`). Test: `answer` in `t_vk_nvn_sync.h`. A third place: an inline uniform update inside a pass makes the next draw read a copy of its whole constant buffer, taken when the draw was recorded, so the bytes around the update were those of the frame before. Behind an open wait such a draw now ends the pass first and reads the buffer in place, unless the update holds all of its bytes. Constant buffers that Vulkan cannot bind in place (apart in a virtual pool, not aligned) are still copied when recorded.
- **Open, textures behind a gate:** the replay uploads textures on the CPU while it records, and behind a gate it records before the CPU has answered. A texture the CPU rewrites just before its signal shows the old texels in that submission and the new ones from the next submission on (`DM_VK_EVENT_GATE=0` parks instead and is right). Known limit in the same test.
- **Open:** with one in-order Vulkan queue, a gate also holds back what other queues submit after it. It opens after 2 ms when a CPU thread waits for such later work, which the console would have run meanwhile. A finalized program or queue and a pool's release still release every park.
- **Check:** `t_android_qsched` (runtime/tests) runs the scheduler with a stand-in replay: the consumer submitted before its producer, the predicates and their wrap, queued `WRITE` and `ADD` values, a store through memory, a queue's backlog behind its park, a continuation inside a called list, a never-fenced and a parked-fence sync wait, a queue-level wait, the commits and the effects' order, a present behind its own queue only, and each safety valve.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game) (the Android port is pending its phone check). A general queue contract: no game key or shader-key check. The wait on a sync not yet fenced: DRAGON BALL Sparking! ZERO, upstream.

### A list recorded over while the replay waits in it

- **Symptom:** (Android) a crash on the replay worker in `exec`, called from `vka_rp_resume`: the record it reads lies in the game's code, at the return address of a `DispatchCompute` call. Two Ocarina of Time reports, both with the next four submissions not yet handed to the GPU.
- **Cause:** the records lie in the command memory the game gave. The replay stops at an event or sync wait and goes on there later, and by then the game had recorded into that memory. It went on inside a dispatch's record, where the group counts 1, 1 read as a jump and the caller's address as its target. What told the game that the memory was free is not known.
- **Fix:** the headers of the records it goes on at are kept (`vka_qsched.h` `qs_keep`) and compared (`qs_kept`). When one differs, the rest of the list is left out and the log says so once.
- **Check:** `t_android_qsched`; `t_vk_nvn` group `sync` (needs a phone, not run). Not tried in the game.

### A GPU wait passes after another thread stops waiting

- **Symptom:** a submission runs before the CPU has written the event it waits for. This can happen when two threads wait for different fences and the later fence's wait times out.
- **Cause:** the replay worker remembered the largest fence until the last waiter left. A remaining SyncWait on the gated submission then looked like a wait for later work. After 2 ms idle the gate could open on a word still at zero. A finished host wait could also release parked queues.
- **Fix:** `vka_worker.c` keeps one entry per blocked thread. It publishes the current fence limits for parks and gates under the worker lock when a wait starts or ends. SyncWait alone still leaves its own gate shut.
- **Check:** `test_vka_completion` ends the larger of two waits, polls the real gate past 2 ms and then writes its word. It also ends the older wait first with an acquire still waiting.

### A gate opened by its time while the host held the game's thread (Android)

- **Symptom:** (Android) `[RED] vk: a GPU wait for the CPU (event …: wants == N, holds N-3; submission …) waited 200 ms with the GPU idle (… ms in all): opened, and its event parks the replay from now on`, logged while frame generation makes its chain (`[vk] frame generation: chain for 2560x1440 made in 327.0 ms` right after); from then on that event's waits park the replay, for the rest of the run.
- **Cause:** the host held the game's thread, not the game. Frame generation builds its chain on the present thread (`vka_framegen.c` `rebuild`, from `vka_fg_frame`), and the game's thread waits for that thread once 8 frames are in flight (`vka_present_reserve`), so it could not reach the signal the gate waited for. The gate's time (`DM_VK_EVENT_PARK_MS`, from when the GPU had done the work before it) ran through the host's own 327 ms and banned the event as if its producer were stuck.
- **Fix:** `vka_gate_host_stall(1 / 0)` around the host's own long work on the present path (the chain's rebuild): while one lasts a gate's time does not run, and it starts again when the stall ends (`vka_dev.c` `gate_poll_locked`). A gate whose word comes still opens at once, and so does one a CPU thread waits behind (the rule for CPU waits runs before the stall is looked at). The stall's own waits for the queue are such CPU waits: frame generation's teardown and its chain's layout setup wait through `vka_queue_idle`, which announces a CPU wait on the last queued fence (`vka_worker_cpu_wait`). The first version stopped a gate's whole poll during the stall, and `teardown` waited with a bare `vkQueueWaitIdle`: switching frame generation on and off with a gate pending hung the GPU (`fence … not reached in 6.0 s`; the gated submission had 0 draws and waited for an event word another queue's later submission writes), since nothing could open the gate and the present thread never came back.
- **Check:** the hang of the first version came on the phone when frame generation was switched on and off; the fixed version is not yet run there. Swapchain recreation on the present thread is not covered yet.
- **Found on:** [Super Mario Bros. Wonder - Nintendo Switch 2 Edition](../../titles/040015100B514001/README.md) (Adreno 740, Turnip; frame generation turned on in a run).

### Submissions from two queues on two threads

- **Symptom:** `FATAL submit re-entered` in the first frames.
- **Cause:** the game initializes two NVN queues and submits on both from two threads.
- **Fix:** `nvnQueueSubmitCommands` now holds a lock across the replay (`g_sub_mu` in `hle_nvn.c`).
- **Found on:** [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md).

### A GPU command buffer that never completes

- **Symptom:** frames stop, no crash, the main thread sits in `nvnSyncWait(sync, -1)`, and the watchdog's wait-state line shows the main fence one short (`main fence submitted N / completed N-1`).
- **Cause:** a GPU command buffer never completes.
- **Note:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md) reads 5 timestamp reports a frame right after the wait (its interval controller and dynamic resolution).

## CPU-written textures

### CPU deswizzle copies use slice and row offsets

- **Symptom:** CPU texture uploads spend time recalculating block-linear addresses and calling variable-length `memcpy` for every 16-byte segment.
- **Cause:** `move` called `nvn_bl_offset` inside its innermost loop, repeating slice/row calculations and division by runtime block dimensions.
- **Fix:** hoist slice and row offsets, express power-of-two block dimensions as shifts/masks, and use the four fixed x offsets and eight fixed y offsets within a GOB. Full segments use constant-size 16-byte copies; byte counts not divisible by 16 retain a tail copy. ASTC blocks are always 16 bytes irrespective of their texel dimensions. Both copy directions preserve the layout, sparse row padding and mip/layer offsets.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md#found-on-this-game), reported in [PR #261](https://github.com/seedds/nxnative/pull/261).
- **Check:** `t_tex` compares both directions against the byte-address formula for 1,029 deterministic layouts, including 1D/2D/3D, arrays/cubes, packaged block dimensions, sparse mip tails, 1/2/3/4/6/8/12/16-byte formats, padded pitches and partial segments. All 5,334 checks pass, including under AddressSanitizer and UBSan.

### The Switch 2's order inside a GOB

- **Symptom:** a Switch 2 game's textures from its files keep their shapes but break up along every edge: misplaced 4×4 blocks (16-byte pieces) in a regular weave, invisible in flat areas. Normal maps make lit surfaces look woven; opacity masks punch holes.
- **Cause:** the GOB (64 bytes × 8 rows) keeps its size and place, but the Switch 2 orders its 16-byte pieces x5 y2 x4 y1 y0 from the GOB's start, where the Tegra X1 orders them x5 y2 y1 x4 y0: offset bits 5 and 6 exchanged, (x%64/32)·256 + (y%8/4)·128 + (x%32/16)·64 + (y%4/2)·32 + (y%2)·16 + x%16. Block heights, sizes and level offsets are unchanged (the BNTX headers' block heights and sizes match `nvn_tex_layout`).
- **Fix:** `nvn_gob_switch2` (`runtime/gpu/nvn_deswizzle.h`), set at `nvnDeviceInitialize` when the SDK targets the Switch 2 (`dm_sdk_ounce`): the CPU address formula and the CPU copy tables take the Switch 2's order.
- **Check:** `t_tex` checks the Switch 2's offsets by hand (B2) and both orders where they differ.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md#rendering): level 0 of its BNTX textures (BC7 `BaseRock000_Pnrm`, BC4 `ArenaLevelShadowMaskSunbeam00_Smsk`) decoded with every order of the five address bits; the X1's left the weave, this order alone gave clean images (mean neighbour difference 19.5 → 14.9 on the rock normal map, 21.0 → 15.7 on the BC4 mask).

### Packaged texture block dimensions and linear storage rows

- **Symptom:** driver comparisons report the wrong block dimensions for packaged 2D / 3D textures, or too little storage for linear block-compressed textures (64x64 BC1 with stride 128: 2048 bytes instead of 8192).
- **Cause:** `SetPackagedTextureLayout` byte 0 holds log2 block height in its low nibble and log2 block depth in its high nibble. The host treated the whole byte as a 2D block height and ignored it for 3D. Linear storage was sized by compressed block rows, while NVN counts pixel rows.
- **Fix:** `nvn_tex_layout` decodes both nibbles for 3D and only the height nibble for 2D; a present byte of zero overrides automatic dimensions too (`pkg_layout` stores byte 0, with the width nibble of byte 1 above it, + 1). Level offsets and CPU / GPU deswizzling use those shared dimensions, reduced for smaller mips. Both linear flags use stride times pixel height, preserving row alignment and explicit strides.
- **Check:** `t_tex_layout` covers nine driver-derived shapes; four fail before the fix. `t_tex` also decodes packaged 3D markers at independently calculated addresses and checks mip dimensions and offsets. For flag 0x200 see [Minimal texture layouts](#minimal-texture-layouts); linear compressed-texture uploads are outside these storage checks.
- **Found on:** [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md): driver probes in [PR #11](https://github.com/seedds/nxnative/pull/11) and [PR #201](https://github.com/seedds/nxnative/pull/201).

### Minimal texture layouts

- **Symptom:** huge stretched terrain walls and ceilings, flickering, while characters and the HUD are right: `WriteTexels` into a texture overwrote the mesh data stored right after it.
- **Cause:** `nvn_tex_layout` ignored `MINIMAL_LAYOUT` (0x200) and laid every such texture out with the automatic block height. The driver keeps the automatic block height and depth only when the whole layer (every level and the layer alignment) is no larger than with 1-GOB blocks; otherwise it takes 1-GOB blocks. A game that packs resources by the driver's sizes then gets textures larger than their slots.
- **Fix:** `nvn_tex_layout` compares the two layer sizes (`layer_bytes`) and takes 1-GOB blocks when they differ, so storage size, level offsets and CPU / GPU swizzling agree. A packaged layout and a sparse texture's tiles keep their own blocks. This is the rule digitalhivehub measured on the game's own driver in [PR #11](https://github.com/seedds/nxnative/pull/11) (a sweep with no difference left outside `SPARSE`), which the port of that PR left out.
- **Check:** `t_tex_layout` has PR #11's six driver shapes with the flag (320×320 RGB565, 260×260 RG8 with 9 levels, 8×1920 R8 with 11, 3D 64×64×8 and ×9, 64×128 RGBA8 that keeps its block) and three from issue #183 (RGB5A1 320×320, a 2D array with mips, a packaged layout over the flag): 23 of 23 match, 17 before. `t_nvn` writes two adjacent 320×320 textures with `WriteTexels` and checks the bytes after each and the texels read back.
- **Found on:** [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md#rendering) (GitHub issue #183, the Depths): two 320×320 RGB5A1 / RGB565 textures before mesh data in one resource take 204,800 bytes each; the host laid them out in 245,760. Replaying the wrong writes reproduced every changed byte of the resource.

### Linear textures in CPU-visible pools

- **Symptom:** menus and dialogue boxes draw but contain no text, while images and pictogram digits are fine; the sky is black (CPU-written linear colour ramps).
- **Cause:** CPU writes into a linear texture in a CPU-visible pool must be visible to the GPU. Mario rasterizes glyphs on the CPU into a *linear* texture in a CPU-visible pool (2048×8192 R8, flags IMAGE|LINEAR), and its sky reads four 64×1 RGBA16F colour ramps written the same way.

- **Note:** block-linear CPU-written textures still need the packaged-texture re-upload path (next entry).
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md): its glyph cache (the text texture) and its four 64×1 RGBA16F sky colour ramps.

### Linear render-target storage without the LINEAR flag

- **Symptom:** a trap during graphics initialization in `SetupSurfaceInfoMemoryInside`, asserting `ctx.memorySize <= localmemsetupinfo.memorySize`.
- **Cause:** `LINEAR_RENDER_TARGET` specifies linear storage independently of `LINEAR`. The storage-size and deswizzle helpers tested only `LINEAR`, underallocating some render targets and treating their rows as block-linear.
- **Fix:** `nvn_tex.c` recognizes either flag for linear sizing and excludes both from block-linear level offsets, GOB columns and sparse layout. `nvn_deswizzle_geom` rejects both. Render-target rows align to 128 bytes; ordinary linear rows align to 32. Explicit strides are preserved. `t_tex` covers the layout.
- **Found on:** [Persona 5 Royal](../../titles/01005CA01580E000/README.md#rendering): a 16x16 RGBA8 target with flags `0x44` and stride 128 needs 2 KB; block-linear sizing returned 1 KB.

### Textures written with `nvnTextureWriteTexels`

- **Symptom:** video frames, or a game's built-in default textures, are all zero.
- **Cause:** the texture is block-linear, has no packaged layout and is written from the CPU with `nvnTextureWriteTexels`, so its content lives in guest memory, not in a GPU texture (Engage's video frames, Unity's movie frames: Y plane `R8` + UV plane `RG8`, every frame; Mario's and Unity's 4×4 fallback textures, which hold black, white, transparent and red texels). The host uploaded only packaged textures from guest memory and made everything else a GPU-only texture.
- **Fix:** `WriteTexels` now records the texture, and it resolves like a packaged one: uploaded from guest memory, re-uploaded when its pages are dirtied (`mtl_tex_cpu_written`).
- **Note:** Mario's frames got slightly brighter where materials sample the default white texture.
- **Found on:** [Fire Emblem Engage](../../titles/0100A6301214E000/README.md) (video frames and default textures), [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (fallback textures), Unity games (fallback textures; the source names no other).

### `WriteTexels` regions written in place by block-linear address

- **Symptom:** after a few minutes of play the main thread spends whole frames in `WriteTexels` (Metroid Dread's frames stopped at about 175 s).
- **Cause:** a game that writes a 1×1 region per call (Metroid Dread's set-pixel helper `main+0x160e80`, probably the map / minimap mask); the host decoded the whole level, patched it and encoded it again for every call.
- **Fix:** non-3D regions are written in place by block-linear address (`write_region_bl` in `hle_nvn.c`).
- **Found on:** [Metroid Dread](../../titles/010093801237C000/README.md).
- **Check:** `t_nvn` checks 15 regions in RGBA8, BC1 and a two-layer RGBA16F array, from 1×1 to the whole level, byte for byte against the old whole-level path.

### `WriteTexels` subregion updates on the Vulkan replay

- **Symptom:** severe frame rate drops (down to 5–11 FPS, `texture prepare` taking 80–165 ms) in scenes where background threads update lighting or bake tiles with `nvnTextureWriteTexels` (e.g. `bake::ModuleMgr` in Splatoon Raiders).
- **Cause:** `write_texels()` marked the texture CPU-written with `mtl_tex_cpu_written(t)`, which added it to `g_redo`. At submission begin, `vka_tex_prepare()` re-uploaded the entire texture across all mip levels (85.3 MB for an 8192×8192 atlas, 4–5 times per frame = 340–425 MB/frame) with CPU deswizzling, even though only a small 64×64 or 128×128 region was written. Furthermore, if marked `ST_TRACK`, write-protecting the 85.3 MB pool range caused a storm of over 1,400 `SIGSEGV` page faults per frame when command buffers were allocated in the shared memory pool.
- **Fix:** `write_texels()` calls `mtl_tex_write_region()` on 2D textures, which queues only the modified subregion and copies it directly into the image via `vkCmdCopyBufferToImage` in `vka_tex_prepare()`. A texture that `mtl_tex_write_region()` sees is no longer tracked (`vka_img.wt`: it stops following its pages, its protected pages fault once each and are not protected again, and it is never tracked again): its content comes from the `WriteTexels` copies. This replaced a rule on large compressed textures (`> 16 MB` to `ST_FILL`), which applied to every game; without any rule the atlas faulted 57,045 times against 5,871 and `texture prepare` took 65–79 ms against 1 ms (AYN Thor, Turnip). Open: a game that also fills such a texture with plain CPU stores is not followed after its first `WriteTexels`. A region that falls outside the image, or a texture the upload converts (depth/stencil, video), is left to the whole-image re-upload. `nvnCommandBufferAddCommandMemory` also calls `dm_guest_write_prepare` before handing granted memory to the guest.
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md).

### Band-granular re-uploads of a tracked texture

- **Symptom:** (Android) a tracked block-linear texture of a few MB or more is deswizzled and copied whole whenever the CPU writes one small block, even one in a neighbouring allocation, so `texture prepare` grows with the texture rather than with the write.
- **Cause:** the tracked re-upload in `vka_tex_prepare()` copied every level and layer whose storage range intersected the pages written since its last upload, and `nvn_dirty_protect()` write-protected the texture's whole storage, so a write into a shared block at either end (another texture, command memory) both faulted and re-uploaded everything.
- **Fix:** `upload_bands_tracked` (`runtime/vulkan/vka_tex.c`, `DM_VK_BANDS`, live, default 1) deswizzles and copies only the GOB bands (one row of block rows, one range of the storage) with a written page, and only the mip levels and layers that contain one, in runs through scratch memory; a band state that cannot be allocated, staged or deswizzled returns to the caller, which uploads the whole texture instead. `img_edges_take` / `img_edges_clean` hash the partial blocks at either end of the storage and skip the re-upload when the dirty pages are all in those edges and their bytes did not change (a neighbouring allocation's writes into a shared block). The 85 MB atlas this was found on is `ST_FILL` now (its updates go through the region copies of [`WriteTexels` subregion updates on the Vulkan replay](#writetexels-subregion-updates-on-the-vulkan-replay)), so this path serves the tracked textures that remain.
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md).

### Packaged texture data copied at `TextureInitialize`

- **Cause:** a texture created with `TextureBuilderSetPackagedTextureData` gets that data copied into its storage by NVN at `TextureInitialize` (a compressible pool cannot be written by the CPU).
- **Fix:** the host copies it and marks the texture CPU-written, so it is de-laid-out and uploaded like a packaged texture.
- **Found on:** [13 Sentinels: Aegis Rim](../../titles/01003FC01670C000/README.md) (every texture is created this way; the linear ones are the save thumbnails).

### A pool's storage at creation is its textures' content

- **Symptom:** black screen with every geometry right, but every texture read 0.
- **Cause:** NVN keeps what a pool's storage held at `nvnMemoryPoolInitialize` as its content, but the host uploaded from guest memory only packaged, `WriteTexels` or flushed textures, and made a linear texture on its pool's buffer only in a pool the CPU can see. Rhythm Heaven Groove reads each texture file into memory and makes a `CPU_NO_ACCESS | GPU_CACHED` pool (flags 0x21) on it, so its textures sit in `CPU_NO_ACCESS` pools made on memory the files were read into, whose initial content the host did not take; its sprite shader discards a fragment whose alpha is 0.
- **Fix:** a new texture in a `CPU_NO_ACCESS` pool whose storage holds data starts with that content, uploaded once (`storage_mode` in `vka_tex.c`). Left out: storage of zeros, `COMPRESSIBLE` textures (render targets in Rhythm Heaven Groove, in their own 0xa1 pools; their memory means nothing without the compression tags), multisample, depth / stencil and sparse ones.
- **Found on:** [Rhythm Heaven Groove](../../titles/0100D9F01D474000/README.md) (SDK 21.4.0): the sprite shader (`40adb3021c79b155`) computes texture × colour multiply + colour add and discards a fragment whose alpha is 0 (multiply 1, add 0); 245 pools by the first screens, each holding one texture at offset 0, 17 block-linear BC7 (flag `IMAGE`, no packaged layout) and 228 linear R8 (`IMAGE | LINEAR`).

### First-use fill of storage the game flushed

- **Symptom:** a texture the game filled with `memcpy` and flushed reads as zeros (BotW's sky brownish grey, the distant haze brown).
- **Cause:** a game that makes a CPU-cached pool, creates the textures, then copies data into the pool and flushes it: the host created the texture as a GPU texture of zeros at its first use.
- **Fix:** `storage_mode` in `vka_tex.c` checks whether the game flushed that storage before the texture's first use (`nvn_flushed` in `nvn_sync.c`): the GPU has not written such a texture yet, so its content is what the CPU put there.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md), GitHub issue #52. The sky is precomputed atmospheric scattering: each frame a pass (`08fe25061d583637`, `uking_pass_shader.sharcb`) turns a 256×32×16 RGBA16F 3D table of in-scattered light into a 256×256 sky map, which the sky draw (`8110c74078548172`) and the materials' aerial perspective sample. The table and two 2D ones (transmittance 256×64, irradiance 64×64) come from `System/KSys/sky.skybin` in `Pack/Bootup_Graphics.pack` (1,212,416 bytes, the three textures' storage back to back). The game makes a `CPU_CACHED | GPU_CACHED` pool for each texture, creates the textures, copies the file's data in with `memcpy` and flushes (`main+0x1257d50`, once, at the sky's setup; the flush goes through `main+0xebf4c4`, which flushes only CPU-cached pools). With zeros the sky had no scattered light: only the clouds and the sun's colour were left. In the Great Plateau save the fill covers that one texture; the flushes (about 15 a frame) merge into about 530 ranges, and frame times did not change. DRAGON QUEST XI S (title, free play, menus; 300 s) filled none.

### Storage of a CPU-uncached pool at first use

- **Symptom:** magenta (ASTC's error colour) where UI images belong: a title logo and menu panels, while the 3D scene and the text draw. Storage holds data at first use in a pool with flags 0x22 (`CPU_UNCACHED | GPU_CACHED`).
- **Cause:** in a `CPU_UNCACHED` pool the CPU's writes reach memory with no flush, and the GPU reads that memory: what the storage holds is the texture's content. The host took a CPU-visible pool's storage only when the game had flushed it ([previous entry](#first-use-fill-of-storage-the-game-flushed)), and a game that writes an uncached pool never needs to. With `tex_flush_upload` and `tex_dirty_upload` the logo stayed magenta too, so its texels were apparently in the storage before the texture was registered, where no later write marks it.
- **Fix:** `storage_mode` (`vka_tex.c`) also fills a new texture in a `CPU_UNCACHED` pool from its storage at first use.
- **Found on:** [Donkey Kong Country: Tropical Freeze](../../titles/0100C1F0051B6000/README.md): the 912×512 ASTC 5×5 title logo (242,374 of 376,832 storage bytes non-zero at first use, no packaged layout) and the menus' ASTC panels; with the fill and neither profile key, the title and every menu draw.
- **Also found on:** [NieR:Automata US 1.0.3](../../titles/010056B015FE8000/README.md): 9S's 512×512 ASTC 6×6 sRGB face texture (ten mip levels) uses pool flags `0x22`; the GPU has zero blocks while 151,736 of 244,224 guest bytes are nonzero and decode to the correct face. His hair uses the same pool flags.
- **Superseded for block-compressed formats:** such a texture is now made CPU-written at first use instead of being filled once ([next entry](#block-compressed-storage-the-cpu-wrote-before-first-use)), so a later CPU write reaches it too. The one-time fill is left for uncompressed formats.

### Block-compressed storage the CPU wrote before first use

- **Symptom:** a picture that should change with a selection is black, or shows the previous item's picture while the item's name and description are right.
- **Cause:** the CPU wrote the texels before `nvnTextureInitialize` and never flushed them.
- **Fix:** `storage_mode` in `vka_tex.c` tracks block-compressed textures with data in ordinary CPU-writable pools without `IMAGE` or `COMPRESSIBLE`.
- **Found on:** [The Great Ace Attorney Chronicles](../../titles/010036E00FB20000/README.md), Japanese release `0100D7F00FB1A000` (GitHub issue #568). Its court-record evidence and profile pictures are 256x256, 512x512 and 2048x2048 BC1 (format `0x42`) with no packaged layout, in its `CPU_CACHED | GPU_CACHED | COMPRESSIBLE` pool (flags `0xa4`). At first use `TEXINFO` showed 31,800 of 32,768 bytes non-zero. They were black, and once filled once, the autopsy report showed the school badge's picture. The 2048x2048 BC1 and BC7 chapter title cards (`UI_opdemo00_jpn.arc`, `opTitle0_BM_NOMIP_HQ`) are written the same way (GitHub PR #167).

### Switch 2: uncompressed storage the CPU wrote before a texture's first sample (Vulkan replay)

- **Symptom:** Android: a Switch 2 game's ground beside the roads is flat and untextured, of one colour per area (beige, grey), and water is missing, while the roads, models and the HUD are right.
- **Cause:** the CPU stored the texels before `nvnTextureInitialize` and never flushed them; on the Switch 2 that is all it takes, since NVN2's `FlushMappedRange` and `FlushTexels` are bare returns. `vka_tex.c` `storage_mode` took an uncompressed texture's storage only when its pool was `CPU_NO_ACCESS` / `CPU_UNCACHED` or a flush covered it, so these textures started as zero images (the [block-compressed rule](#block-compressed-storage-the-cpu-wrote-before-first-use) covers only BC / ASTC).
- **Fix:** on NVN2 (`vka_nvn2`), an uncompressed colour texture whose first use is a sampled texture ID (`write_tex` for the sampled table, `id_view` for a sampled binding: `g_first_sampled`), in a pool the CPU can write (not `CPU_NO_ACCESS`, not virtual), with no packaged layout and none of `IMAGE`, `COMPRESSIBLE`, `LINEAR`, `LINEAR_RENDER_TARGET`, `SPARSE`, is ST_TRACK: uploaded from its storage and re-uploaded when the CPU writes its pages, unless an image of a live pool that the GPU drew into lies over the same storage (`gpu_image_over`). Storage still all zero is tracked too, since a later texture object of the same shape over a reused slot shares the image (`same_shape`) and has no first use of its own. The sampled table is written for every dirty registered ID at each submission, so a render target registered for sampling counts as sampled first when its first draw comes later: its storage is uploaded (what the Switch shows too) until that draw makes it GPU content (`gpu_owned` ends the tracking). The first four are logged (`written by the CPU before its first use, a sample (NVN2)`); `DM_VK_STORAGE_FIRST_USE=0` turns it off. The finding and the rule follow kartnative (pahorema/kartnative, MIT).
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md) 1.8.0 on the phone (m29, the title's desert road: flat beige ground and no water beside the road): its terrain tiles, 260x260 R16 height, RG8 material, RGBA8 and R11G11B10F colour and 68x68 RGBA16, `MINIMAL_LAYOUT`, in one `CPU_CACHED | GPU_CACHED` pool (flags 0x24), as kartnative found.

### Mapped-range flushes taken as uploads (`tex_flush_upload`)

- **Symptom:** a movie plays black (Age of Calamity: its intro movie under the "+ Skip" prompt).
- **Cause:** the decoder's NV12 output is copied by the game into textures in a CPU-visible pool and published with `nvnMemoryPoolFlushMappedRange`, which the host did not take as an upload.
- **Fix:** the profile key `tex_flush_upload`. Buffer textures stay out of that path: they are views onto the pool buffer.
- **Found on:** [Hyrule Warriors: Age of Calamity](../../titles/01002B00111A2000/README.md): a 1280×720 R8 and a 640×360 RG8 texture; the buffer texture kept out is a 1,048,576-texel R32F one.
- **Also found on:** [NieR:Automata The End of YoRHa Edition](../../titles/010056B015FE8000/README.md): the title background; the game note records the controlled comparison.

### CPU writes with no flush, caught by page protection (`tex_dirty_upload`)

- **Symptom:** magenta surfaces or missing light. A zero BC block decodes black.
- **Cause:** the game writes texels into a texture's storage after `nvnTextureInitialize` with no `nvnMemoryPoolFlushMappedRange` or `FlushTexels` over them, so neither the flush path (`tex_flush_upload` never marks them) nor `tex_init_fill` (which only takes `CPU_NO_ACCESS` pools) sees them, and they stay GPU-only with content 0. Tears of the Kingdom creates textures on zeroed memory and then fills them from the CPU (its cache maintenance runs natively). Writes to an uncached pool need no flush (FINAL FANTASY TACTICS); a game with no cache maintenance instruction at all gives the host no flush to take as the signal (The Great Ace Attorney Chronicles).
- **Fix:** profile key `tex_dirty_upload`. FINAL FANTASY TACTICS and The Great Ace Attorney Chronicles set it together with `tex_flush_upload`; with `tex_flush_upload` alone The Great Ace Attorney Chronicles stayed black.
- **Vulkan replay** follows ordinary sampled colour textures from their first read, including empty storage. This covers block-compressed formats and the `SPARSE` flag in an ordinary pool. A virtual pool uses its mapped pages instead. `DM_VK_STORAGE_FIRST_USE=1` omits the default extension to unflushed, uncompressed Switch 1 textures in cached pools. Set it to 0 to disable the first-sample rule. Explicit CPU writes, packaged layouts and linear textures have separate rules.
- **Sampled IMAGE textures** used to keep zeros or the initial upload after a later CPU fill. The flag permits a store. A sampled view or a direct read-only storage view can still be the first reader. In a CPU-uncached pool or an NVN2 CPU-cached pool, the renderer now follows these textures too unless they are `COMPRESSIBLE` or overlap a GPU writer. Tracking requires a live tracked span and `DM_VK_TEX_TRACK`. A writable binding or clear gives the GPU ownership. A newer overlapping draw through another image stops subsequent CPU uploads (`follow_ends` in `vka_tex.c`, the idea is [3decker-NX](https://github.com/3decker/3decker-NX)'s texture follow rule). An explicit flush can still start tracking eligible images through `DM_VK_FLUSH_FOLLOW`.
- **Long loads before submission.** `vka_tex_flushed` coalesces adjacent and overlapping ranges before growing the queue. Each of the two queues keeps space for 4,096 ranges. Any extra storage goes back at the next prepare. An image made after the flush can still match. If growth fails, the renderer marks only the live images overlapping the extra write and checks GPU ownership at prepare. New images still use `nvn_flushed` at first use. A full CPU edit list or an unavailable address index costs a scan of the live images. See `prepare/tests/vka_replay/cpu.inc`, `copies.inc` and `publish.inc`.
- **Check** with `test_vka_cpu_textures.py`. On Android, `DM_NVN_TEXINFO=WxH` logs initialization metadata. Use `DM_VK_ID_LOG` for the initial decision and `DM_VK_REUP_LOG` for tracked changes. Neither reports later changes to untracked guest storage.
- **Found on:**
  - [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md): the cave was magenta; the terrain draws sample two 121-layer ASTC 8×8 arrays (42 MB each) filled this way.
  - [FINAL FANTASY TACTICS - The Ivalice Chronicles](../../titles/010038B015560000/README.md): the UI reads its textures from `.tex` files the engine loads straight into a `CPU_UNCACHED | GPU_CACHED | COMPRESSIBLE` pool (flags 0xa2): 231 textures by the title screen, no packaged layout, no `WriteTexels`, no copies.
  - [The Great Ace Attorney Chronicles](../../titles/010036E00FB20000/README.md): a dialog box sampling 256x256 and 1024x256 textures of format 0x4d; storage that already held data at first use (226,555 of 262,144 bytes non-zero): no packaged layout, block-linear, in a 1000 MB `CPU_CACHED | GPU_CACHED | COMPRESSIBLE` pool (flags 0xa4). A log of the pool flushes, texture creations and file reads (temporary lines under `DM_NVN_LOG`) showed every `.tex` read into staging buffers (512 KB `ReadFile`s, none into the pool) and the texels copied by the CPU into the texture's storage; only the four linear 1024x64 text textures are flushed, every frame. `main` has no cache maintenance instruction at all.

### CPU staging recycled before a texture upload (`tex_copy_staging`)

- **Symptom:** a scene's first load draws overbright lighting or damaged textures, worst while its pipelines are being built (Catherine: Full Body's Night 2 landing).
- **Cause:** NVN reads a buffer → texture copy's source when the GPU runs the copy. The game's resource loader puts the CPU staging block back on its free list as soon as it has recorded the upload, and its resource thread writes the next texture there. On the Switch the GPU runs the copy right after the submit; the host runs it later, when the replay reaches it (the Vulkan replay's `vkCmdCopyBufferToImage` reads the guest memory when the GPU executes it), so the copy can read the next texture's bytes. Upstream traced a 512×512 BC1 effects texture: the right bytes at recording and at submission, other bytes about a second later at encoding.
- **Fix:** for the call site the profile names (`tex_copy_staging <main build ID>:<return address offset>`), the recording keeps the source bytes (`hle_nvn.c` `copy_keep`): it sizes the copy from the texture's format, the region and the command buffer's last copy strides, copies them into a host block and marks the record `DM_COPY_KEPT` with a `p_copy_kept` after the texture snapshot (`nvn_obj.h`). The Vulkan replay (`vka_exec.c` `copy_bt`) uploads those bytes from scratch memory instead of the guest address. A block lives as long as its record: it dies when the game gives out the command memory the record is in again (`hostseg_release`, as for host-lent segments) and is freed three frames later; live blocks are capped at 256 MB, past which a `[RED]` line says the copy reads guest memory again. Only a verified call site keeps bytes, since an ordinary copy may read what the GPU wrote earlier in the same submission. The record's guest address stays, so a capture (`DM_NVN_CAPTURE`) clears the bit in its copy. The graphics self-test checks the replay side: a kept copy writes the kept texel, not the guest bytes at its source.
- **Found on:** [Catherine: Full Body](../../titles/0100BF00112C0000/README.md#rendering) 1.0.1a. Not run on Android: no dump of the game was at hand.

### CPU staging recycled before a texture upload, in every game (Android)

- **Symptom:** a picture shows another picture's texels until the game loads it again: two pictures of Mario Kart World's menus in every session. The log has `staging uploads: this game reuses an upload's source before the replay reads it`.
- **Cause:** as in [the entry above](#cpu-staging-recycled-before-a-texture-upload-tex_copy_staging), without a call site in a profile.
- **Fix:** every game (`vka_staging.h`, `vka_worker.c` `stg_copy`, `DM_VK_STAGING_KEEP`). Each submission keeps the bytes of its uploads as they were at the submit, at most 128 MB of them, never a source the GPU writes. Mode 1 begins after two sources have changed, which leaves those two wrong. Mode 2, the default since 2026-12-23, begins with the first submission. An upload after an event wait can change between submission and the signal. Such uploads do not count towards learning reuse for the rest of that submission, even if the replay paused at the wait. Both modes still use kept bytes after the wait for a game already known to reuse sources.
- **Check:** `t_android_staging`. Ocarina of Time on the AYN Thor: the same speed with both modes.
- **Open:** Mario Kart World's menus with mode 2, and a game that streams while driving (Burnout Paradise).
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md).

### `ReadTexels` from guest memory and textures written after first use

- **Symptom:** a texture the game builds from CPU-filled textures read back with `nvnTextureReadTexels` comes out zero.
- **Cause:** `tex_dirty_upload` only marked such a texture CPU-written when the submit thread first resolved it, so `ReadTexels` on another thread before any draw returned the never-uploaded host texture: zeros. A texture filled after it was first bound was never marked at all.
- **Fix:** `mtl_read_texels` in `vka_tex.c` reads the texture from guest memory when it holds the content.
- **Found on:** [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md): the stone blocks and steps of the opening cave got no torch light (on the Switch they are grey stone lit warm on the side facing the torch; here they kept their texture and the ambient light but stayed black). Their fragment shader `54e8c08998050e79` takes its roughness from a 5120×5120 BC4 atlas (roughness = the square root of its red, packed into the upper six bits of blue in colour target 3, which the tile-light shaders read); the atlas was all zero, and roughness 0 gives no point light. TOTK fills 1024×1024 BC4 material textures from the CPU with no NVN flush, reads them back with `nvnTextureReadTexels` on its own threads before any draw uses them, and copies the blocks into the atlas, which itself is filled after it was first bound.

### `ReadTexels` on a texture of a sparse pool

- **Android:** A small `ReadTexels` or `ReadTexelsStrided` in a large virtual array could exhaust memory. The old reader gathered the entire virtual span and unpacked the whole level. If the gather allocation failed it could fall through to an inaccessible virtual address. `rt_sparse` in `vka_tex.c` gathers only intersecting 512-byte GOBs through the page table. Linear reads gather the requested row spans directly. The synthetic `test_sparse_read_texels_region` checks both layouts and a compressed block above 4 GiB. This does not change the GPU readback path.

### GPU copies into textures uploaded from their storage

- **Symptom:** a streamed texture's small mip levels hold another texture or zeros while its large levels are right (`texraw <serial>.<level>`), so surfaces sampled with a mip bias or at a distance show bright speckles, dark blotches and sharp detail where the Switch shows soft texture (Yoshi's felt), from the moment finer levels stream in (the opening going dark).
- **Cause:** the game fills a texture partly from the CPU and partly with GPU copies. Unreal's streamer re-creates a texture with more levels, copies the resident levels from the old texture on the GPU (`RHIAsyncReallocateTexture2D`: `nvnCommandBufferCopyTextureToTexture`, a level at a time) and writes the new, finer levels from the CPU. The host uploads a CPU-written texture whole from its storage, where the copied levels were never written: they held what the pool had there before.
- **Check:** `t_nvn` 6c3 checks region and whole-level copies between textures of different block heights (RGBA8, BC1) and from a strided buffer, byte for byte against a level round trip.
- **Found on:** [Yoshi's Crafted World](../../titles/01006000040C2000/README.md): the Yoshis' 1024² DXT1 base colour and BC5 normal textures, 11 levels; level 4 of one held a pink felt texture, of the others zeros; the speckles began when the opening went dark.

### Render passes into textures uploaded from their storage

- **Symptom:** what the GPU drew into a texture is lost later: a texture re-created from the same memory, or one the game moved with `memcpy`, comes out zero; on the Switch it holds the drawing. Tears of the Kingdom: the grass of a meadow is drawn with no length and the ground under it goes dark, a few seconds after loading, tile by tile around Link.
- **Cause:** a texture the host uploads from its storage (a packaged layout, CPU-written: a flush over its range is enough) can also be a render target. The hardware's render pass writes the storage; the host's wrote only the host texture, and the storage kept what it held before. Tears of the Kingdom creates the normal maps of its terrain tiles (260×260 RG8, 9 levels, `MINIMAL_LAYOUT`, in a `CPU_CACHED | GPU_CACHED` pool) on zeroed memory, flushes a range covering them (which made them CPU-written), then draws each level. Its resource defragmentation (`main+0x5bc988`, terrain resources with the magic `TERA`) later moves each tile with `memcpy` and re-creates the texture at the new address: uploaded from there, the tile was zero. The grass vertex shader scales each blade by how flat the ground is, from that normal map: a zero normal is horizontal, so every blade got length 0, and the terrain's lighting lost its normals too. The 226 tiles drawn at loading were moved within the first half minute; the 410 the defragmentation created afterwards were never drawn again.
- **Fix (Android):** the chain is tracked from its first use and its texels are written back in the submission that draws them ([Tracing mipmapped textures across storage changes](rendering.md#tracing-mipmapped-textures-across-storage-changes)). Until January 2027 `storage_mode` (`vka_tex.c`) did that for Switch 2 games only, though nothing in it depends on the console; a player's log of this game has the line `texture serial … 260x260 format 0xd: the CPU wrote its storage after the GPU drew it, uploaded`, the game's move over a drawn tile. Not run in this game yet.
- **Check:** group `movedmips` of `t_vk_nvn.c` draws nine levels, moves the storage with `memcpy` and reads a texture at the new place: every level was 0 without the change. `test_vka_cpu_textures.py` checks the rule.
- **Found on:** [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md): meadows lost their grass and went dark within half a minute of loading.

### Sampled textures in a sparse pool uploaded through the page table

- **Symptom:** textures that should hold CPU-written data come out magenta (ASTC's error colour) or black.
- **Cause:** textures in the sparse virtual pool hold what the CPU wrote into physical pages before mapping them: the streamed textures (flag 0x20, packaged layout) and plain sampled ones with no packaged layout. The replay took the plain ones for GPU textures, so their copies stayed 0.
- **Fix:** a sampled texture in a sparse pool (not a render target, image, linear or buffer texture) is now uploaded like a packaged one, through the pool's page table ([Textures read through a 4 KB page table of a sparse pool](#textures-read-through-a-4-kb-page-table-of-a-sparse-pool)).
- **Found on:** [Monster Hunter Rise](../../titles/0100B04011742000/README.md): the hunter's innerwear (ASTC 6x6) came out magenta and the face black.

### Dirty-page ranges of pools that share a host page

- **Symptom:** some textures are re-uploaded every frame (several MB per frame).
- **Cause:** the dirty-page tracker registers each memory pool rounded to 16 KB host pages, but NVN pools are only 4 KB aligned, so neighbouring pools share their first / last host page and one address can lie in several registered ranges. Taking the first range that contains an address judged textures in the second pool untracked (always dirty), released only one range on a write fault, and could unregister the neighbour when a pool was destroyed.
- **Fix:** `nvn_dirty.c` now uses the range that holds the whole span, releases every range covering a faulting page, and removes a range by the pool's exact start.
- **Found on:** the source names no game.
- **Check:** `t_dirty_slots` covers it.

### Cached dirty-range lookups with overlapping pools

- **Symptom:** sparse-texture checks spend substantial submission CPU time searching thousands of memory pools; a cache that returns any containing live range instead can miss writes to a shared host page and leave texture content stale.
- **Cause:** each sparse physical run calls `nvn_dirty_since`, and `find_span` scanned every registered range from slot zero (Mario Kart World has about 5,000 pools). After host-page rounding several ranges can hold one span ([Dirty-page ranges of pools that share a host page](#dirty-page-ranges-of-pools-that-share-a-host-page)), but only the one that was protected has its writes stamped: a never-protected neighbour can still have generation zero. A cache that changes which range wins therefore changes correctness (upstream's "last range found" shortcut did), and reusing an earlier slot can change the first match even while a cached later range stays live.
- **Fix** (`nvn_dirty.c`): each thread keeps its last eight selections, each with the bounds that made every earlier live range fail that lookup; a hit must keep failing them as well as fit the selected range, so it is the scan's own answer. Registration and retirement bracket their changes with an odd epoch, and every thread drops entries from another epoch, slot reuse included. Only descriptors and copied bounds are cached, never page generations or clean / dirty answers; the fault path is unchanged.
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md): its slow-run sample reaches the scan through sparse-texture checks (upstream PR #1227). The missed write is reproduced by the CPU fixture, not by a gameplay image.
- **Check:** `t_dirty_slots`: both orders of adjacent pools sharing a host page, a cached later range superseded by an earlier reused slot on another thread, and retirement of a cached match. The pool offsets are a quarter host page, so the cases hold on 4 KB pages as well as 16 KB ones.

### Writes beside a packaged texture in a shared host page

- **Symptom:** packaged textures re-uploaded at every use with unchanged content; upload staging and frame times rising.
- **Cause:** the game keeps each texture of its models in a memory pool of its own, the pool's storage 4 KB after its own object, in the same 16 KB host page, and writes there every frame. The dirty-page tracker marks whole host pages, so every such texture counted as changed at each use; hashing showed every re-uploaded content unchanged.
- **Found on:** [Pokémon Sword](../../titles/0100ABF008968000/README.md): 73,232 re-uploads in 70 s from a save, 12 GB of upload staging in 8 minutes, frame times rising to 75 ms.

### Dirty-page tracker race and early stalls

- **Symptom:** about one run in four stalled early (around the opening movie or the title), with no log output, not even the time-limit report.
- **Cause:** two candidates. First, the stalls happened before the real thread pause for IL2CPP's GC ([Pausing threads and reading their context for garbage collectors](threads.md#pausing-threads-and-reading-their-context-for-garbage-collectors)): without the pause the collector ran while other threads kept changing the heap. Second, fixed later: a race in the dirty-page tracker (`nvn_dirty.c`, ported from d2r-mobile) could leave a page read-only while marked writable, so a game thread writing it spun forever in the fault handler; Engage's movie decoder writes frames into texture storage from a host thread while the replay thread protects pages.
- **Fix:** the thread pause for the GC, and the tracker race fixed; `runtime/vulkan/tests/t_dirty_race.c` reproduces the race.
- **Found on:** [Fire Emblem Engage](../../titles/0100A6301214E000/README.md): probably fixed; since the pause, 12 runs (eight of them 200 s runs through the movie and title, four of 330 to 850 s) have not stalled once, where one in four used to.

### Dirty-page writes missed during upload

- **Symptom:** a CPU-written texture stays stale after later writes; letters can be missing from a glyph cache.
- **Cause:** a protect skipped a page another thread was unprotecting, leaving it writable with a generation already covered by the upload stamp. Taking the stamp after protecting, or setting the cached last-check generation after the upload, could also cover a fault whose bytes arrived after the read. Separately, an unprotect advanced the global clock before publishing the page generation: a checker could cache a clean result in between and never scan again once the page became writable. Both the page-fault path and batched host pre-write path had that publication window.
- **Fix:** take the stamp before protecting and reading, and start the last-check generation at that stamp. Finish any pending protection run before waiting for a BUSY page, then retry that page. Both unprotect paths use `stamp_page` to publish the page generation and advance the global clock once more afterward, invalidating checks that ran before publication. These are general tracker and cache rules, with no game-specific gate.
- **Found on:** [Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md), ported through [PR #197](https://github.com/seedds/nxnative/pull/197). The missing-letter symptom has not been reproduced in nxnative; the tracker failures are reproduced locally by the regression tests.
- **Check:** `t_dirty_race` covers the BUSY-page retry, stamp ordering, and a check between clock allocation and generation publication in both unprotect paths. The publication cases fail on main; the batched case also fails with the original PR applied.

### A retired pool remains read-only

- **Symptom:** a host system call writing into storage after its NVN pool was finalized fails with `EFAULT`; a direct write can fault after the tracker stopped owning the page.
- **Cause:** `nvn_dirty_protect` found a live range without holding the slot mutex. Pool retirement could restore its pages to writable and mark the range dead before protect changed the page state to BUSY. Protect then set the retired storage read-only, with no live range left to release it. In the same window a new pool could reuse the slot, and protect would then compute its pages from the new pool's base and state array.
- **Fix:** hold the pool-slot mutex across protect's lookup, page-state transitions and final `mprotect`. Pool creation and retirement already hold that mutex. The page-fault and host pre-write paths still take no slot mutex, so they can finish a BUSY transition while protect waits.
- **Found on:** code review of the shared tracker, from a fork's compatibility commit `587d5206` ported through [PR #686](https://github.com/seedds/nxnative/pull/686). No game is known to hit it: a game normally finalizes a pool only after the GPU is done with it.
- **Check:** `t_dirty_retire_race` retires the pool between protect's lookup and its first page-state exchange, then reads 16 bytes into the pool with `read()`. Without the fix, retirement completes first and the read fails with `EFAULT`; with it, retirement waits for protection, unregisters the pool and the read returns 16. `t_dirty_race` and `t_dirty_slots` cover page-state publication and shared / reused pool slots.

## NVN entry points

### Sampler builder queries leave renderer state unread

- **Symptom:** `[RED] NVN unimplemented function called: nvnSamplerBuilderGetLodBias`, `nvnSamplerBuilderGetCompare`, `nvnSamplerBuilderGetBorderColor`, `nvnSamplerBuilderGetMaxAnisotropy` or `nvnSamplerBuilderGetReductionFilter` during renderer setup.
- **Cause:** the setters stored these values, but the builder getters still reached the generic unimplemented handler. Output parameters were left untouched, and scalar results did not follow the getters' float or enum return signatures.
- **Fix:** the five getters read the builder's current sampler parameters through their typed NVN entry points, including the values restored by `SetDefaults`.
- **Found on:** [Digimon Story Time Stranger, issue #872](https://github.com/seedds/nxnative/issues/872), whose reporter identified these calls before an early crash. No repository profile exists yet. Archive extraction and rendering are separate unresolved parts of that report; these getters alone do not establish that the game runs.

### Integer sampler border colours

- **Symptom:** `[RED] NVN unimplemented function called: nvnSamplerBuilderSetBorderColorui` during renderer initialization.
- **Cause:** the integer setters were missing. Converting their inputs to float at the setter also lost low bits above 2²⁴, so distinct border colours could compare equal.
- **Fix:** store the four words and their type in the sampler state. Both builder and initialized sampler return exact integer channels through the matching getters. Convert to numeric floats at pool registration for the existing fixed border choices. This preserves opaque black and opaque white for integer zero and one. Arbitrary integer borders still need backend support.
- **Found on:** [FINAL FANTASY X/X-2 HD Remaster](../../titles/0100BC300CB48000/README.md), launcher and both games.
- **Check:** `t_nvn` invokes both setters through the real entry-point lookup and checks exact readback, adjacent large unsigned values, signed extremes and numeric float readback.

### Bound handles are the driver's 32-bit words

- **Symptom:** `[RED] sampler ID 4096 not registered` (or another ID past the sampler pool), once, from the first frames on.
- **Cause:** NVN's texture, separate texture and sampler handles are 64-bit, but the driver writes each bound one into the c2 handle table as a 32-bit word (texture ID in bits 0-19, sampler ID in bits 20-31), so the GPU never sees the upper half. The host kept the whole 64 bits of the handles of `nvnCommandBufferBindTextures`, `BindSeparateTextures`, `BindSeparateSamplers` and `BindImages`, and took the sampler ID as the handle shifted right by 20. EA SPORTS FC 27 binds separate textures with bit 32 set (`0x1000001d1`, texture 0x1d1): a shader that takes its sampler from that combined word got ID 4096, where the GPU reads sampler 0. The single `nvnCommandBufferBindTexture` record already read its handle as 32 bits.
- **Fix:** `bind_handles` (`hle_nvn.c`) keeps the low 32 bits of each handle before it moves the IDs to the part of the host's table of the pool the command buffer bound (which may then pass 12 bits).
- **Found on:** [EA SPORTS FC 27](../../titles/0100C49025D3E000/README.md), at the title and in the menus.

### Version and capability checks that fail quietly

- **Symptom:** device / subsystem setup returns quietly and the next stage never starts.
- **Cause:** a version or capability check failed (NVN API version, a feature query).
- **Check:** compare what the game queries with what the host answers. Two cases follow: [The device's API version](#the-devices-api-version) and [Newest GPU code version reported by the driver](#newest-gpu-code-version-reported-by-the-driver).
- **Found on:** every game (general).

### The device's API version

- **Symptom:** a null-pointer crash early in `nnMain`, right after NVN setup should have happened (Super Mario 3D World + Bowser's Fury, `main+0x759e08`: the device singleton `main+0x1a28ea0` is still null).
- **Cause:** the game checks `nvnDeviceGetInteger(API_MAJOR / API_MINOR)` for major == 53 and minor ≥ 313 (`main+0x711c88`) and quietly skips creating its device otherwise.
- **Fix:** the reported version follows the SDK (`hle_nvn.c` `nvn_api`, 53.313 for SDK 10 and older, 55.15 for later ones, Mario's requirement). The profile key `device_api` overrides it. NVN 53 also brings `nvnQueueAcquireTexture` (the queue waits instead of a sync object), `nvnSamplerCompare` and debug groups. Android records [debug markers](#debug-group-labels-on-older-games).
- **Found on:** [Super Mario 3D World + Bowser's Fury](../../titles/010028600EBDA000/README.md) (SDK 10); [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (needs 55.15).

### Debug group labels on older games

- **Symptom:** Android crashes in `strnlen` from `engine_marker` near the start of a game, sometimes with a fault address of zero.
- **Cause:** plain `nvnCommandBufferPushDebugGroup` on the older SDK takes its label in x1, like plain Insert. Reading x2 as the label picked up a register the caller did not set for this call. The Android host passed that value to `strnlen`.
- **Fix:** `plain_marker` in `hle_nvn.c` takes the older label from x1 and supplies domain zero. NVN2 and the older Static and Dynamic forms use w1 for the domain and x2 for the label. `engine_marker` copies through the platform reader, one page at a time. It records only a complete string within the method limit. Pop needs no label.
- **Found on:** [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md).
- **Check:** `runtime/tests/test_nvn_commands.py` tests both calling conventions, retained text, page boundaries and unreadable labels.

### Newest GPU code version reported by the driver

- **Symptom:** null read at `main+0xb8462c` right after the first two textures, called from `main+0x670eb0` (Bayonetta 3), or cleanup crashes at `main+0x9c0d1c` after shader initialization fails (ASTRAL CHAIN).
- **Cause:** not the fault itself: `nnMain`'s start-up (`main+0x6705c0`) returns false when any of its 30 steps fails, the game then skips its main loop and goes straight to shutdown, and the shutdown walks a pool (`main+0x4efce70`) whose initialization (`main+0xb840d0`) came after the failed step. `DM_PROBE` on each step's entry (lldb was unavailable: developer mode off) showed the last one entered, `main+0x69c698`, the built-in shaders of `shader2.dat` (`hwfillcolor`, `hwshaderpf`, …), and probes inside it the step that failed: creating a shader from its object (`main+0xd0d998`). The engine checks each shader object's GPU code version (byte 6 major, byte 7 minor of the object) against the driver's range (`nvnDeviceGetInteger` 0x2E–0x31: newest major, oldest major, newest minor, oldest minor) and refuses newer code; the host reported 1.14, the table measured on Super Mario Odyssey's SDK 7 driver, and `hwfillcolor.vso` is 1.15 (the game's objects run from 1.9 to 1.16).
- **Fix:** report the translator's supported GPU-code range, through 1.16, independently of the linked SDK. Precompiled shaders can come from a newer compiler: ASTRAL CHAIN links SDK 6.4 but ships 1.15 objects, defeating the earlier SDK-based floor. Keep the additional floor from a GLSLC the game carries (`hle_nvn.c`; that GLSLC check: [GLSLC GPU code version against the driver's range](shaders.md#glslc-gpu-code-version-against-the-drivers-range)). `t_nvn.c` checks the advertised range even without a loaded SDK.
- **Note:** a wider range only lets more shaders pass such checks.
- **Found on:** [Bayonetta 3](../../titles/01004A4010FEA000/README.md) (SDK 13.3.2, PlatinumGames' engine); [Catherine: Full Body](../../titles/0100BF00112C0000/README.md) (its GLSLC 8.2.1 set the earlier SDK 8 value); [Super Mario Odyssey](../../titles/0100000000010000/README.md) (the table's 1.14); [ASTRAL CHAIN](../../titles/01007300020FA000/README.md) (SDK 6.4, precompiled GPU code 1.15).

### The Switch 2's device values

- **Symptom:** none seen: a Switch 2 game asking `nvnDeviceGetInteger` got the Tegra X1's values (measured on a Switch 1), and items past 0x5F answered 0 with a red line.
- **Cause:** NVN2 is compiled into the game's own `sdk`, and its answers differ: the procedure table's `DeviceGetInteger` calls a switch over the items (Donkey Kong Bananza's sdk 20.5.19: `sdk+0x5d9960`, items 0 to 0xA9, the default 231) that falls back on a table lookup (`sdk+0x5c0a20`). The item numbers are NVN's (API 231.30 at 0 / 1, GPU code 201.0 to 201.17 at 0x2E to 0x31, 201 = 0xc9, the version of its shaders' control sections). Ampere's differ from the X1's in 32 vertex bindings and attributes, 1,024 compute threads, an unbounded dispatch width, 16 texture levels, 16 KB scratch granularity, and 2 KB shader code padding (both answer 32 separate sampler bindings), and items 0x69 to 0xA9 are new. Seventeen items come from the device's own GPU description at run time (scratch scale factors, L2 size, texture layers and sizes, linear stride alignment, pool page size and others), which the binary cannot give.
- **Fix:** `g_devinfo2` (`hle_nvn.c`), taken for an SDK with the Switch 2's spec (`dm_sdk_ounce`): NVN2's constants, read statically, except vertex bindings and attributes, which stay 16, all the host's tables hold. The run-time items take the X1 table's value where it has one and otherwise answer 0 with a red line.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md): plays as before with the new values (a 6,900-frame run at 60 fps, no red line).
- **Note:** the switch's own constants move with the SDK (API 231.30 and GPU code minor 17 in 20.5.19; 231.39 and 20 in 21.4.4), and games check them: Splatoon Raiders (upstream nxnative) requires minor 39 or more and otherwise creates no graphics system (`main+0x31b86b0`), and so does [Mario Kart World](../../titles/0400C3F00006E000/README.md) 1.8.0 (SDK 21.4.0, `main+0xdd0890`: major 231 and minor >= 39, or no graphics system; with 231.30 the global it creates stayed 0 and the main thread read it at `main+0x69c020`, 2 s into `nnMain`, on the phone). So the host reads them from the game's own `sdk` (`dm_sdk_nvn2_item`, `loader.c`), and `g_devinfo2` holds the newest seen for what it cannot read.

### Separate sampler bindings per stage

- **Symptom:** a SIGSEGV on the game's `Renderer` thread a few seconds into loading, before the first frame, at `main+0x1aa90ac` (Frostpunk 1.0.1): a virtual call through an object whose first words are floats (±1.0, a quad's vertices), with the slot argument 64.
- **Cause:** `nvnDeviceGetInteger` answered 4096 for item 0x5F, `SEPARATE_SAMPLER_BINDINGS_PER_STAGE`, a guess from the sampler pool's size: the table measured on a Switch (Super Mario Odyssey's SDK) ends at 0x5E, and the host answered 0 with a red line for 0x60 to 0x68 but 0x67. Frostpunk's renderer keeps a binding table of 32 slots per stage, takes its slot count as min(0x5E, 0x5F) (`main+0x1aa68d4`, then min(128, 4096) = 128) and clears that many slots each frame (`main+0x762f50`), so it wrote 96 slots past the table and released whatever object pointers lay there.
- **Fix:** `g_devinfo` (`hle_nvn.c`) takes 0x5F to 0x68 from the Switch's own driver. The NVN linked into a game's `sdk` answers the items it does not read from the device from a table of constants, items 2 to 0x68 and 0 past them (SDK 19.3: Metroid Prime 4's `sdk+0x4a3cb0`, Pokémon Legends: Z-A's `sdk+0x4a3820`, read statically; both alike, and they agree with the measured items). 0x5F is 32, as NVN2's; 0x60 to 0x68 are 65535, 1, 32 (0x62: the driver reads it from the device, `+0xbc`, which `nvnDeviceInitialize` copies from the GPU description the system gives, `+0x228` (`sdk+0x4b7f30`, `sdk+0x4b34e4`); the table's 32 is the X1's, as on 0x2B, 0x2D and 0x38, where the table and the device both answer and the table holds the measured values), 256, 16, 65535, 65535, 256 and 16383. `t_nvn.c` checks 0x5E, 0x5F and the new items.
- **Found on:** Frostpunk (`0100B1C0249B4000`, SDK 20.5.19, 11 bit studios' Liquid engine).

### Extensions fetched by name and called unchecked

- **Symptom:** a jump to pc=0 right after the NVN bootstrap loader (`lr=main+0x37fe930`, `[RED] NVN address lookup of an unknown name: nvnSetExternalDebuggerEnabledNVX`).
- **Cause:** the game fetches an NVX extension of the SDK 8 driver by name and calls it without checking the pointer. Unknown names return null, as the real driver does for a name it lacks; this one the driver has.
- **Fix:** it joins `runtime/nvn/names.txt` (thunks regenerated with `gen_protos.py`; no prototype in `nvn.h`, so `NVN_NOPROTO`) as a no-op.
- **Found on:** [Super Smash Bros. Ultimate](../../titles/01006A800016E000/README.md) (13.0.5).

### NVN entry points on the big host stack

- **Cause:** the render thread's stack is small and overflowed inside `nvnQueueSubmitCommands`.
- **Fix:** all implemented NVN functions except the `nvnCommandBuffer*` recording calls run on the per-thread 512 KB host stack (`nvn_big_entry` in `nvn_entry.S`). The general mechanism (`dm_bigstack_enter`, and `HLE_FORCE_BIG` for the file system hooks): [Host calls on small guest stacks](memory.md#host-calls-on-small-guest-stacks).
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md).

### State read back through NVN getters

- **Symptom:** red `NVN unimplemented function called` lines for `nvnColorStateGetBlendEnable`, `nvnBlendStateGetBlendFunc`, `nvnPolygonStateGetCullFace`, `nvnDepthStencilStateGetDepthTestEnable`, `nvnBufferBuilderGetSize`, `nvnTextureBuilderGetWidth`, ….
- **Cause:** Trinity builds its pipeline states from state objects it reads back; the red-reporting stub returned whatever was in x0, the object's address, so a blend enable or depth test read as on and a texture builder's width as an address.
- **Fix:** the getters read the packed state objects (`hle_nvn.c`); the multisample setters the host lacked (alpha-to-coverage dither, raster samples, coverage modulation and coverage-to-colour) are recorded in fields `ms_st` already had.
- **Found on:** [Pokémon Legends: Z-A](../../titles/0100F43008C44000/README.md) (19.3.11, Game Freak's Trinity engine; one boot).

### Device getters that were red stubs

- **Fix:** `nvnDeviceGetWindowOriginMode` and `nvnDeviceGetDepthMode` were red stubs: the game sets neither mode and reads both. `nvnDeviceGetTexelFetchHandle` returns the texture ID with sampler 0.
- **Found on:** [Pokémon Sword](../../titles/0100ABF008968000/README.md) (SDK 7: the window origin and depth modes); [Monster Hunter Rise](../../titles/0100B04011742000/README.md) (SDK 11: `nvnDeviceGetTexelFetchHandle`).

### Pool size getters, texture address and command memory size

- **Symptom:** an abort in device setup when `nvnTexturePoolGetSize` / `nvnSamplerPoolGetSize` returned 0.
- **Fix:** implemented: `nvnTexturePoolGetSize` / `nvnSamplerPoolGetSize` and their memory pool / offset getters; `nvnCommandBufferFenceSync`, which Unreal's RHI records in its command buffers ([Fence syncs recorded in command buffers](#fence-syncs-recorded-in-command-buffers)); `nvnTextureGetTextureAddress` (pool address + offset, as `nvnMemoryPoolGetBufferAddress`); `nvnCommandBufferGetCommandMemorySize` (used + free, as in NVN; `GetCommandMemoryFree` is what is left in the current segment).
- **Found on:** [Octopath Traveler 0](../../titles/01005270232F2000/README.md) (the pool getters and `nvnCommandBufferFenceSync`, new with Unreal); [DRAGON QUEST XI S](../../titles/01006C300E9F0000/README.md) (Unreal Engine 4.18: `nvnTextureGetTextureAddress`, `nvnCommandBufferGetCommandMemorySize`).

### Builder storage getters

- **Symptom:** `[RED] NVN unimplemented function called: nvnTextureBuilderGetMemoryOffset`, then `nvnTextureBuilderGetRawStorageClass`.
- **Cause:** the renderer reads a texture builder's storage back before it initializes the texture; the host had the texture's getters (`nvnTextureGetMemoryPool` / `Offset` / `RawStorageClass`) but not the builders'.
- **Fix:** the texture, buffer and event builders return the pool and offset `SetStorage` stored (the pool getters return its address, as `nvnTextureGetMemoryPool` does; the [buffer and texture query declarations are now corrected](#builder-queries-return-pointers-and-retained-state); the event queries still use `NVN_NOPROTO`). On Android the builder and texture report the raw class from their respective flags and format. Linear and linear render targets always return 1. Otherwise the unset format returns 0, stencil8 and depth16 return 3, both depth24 formats return 4, and depth32F with stencil returns 5. Other formats, including depth32F alone, return 2. The full storage class and virtual pool mappings are separate.
- **Found on:** [EA SPORTS FC 27](../../titles/0100C49025D3E000/README.md) (SDK 22, Frostbite's NVN renderer NRO).

#### Android full storage class

On Switch 2, `nvnTextureBuilderGetStorageClass` and `nvnTextureGetStorageClass` use the format, target, flags and saved device mode. A linear target or buffer returns `0x100`. Tiled classes use `0x100` plus the memory kind with kind 6 normalized to zero. Device flag `0x10000` selects `0x300` plus the original tiled kind. Resetting the builder keeps the device mode. An initialized texture keeps its own mode and effective layout. Switch 1 retains the existing zero result.

The lookup assumes normal GA10F kind availability and compression support. Alternate hardware overrides remain unverified. The result can affect a caller's pool choice. Android virtual mappings still ignore this class. The [storage test](../../runtime/tests/test_nvn_commands.py) checks mode changes, format families, compression and linear precedence.

### Texture view comparison and builder offsets

- **Symptom:** the game asks for `nvnTextureViewCompare` and `nvnTextureBuilderGetViewOffset`. Earlier stubs did not distinguish different views or supply a subresource offset.
- **Cause:** the renderer compares optional view properties and queries the byte offset of a view before initializing its texture.
- **Fix:** compare the initialized view fields, including their presence bits. Use the same level and layer offset calculation for a builder and an initialized texture. An unspecified view starts at offset zero.
- **Found on:** [Kirby Air Riders](../../titles/040077201BE50000/README.md).

### `Map` of a pool without CPU access returns NULL

- **Symptom:** a recorded `CopyBufferToBuffer` whose destination is 0 as a match loads.
- **Cause:** NVN maps a buffer or pool created with `NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS` to NULL, and the game depends on it: Frostbite's renderer (`OpcodeCopySubresource` in `Engine.Render.Core2.PlatformNvn.nro`) takes a buffer's GPU address as `nvnBufferGetAddress + (its data pointer − nvnBufferMap)`, with a null data pointer for a GPU-only buffer. The host's storage is CPU memory, and its `Map` returned the same pointer `GetAddress` does, so the sum came to 0 (traced to a `BufferMap` of a pool with flags `0x21`, CPU_NO_ACCESS | GPU_CACHED, right before the copy).
- **Fix:** `nvnBufferMap` and `nvnMemoryPoolMap` return NULL when the pool has no CPU access, as in NVN (`hle_nvn.c`). The host's own accesses to the storage go through the pool, not through `Map`.
- **Found on:** [EA SPORTS FC 27](../../titles/0100C49025D3E000/README.md) (SDK 22): the first match load.

### CPU mappings and physical backing pools

- **Symptom:** `MemoryPoolMap` or `BufferMap` returns a writable pointer for a virtual GPU range; a buffer initializes directly on a physical backing pool.
- **Cause:** the host uses one address for CPU access, GPU storage and virtual aliases. The [`CPU_NO_ACCESS` check](#map-of-a-pool-without-cpu-access-returns-null) did not also exclude virtual ranges, and buffer initialization accepted physical backing pools. A virtual pool has a GPU address but no CPU mapping; its physical backing can have a CPU mapping of its own.
- **Fix** (`hle_nvn.c`): `pool_cpu_map` excludes `CPU_NO_ACCESS` and `VIRTUAL` pools, and `BufferMap` adds the buffer's offset only to a non-null mapping. `BufferInitialize` rejects a `PHYSICAL` pool and clears the object on failure, as the driver does. The host's own accesses to the storage keep going through the pool.
- **Found on:** synthetic mapping and initialization tests (upstream PR #1285); no game-specific crash is claimed.
- **Check:** `t_nvn.c` (`pool_access`): both mapping entry points with a nonzero buffer offset, the GPU address of CPU-inaccessible storage, the physical backing's mapping, and a virtual pool before and after it maps physical pages.

### Buffer flushes publish the corresponding pool range

- **Symptom:** a CPU-cached buffer holds texture pixels, but a texture sharing its storage reads back as zeros after `nvnBufferFlushMappedRange`.
- **Cause:** the host treated the buffer flush as a no-op because memory is unified. The host's textures can be separate copies of that memory (Vulkan images), and the no-op bypassed both the first-use flush tracking (`nvn_flushed`) and the texture-upload tracking of flushed ranges. A buffer flush names a range relative to its buffer, so the buffer's offset in its pool is added before it reaches the pool.
- **Fix** (`hle_nvn.c`): `nvnBufferFlushMappedRange` forwards to `nvnMemoryPoolFlushMappedRange` with the buffer's pool offset plus the requested offset, and the same size, under the pool flush's lifetime, virtual-pool and upload rules.

### Native NVN defaults

- **Symptom:** a default sampler selects mipmaps unexpectedly; a builder reset loses the assigned device or reports another initial state than NVN's.
- **Cause:** `SamplerBuilderSetDefaults` used OpenGL's minification filter and minimum LOD. Pool defaults cleared the device and left the flags zero; texture dimensions started at one; alpha-to-coverage dithering started off.
- **Fix** (`hle_nvn.c`): NVN's defaults. Linear minification and magnification without mip filtering, LOD clamp `[0, 1000]`; pool flags `CPU_NO_ACCESS | GPU_CACHED` (`0x21`) with storage and size cleared and the device kept; texture dimensions unset (`0`; the layout and the Vulkan image read a zero as 1) with one level; alpha-to-coverage dither on. The dither changes what the state reads back, not how the host draws.
- **Found on:** synthetic tests through the public entry points (upstream PR #1285); no game-specific visual result is claimed.
- **Check:** `t_nvn.c` (`native_defaults`).

### Builder queries return pointers and retained state

- **Symptom:** querying a configured builder logs `[RED] NVN unimplemented function called`, or returns a null storage or device pointer.
- **Cause:** nine pure queries were still stubs. The header also declared `MemoryPoolBuilderGetMemory` as returning `void`, and the buffer and texture builders' `GetMemoryPool` as returning a whole `NVNmemoryPool`, not the pointer native NVN returns in one register.
- **Fix:** the declarations are corrected in `runtime/gpu/nvn.h` and `nvn_protos.h` regenerated (`gen_protos.py`). Implemented: the device builder's flags; the memory-pool builder's device, memory, size and flags; the buffer, texture and sampler builders' device; the texture builder's packaged-data pointer. Each reads the builder's state, including the device kept and the storage cleared by `SetDefaults`.
- **Found on:** synthetic tests through the public entry points (upstream PR #1285).
- **Check:** `t_nvn.c` (`builder_queries`), through the signature-checked types and the public procedure lookup.

### Android program and object queries

- **Symptom:** Querying a configured object reports an unimplemented function, returns zero or leaves output fields untouched.
- **Cause:** Six getters were missing. The callback data getter also had a void return type, losing the caller's pointer.
- **Fix:** The event builder returns its pool and full byte offset. The texture builder writes the three packaged layout fields in one word and reports whether a layout was supplied. The sample grid follows the larger of the color and raster sample counts. The command buffer returns the stored callback data pointer.
- **Programs** · Read the published control snapshots under the table lock. A declared 208-byte effect control fills the first 208 bytes of the 216-byte snapshot. Its final eight bytes remain zero to keep the common record format. A device compute stage in mode 1 includes 304 bytes of overhead and rounds up to 256 bytes. A captured NVN2 fragment stage selects 32, 24 or 6 according to its two flags. Other control formats have no verified subtile calculation. A zero result means the query has no supported stage. Device-generated work and explicit subtile overrides are separate operations.
- **Found on:** Android synthetic tests through the public procedures in `t_nvn.c` (`object_queries`, `program_queries` and `control_sizes`). Live callers and other device layouts remain open.

### NVN calls that were red stubs

- **Symptom:** red stub lines for NVN calls.
- **Fix** (`hle_nvn.c`):
  - `nvnDeviceSetIntermediateShaderCache`.
  - `nvnCommandBufferDiscardColor`: a discarded target is undefined, so keeping its content is correct.
  - `nvnWindowGetCrop`: read back every few frames; before any `SetCrop` it is the whole first window texture.
  - `nvnSamplerBuilderGetLodClamp`.
- **Found on:** [The Great Ace Attorney Chronicles](../../titles/010036E00FB20000/README.md) (SDK 10.4.1: the first two), [Bayonetta 3](../../titles/01004A4010FEA000/README.md) (SDK 13.3.2: the two getters).

### `nvnDeviceRegisterFastClearDepth` is a hint

- **Fix:** `nvnDeviceRegisterFastClearDepth`, a hardware hint, returns success instead of reaching the red stub.
- **Found on:** [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md).

### SDK 8 window and copy-stride entry points

- **Symptom:** `nvnWindowGetPresentInterval`, `nvnCommandBufferSetCopyImageStride` missing.
- **Fix:** implemented (the latter is the layer stride of texture ↔ buffer copies).
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md) (SDK 8.2.0).

### Images registered on their own

- `nvnTexturePoolRegisterImage` writes the same table as `RegisterTexture` (image handles are pool indices).
- **Found on:** [Hyrule Warriors: Age of Calamity](../../titles/01002B00111A2000/README.md).

### Image bindings supply shader-write intent

- **Symptom:** `[RED] texture bound to an image slot lacks the shader-write usage`, and compute image writes go to a dummy texture.
- **Cause:** A render texture may instead have only `COMPRESSIBLE`, then its descriptor be used in a shader image slot. Snowdrop writes these descriptors with `RegisterTexture`, not `RegisterImage`. Its depth-conversion compute shader `cf5ba107e29b51f4` gathers from a depth texture and unconditionally writes four pixels per invocation to a 256×256 R16F texture whose flags are `0x8`.
- **Fix:** [Textures bound as shader images without the image flag on the Vulkan replay](rendering.md#textures-bound-as-shader-images-without-the-image-flag-on-the-vulkan-replay).
- **Found on:** [Mario + Rabbids Sparks of Hope](../../titles/0100317013770000/README.md) (SDK 13.3.5, Snowdrop).

### Plural texture binds, builder-registered samplers, strided texel writes, device item 0x67

- `nvnCommandBufferBindTextures` (the plural of `BindTexture`), `nvnSamplerPoolRegisterSamplerBuilder` (a sampler registered from its builder), `nvnTextureWriteTexelsStrided` (`WriteTexels` with row and image strides) and device item 0x67, which the game reads before every program it loads and uses as the alignment of its copies of the shader (256, the driver's own constant: [Separate sampler bindings per stage](#separate-sampler-bindings-per-stage)).
- **Found on:** [FINAL FANTASY TACTICS - The Ivalice Chronicles](../../titles/010038B015560000/README.md).

### `nvnPrivate0`, an inlined command-buffer fast path flag

- `nvnPrivate0`, a new SDK 20 import, needs nothing: it is a flag in `sdk`'s bss that enables an inlined command-buffer fast path when the NVN driver sets it (it stays 0). Found on [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md) (1.9.0, SDK 20.5.22).

### Flat attributes keep the first vertex after a mode change

- **Symptom:** a flat colour stays on the first vertex when the command list selects the last.
- **Cause:** Android ignored `nvnCommandBufferSetProvokingVertexMode` and shared a single rasterization state across both modes.
- **Fix:** carry the selection through command replay, mesh look-ahead, pipeline libraries and prewarm. Android uses last-vertex mode when the driver exposes last-vertex support and per-pipeline selection. Otherwise it reports the limitation once and keeps the first vertex, including for prewarm keys from other drivers. Exact last-vertex output on those devices remains open.
- **Found on:** synthetic Android flat-shading draws.

### Draws overwrite an excluded rectangle

- **Symptom:** pixels change inside an exclusive scissor.
- **Cause:** Android discarded the rectangle and enable commands.
- **Fix:** record the boxes by value and use the first viewport's cut at draw time. Android uses a dynamic discard rectangle where available. Other devices use an ordinary scissor for edge cuts, full coverage and empty intersections, and disjoint strips for interior cuts on simple read-only draws. Draws with extra stages, potential storage writes or transform feedback can still overdraw interior holes. Additional viewports, clears and texture rectangles are unverified.
- **Found on:** synthetic Android draws.

### A bindless pool churns finalized textures within a submission

- **Symptom:** memory ballooning or an out-of-memory crash during 3D scenes when processing bindless texture pool updates.
- **Cause:** textures finalized by the game within a frame or submission churned the ghost ring, causing the bindless pool walks to allocate new backing storage for thousands of dead texture descriptors on every submission.
- **Fix:** implement submission-local backing and filter finalized texture descriptors from churn walks, stabilizing memory residency to ~7.9 GiB.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md).

### Per-sample shading follows the program, then the shader file

- **Symptom:** on a multisampled target every sample of a pixel holds the same colour although the program asked for per-sample shading.
- **Cause:** `nvnProgramSetSampleShading` and the NVN2 builder's mode were stored and answered, never drawn with.
- **Fix:** `prog_per_sample`: mode 1 forces it on, 2 off, 0 follows the pixel shader file (byte 0x5a of its NVN2 control), as the console's driver does. The pipeline key carries it in bit 1 of `a2c`, so no key changes for draws without it. It needs `sampleRateShading` and a target with more than one sample.
- **Found on:** the console's driver and a synthetic draw; none of 2,626 captured Switch 2 pixel shaders sets the byte.
- **Check:** group `persample` of `runtime/vulkan/tests/t_vk_nvn.c`; with `T_DROP=nvnProgramSetSampleShading` two checks fail.

### A resized upscaling network draws its new output size

- **Symptom:** after `nvnDlssNetworkResize` the upscaled picture still has the size the network was made for.
- **Cause:** the call answered success and changed nothing.
- **Fix:** store the new output size and refuse one larger than the network was made for, as the console's driver does.
- **Found on:** the console's driver and a synthetic network.
- **Check:** group `resize` of `runtime/vulkan/tests/t_vk_nvn2_calls.h`; with `T_DROP=nvnDlssNetworkResize` three checks fail.
