# Shaders on Android

The phone translates NVN shaders to SPIR-V for Vulkan. Prepare builds a library from the game's files. The renderer can also request shaders while the game runs. The Linux host reads the same library format.

## Build

For a standalone check, set `PKG` to the package from `shader_split.py` and `CACHE` to a separate output directory for this game. Use Python with `compression.zstd` or `backports.zstd`, the translator and SPIRV-Tools.

```sh
export DM_GAME=040074A01BF12000
python3 prepare/shaders/vk_android_build.py --target vulkan "$PKG" "$CACHE"
```

Append shader keys to build a selection. The builder writes `v-<DM_SHADERS_VERSION>/dmsh_vk.lib` under the cache. Set `LIB` to that file to decompress and validate every module.

```sh
python3 prepare/shaders/vk_android_build.py --check "$LIB"
```

The builder saves results as `results/<key>.r`. A restart can reuse complete results that still match the inputs. A full build writes the game ID and profile digest to `inputs.tsv`.

<a id="worker-interpreters-2026-11-07"></a>

### Worker interpreters

`DMSH_VK_PROCS` selects the number of Python interpreters. The default is one. Multiple interpreters need the shared libraries for both the translator and validator. With either tool as a separate program the builder uses threads in one interpreter.

### Versions

Keep four numbers by hand in `versions.h`. When a tool change alters its output, raise the matching number. Leave it alone for changes that produce the same output. If the renderer changes what it expects from library records or modules, raise both the shader and library versions. See [dmsh_abi_vk.h](../../runtime/gpu/dmsh_abi_vk.h).

| Number | What it covers |
|---|---|
| `DM_CODE_VERSION` | Rewritten game modules |
| `DM_SURVEY_VERSION` | The survey used to generate a game profile |
| `DM_SHADERS_VERSION` | Shader translation results and the directory for the library |
| `DM_LIBRARY_VERSION` | How the host reads a library, including the meaning of its records |

Python reads the numbers through `prepare/formats/versions.py`. Gradle reads the header in `app/build.gradle`. The launcher gets the code, shader and library versions from `BuildConfig.NX_CODE_VERSION`, `BuildConfig.NX_DMSH_VK_CHAIN` and `BuildConfig.NX_DMSH_VK_ABI`.

Game inputs are separate. `DM_GAME=040074A01BF12000 python3 prepare/shaders/dmsh_chain.py --inputs` prints the digest of the profile's shader tables and its `shader_*` and `nvn_*` rows. The library header records it alongside the game ID.

### Delta updates

The game looks first for `shaders/v-<DM_SHADERS_VERSION>/dmsh_vk.lib` in its pack. If it is missing or unreadable, `lib_load` in `vka_shader.c` tries the newest usable library in the other `v-*` folders. A different shader version must have the same `DM_LIBRARY_VERSION`. The reader checks the game, format and table bounds. Modification time in seconds decides, then the greater path in lexical order. An explicit `DM_VK_SHLIB` selects just that file.

`ShaderLibs.playable` looks for a matching game and library version. `optionalUpdate` also requires matching profile inputs and an enabled shader layer. Playing on that library leaves the update outstanding. For a generated profile, `playableScan` checks the exact scan inputs, folder and entry count including failed rows, and excludes sampled copies. The host verifies played entries of an eligible fallback scan through the layer.

Prepare can reuse individual entries. `prepare_shaders.py` looks up hashes saved by previous builds for matching inputs, including the shader version, options, shader data and relevant pairings. It passes the expected hashes as `PREPARE_HASHES`. The builder searches libraries of this game in `DMSH_VK_DELTA_FROM` or the output cache, newest first. It skips its own output.

`shader_library.py` hashes the entry with file positions zeroed, its bindings, c1 bytes and each variant's uncompressed SPIR-V. Compression and file layout do not affect the comparison. The builder copies only a matching entry. If it has no expected hash or finds no match, it translates the shader unless it already has a valid result.

### Failed shaders and a newer converter

`failed.tsv` beside a library lists the shaders it was made without. A fix in the translator does not raise `DM_SHADERS_VERSION` when it only converts what failed before, so nothing else would be made again. `converter.txt` beside the library names the converter that last tried them (`BuildConfig.NX_CONVERTER`: the translator's source digest and the SPIR-V passes). When this app has another one and the library lacks shaders, or holds a compute shader with an image tied to no slot, the game's automatic update runs the shader steps again (`LayerGuard.retry`, `Ondevice.failedOld`). The good entries are kept by their hashes, so only the rest is translated. A game whose hashes are gone, or were written before 2.0.6 by an app other than 2.0.0 to 2.0.5 (they covered that app's own tool files, so none would match and every shader would be made again), is left alone: the shader layer converts what it asks for in play.

### Sampled keep

`ShaderLibs.sampleCandidate` looks for an optional update when the current file is absent and there is no verdict for this pair of versions. `DM_SHADER_SAMPLE=0` turns the check off.

1. `shader_sample.py` checks the game, library version and profile inputs. It takes candidates from the older library with sources in the game's files.
2. By default it takes up to 200 keys from `shader_first.tsv` in order, then draws by stage and size with a repeatable seed. The limit of 300 includes paired pixel shaders. It skips vertices with more than 200 partners. `DM_SHADER_SAMPLE_FIRST` and `DM_SHADER_SAMPLE` set the starter and total limits. Use `DM_SHADER_SAMPLE_SEED` to override the seed.
3. It translates the sample and compares entry hashes, subgroup size and storage buffer alignment. At least half the requested keys must be checked, with at least one comparison and no differences. A missing or unreadable new entry counts as a difference.
4. A completed check records the result in `shaders/.sample-<version>.json`. A declined sample leaves the library in place and the update outstanding.

#### Restamp

On acceptance the tool copies the library to a temporary folder, sets the shader and library versions on the copy, copies `inputs.tsv` if present and writes `sampled-keep.json`. It renames the folder into place for the new version. It leaves the original intact and does not replace a current library that arrived during the check.

#### Resume, skip and backoff

`SampleQueue` runs one check at a time. Play interrupts the check. A stop leaves the results and `resume.json` in the work folder and writes `stopped.json` without a verdict. After ten minutes the same job can reuse its translations. A skip or three failed starts hold the check for seven days for that APK. **Check again** clears the hold.

#### Verify what is played

A sample cannot prove that every entry matches. During play the host records requests for shaders the game uses. The layer builds missing shaders first. With the game closed, `LayerService` passes the kept folder to `shader_layer.py` with `--kept` and `--verify`. The app asks for up to 128 new shaders per run in translator calls of four. The tool's own default is 32 per run.

The layer writes comparisons to `verified.tsv` and totals to `verify.json` in its version folder. A differing layer entry takes precedence over the kept one.

### Selected shaders

`shader_seen.tsv` lists keys and stages for a smaller build. `ShaderLibs.selection` takes the keys present in the profile map. The builder includes paired pixel shaders. Without a selection the build uses the full map.

When Prepare needs every shader, as it does for a generated profile, the scan can hold several gigabytes of code until it writes the package. It compresses individual code areas from 4 KiB through 8 MiB in memory and in the saved scan batches when that saves at least one eighth. The first 128 bytes stay readable for input maps. Task and mesh programs and selected scans keep their existing representation. Prepare verifies the full signature of each compressed program on resume and rescans any damaged batch. It expands one program at a time to write the same package.

For a large input or saved batch, `split.log` gives its size in MiB before the read. The last such line in an interrupted run identifies work in progress. It does not establish why the run ended.

### Shaders the library lacks

Look for `[shaders-missing]` in the game log or `$DM_TEMP/missing_shaders.tsv`. A missing shader can leave a draw or dispatch out of the frame.

With **Shaders while playing** enabled, the host writes control and code files under `req/` and records stage pairs in `req/pairs.tsv`. The launcher normally sets `DM_VK_LAYER_DIR` to the pack's `shaders/layer`. The host can also use `$DM_TEMP/shader_layer`. Set `DM_VK_LAYER=0` to disable it.

`LayerWatch` tracks outstanding requests and `LayerService` runs `shader_layer.py` in the packer process. To build captured requests separately, set `LAYER` to the folder containing `req/` and use the game's title ID.

```sh
python3 prepare/shaders/shader_layer.py --game 040074A01BF12000 --root "$LAYER" --build
```

The tool builds a temporary profile and package from the requests. It writes `lib/v-<DM_SHADERS_VERSION>/dmsh_vk.lib` under the layer folder. Each version has its own results and `built.tsv` with successes and failures. A failure can be retried with a new shader version. The prepared library stays intact. The host polls for replacements and retries programs with missing shaders.

With no usable pack library, the host can use an older layer with matching library version, subgroup size and storage alignment. It must have more entries than the current layer and at least half as many as the fullest compatible older layer. The newest qualifying layer wins. Played entries are verified as for a sampled keep. Otherwise the host starts with an empty library and uses the current layer. Without a library or a layer there is nothing to draw.

#### Seeding a first start

`LayerService` uses `shader_seed.py` to request the profile's `shader_first.tsv` list in order. It reads the game's own files and checks each key. Without a list or a readable source, the game requests those shaders during play.

#### Build order and cost

The builder orders requests by the time of their `.ctl` files and groups paired stages. During play the service passes `--live --batch 24` to publish results in small groups. The builder can reuse earlier translations when the game's inputs and the relevant stage pairings still match.

#### Safeguards

`LayerGuard` limits work by free space, battery level and backlog. Builds wait below 15% battery unless charging. Idle verification also needs power, the screen on, battery saver off and enough free memory. A game start or a Prepare job stops it.

### Prepare without shaders

A bundled profile with layer coverage can use code-only Prepare. `prepare/pack/pack_android.py --optional-shaders` copies a current cached library if available. `--no-shaders` skips it. A pack can omit the library and the `shaders` row of `pack.tsv`. **Prepare shaders** can build the whole set later.

### Before the first play

Play can ask to finish building shaders or the selected driver's pipelines. Starting early can leave parts of the picture missing while the layer builds. A first scan of a covered generated game with more than 3,000 shaders can finish before translation of the whole set.

### Optional shaders

`ShaderState.need` separates code work from shader work. If a compatible library plays or the layer can supply the shaders, a code update can keep the existing shaders. A library made from different profile tables needs a fresh build.

### Launcher states for shaders

| Pack | Action |
|---|---|
| Missing or unfinished code | Prepare or resume the pack |
| Current library and inputs | Play after any required GPU preparation |
| Compatible older library and matching inputs | Play with the existing library or update shaders |
| No library, layer available | Build while playing or prepare the set first |
| No playable library and no layer | Prepare shaders before starting |

### GPU preparation for generated imports

On an update the GPU worker can resume before the launcher finishes refreshing drivers. Before reading renderer settings, `ThorProfile.ensureForPrepare` checks the selected bundled driver's version under the same installer lock as the launcher. It refreshes only that build. A system or custom selection needs no bundled install. Storage errors during that refresh follow the importer's pause and resume path.

After a generated import publishes its complete shader library, `GpuPrepareService` runs in a separate bound process. It uses the selected driver and the same per-build temporary directory as gameplay, holding an exclusive cache lease until its process exits. The pass creates unspecialized compute pipelines whose shader and layout are available from the library; graphics pipelines still require the actual draw state recorded during gameplay. Shader-module creation alone is not treated as persistent GPU preparation.

Settings › Shader workers sets the upper limit for both translation and GPU preparation. The GPU pass checks CPU count, memory and process mapping headroom before each group of independent compiles. Android's low-memory signal limits the next group to one. The pass yields if it reaches the memory or mapping reserve. Matrix kernels marked HMMA and previously slow shaders run alone. Turnip and Qualcomm's proprietary driver keep a single compiler because of previous device losses and mapping exhaustion.

The pass drains each group before saving a checkpoint every 100 entries. `vka_pso_checkpoint` must save the driver cache and its shader-library stamp before the progress file advances. A deliberate pause clears the active compile records. If the process dies during a group, the next import retries its keys one at a time. The existing single-key rule can then isolate a failed shader. The library remains usable if this optional pass cannot finish.

After a memory stop, `PackService` starts another process while the driver saves new work. `ComputeProgress.Saved` tracks the highest completed count minus skips separately for compute, shader parts and recorded pipelines. Changing the plan or repeating an earlier checkpoint earns no extra retry. Disconnects and stops without new work share a limit of 24 retries per pass, even if other processes advance between them.

When a new library replaces the previous compute cache, the first change in cache identity starts its own compute count. A failed cache save with new work returns an error. In a preparation report, `gpuRetries` counts replacements. `gpuNoProgress` and `gpuDisconnects` count stops without progress and unexpected process losses respectively, including a final stop after the retries run out.

### Discovery on a provisional profile

When the ordinary readers find no shader, `shader_split.py` also checks for LZ4 blocks with a stored length in the preceding four words and raw deflate at the start, at offsets 8 and 16, or at offsets named in the first 64 bytes. A new copy cannot displace a shader already found by a reader or saved from play. Curated profiles keep their existing readers.

New matches across a gap require the offsets and lengths in an HBH1/NXGL, GLSLCOBJ, four-offset NVN primitive or loose NVN table. The control and program header must agree with the table. The finder leaves conflicting claims out.

The split spends one allowance in file order. A worker tries a loose file ahead on an allowance of its own. The main interpreter takes that result only when what is left of the split's allowance gives the same one (`Search.take`), and scans the file itself otherwise. [unmarked.py](../../prepare/shaders/unmarked.py) bounds a stream at 24 MiB. A file, across its parts and retries, gets 32 MiB of output, 64 MiB of decoder input and 1,024 calls. A split gets 512 MiB, 1 GiB and 1,048,576 calls. Nested streams and failed decodes spend the same allowances. `MAX_FILE_PAYLOAD` and `MAX_SEARCH_PAYLOAD` count additional buffers and shader bytes. The original input, interpreter, allocator and codec overhead are separate.

If a reader finishes, leftover controls without code keep their usual note. Exhausting a limit or finding a fault in the new search marks the file unreadable in `split.tsv`. Prepare can keep the good stages and retry incomplete work on a later reader. A reader change alone leaves a finished preparation and both translation chains in place.

### Targeted split

The phone's split (`PackService`, and `pack_android.py`'s) runs `shader_split.py` with `DM_SPLIT_TARGETED=1`: when the dump's main build is one of the profile's `build` rows and the profile has a `shader_map.tsv`, it reads only the RomFS files that hold the profile's shaders instead of every file. Those are the files the map's source column names (a member's source, such as `/Lib/agl/agl_resource.sarc.zs/agl_technique_pfx.sharcb#BAHS@…`, is reduced to its RomFS file, here `Lib/agl/agl_resource.sarc.zs`) and the files of the profile's `shader_files.tsv`, when it has one. The map names only where each key first appears. A file that holds only copies of shaders found earlier can still pair them in a new way (Donkey Kong Bananza: 42 of its 15,576 pairs). `shader_files.tsv` lists every file a full split found any shader in: run a full split with `DM_SPLIT_FILES=titles/<id>/shader_files.tsv`. The files keep the full scan's order, so the first appearances are the same. The result is kept only when its tables (`shader_map.tsv`, `shader_facts.tsv`, `shader_pairs.tsv`, `pso_pairs.tsv`, each the profile has) are the profile's byte for byte. Otherwise every file is scanned, with a `targeted split: not taken, <why>` line in `split.log`. The reasons are another build (Try anyway, a newer update), a file the map names that the dump lacks, a Unity serialized file that needs a borrowed type tree, or tables that differ. The outputs are the full scan's either way. With `DM_SPLIT_RESUME` the two scans keep their results apart (`<dir>/targeted`, `<dir>/full`). A targeted scan that differed is not tried again on the same inputs (`<dir>/targeted.failed`), so a stopped fall back resumes as the full scan. The card's count is of files: "Finding the shaders: 1,203 of 1,890 files" (`PrepareText.stepCountText`). Measurements: [Prepare reads every RomFS file to find the shaders](../../docs/reference/packing.md#prepare-reads-every-romfs-file-to-find-the-shaders).

### Translator answers

`vk_android_build.py` supplies these values to `Program.cs`.

| Job key | Android | Effect |
|---|---|---|
| `subgroup_size` | 64 (`DMSH_VK_SUBGROUP_SIZE`) | Maxwell code assumes 32-lane warps. With 64, ballots read the 32-bit half of the lane (`laneId & 32`), the lane masks likewise, votes go through ballots, shuffles stay inside the lane's 32-lane segment (`InstEmitWarp.cs`, `HelperFunctionManager`). Right on 32- and 64-lane devices |
| `ssbo_align` | true, 64 (`DMSH_VK_SSBO_ALIGN`) | every access computes its offset from the base address rounded down to 64 (`GlobalToStorage`): the replay binds `SBUF`, `SBUF_UBO` and `UBO_PTR` buffers at `addr & ~63` with the range grown by `addr & 63` |
| `gs_passthrough` | false | a passthrough geometry shader writes its vertices itself (`EmitterContext`); no `SPV_NV_geometry_shader_passthrough` |
| `shared_max` | 32768 (`DMSH_VK_SHARED_MAX`) | a compute program whose shared memory (with the HMMA scratch) is over it keeps its shared memory in a storage buffer, a slice per workgroup (`SHARED_SPILL`, [Compute programs over the device's shared memory](../../docs/reference/shaders.md#compute-programs-over-the-devices-shared-memory)); the entry's `shared` is then what stays in workgroup memory |
| `gather_bias` | 8 (`vk_state.py` `GATHER_BIAS`, a constant of the target, never a probe of the building machine) | each gather coordinate moves 1 / (size × 512) texel (`TexturePass`): Adreno's texture unit, under Qualcomm's driver and Turnip alike, otherwise takes the footprint before a texel edge that Maxwell passes (dark tile boxes). Half of one 8-bit sub-texel step, so on GPUs that already agree with Maxwell (Mali) only coordinates within that half step below an edge move, to Maxwell's footprint |
| `ssbo_align` (also) | true | c0 + 0x644 in a vertex shader reads the `BaseInstance` builtin, which holds an indirect draw's base instance (PR #83; base vertex and draw index stay in c0) |

### Variants

A pixel shader's entry can hold several modules (`dmsh_vk_module.variant`, base first); the replay picks one by the pipeline's state:

| Variant | Which shaders | Module | Pick it when |
|---|---|---|---|
| `MOD_BASE` 0 | all | as translated | otherwise |
| `MOD_UINT` 1 | `F_INT_OUT` (an output written from integer bits) or a shader that writes only constants (a clear into an integer target): `fs_uint`'s rule | every float colour output retyped to the `uint` vector of its bits (`OpBitcast` at each store, back at each load) | every colour attachment is a `UINT` format and `MOD_UINT_MIXED` does not fit |
| `MOD_UINT_MIXED` 2 | the above when it also writes float outputs | only the outputs written from integer bits retyped; entry byte `uint_mask` names them | the `UINT` attachments are exactly the bound targets of `uint_mask`, whether or not the float outputs have one |
| `MOD_DUAL` 3 | the profile's `dual_want.tsv` shaders that write exactly colours 0 and 1 (`fs_dual`); for any other shader that writes exactly float colours 0 and 1 the replay makes it from the base module when a pipeline needs it (`vka_spv_dual_source`), so the table is not needed on Android | output 1 at `Location 0, Index 1` | target 0 blends with a `SRC1` factor (`dualSrcBlend`) |

The alpha test uses specialization constant `DMSH_VK_SPEC_ALPHA_FUNC`. The reference is supplied per draw.

## Descriptor ABI

`runtime/gpu/dmsh_abi_vk.h` holds the binding numbers. `runtime/gpu/dmsh_abi.h` defines the driver segments (`c0`, `c2` tables) and what each kind means. A pipeline with overflow bindings can omit sets 1 and 2 when no stage needs them.

| Set | Binding | Holds |
|---|---|---|
| 0 | stage × 64 + n | the first 64 per-draw bindings. Vertex, compute and mesh use range 0, tessellation control and task 1, tessellation evaluation 2, geometry 3, fragment 4 |
| 0 | 390 + stage + 5 × (n − 64) | additional bindings of a stage. Only a stage with more than 64 changes the translator's order, keeping textures and images before buffers. See [stage ranges and limits](../../docs/reference/shaders.md#a-stage-runs-out-of-set-0-bindings) |
| 1 | 0 | `SAMPLED_IMAGE[2^20]`: the NVN texture pool by texture ID. Update-after-bind, partially bound |
| 1 | 1 | `SAMPLER[4096]`: the NVN sampler pool by sampler ID |
| 2 | 0 | `STORAGE_BUFFER`, 128 KiB, a set of its own (Qualcomm's driver never wrote it as set 1 binding 3), bound with set 1 when pool reads are reported: the bitmap of the texture IDs shaders read through the texture pool. Not in the library: the replay adds the code that writes it to every module it makes (`vka_spv_poolfb.c vka_spv_pool_fb`; [Textures read only through the pool](../../docs/reference/rendering.md#textures-read-only-through-the-pool-were-never-made-android)). With `DM_VK_TBUF_DIRECT` (on with Turnip) 4 MiB follow at byte 196608 (`VKA_LIST_AT`): for each texture ID that names a buffer texture, where it starts in its image and how long it is. The replay adds the code that reads it (`vka_spv_poollist.c`) |

No push constants: NVN2's pushed constants (`c[24]`, 256 bytes) are a uniform buffer like the driver segments.

Each shader's binding records (`dmsh_vk_bind`) give the kind, the Vulkan descriptor type, the binding and count, and the NVN slot to fill it from:

| Kind | Descriptor | Fill from |
|---|---|---|
| `CBUF` reg | `UNIFORM_BUFFER` | uniform slot reg (`c[3 + reg]`): the bound address and size. Declared as `vec4[4096]`: bind the game's size, at most 64 KiB |
| `C1` | `UNIFORM_BUFFER` | the entry's c1 bytes (`c1_off` / `c1_len` in the blob), a static buffer per shader |
| `DRVCB` reg 0 / 2 | `UNIFORM_BUFFER` | a `DMSH_DRV_SIZE` buffer: the stage's storage buffer table, the c2 handle tables, the words of `dmsh_abi.h` (dispatch size, point size 2047, sample table, base instance). `index.json` `drv_reads` lists the offsets each shader reads |
| `DRVCB` reg 24 | `UNIFORM_BUFFER` | The stage group's pushed bytes |
| `SUPPORT` | `UNIFORM_BUFFER` | Support data including the fragment stage's alpha reference |
| `SBUF` reg | `STORAGE_BUFFER` | storage slot reg: address and size from the stage's `c0` table, bound at the address rounded down to the header's `ssbo_align` (64), the range grown by the difference. Flag `RW` when written |
| `SBUF_UBO` reg, off | `STORAGE_BUFFER` | the address the game keeps in uniform slot reg at byte off, bound as `SBUF` |
| `UBO_PTR` reg | `STORAGE_BUFFER` | compute uniform slot reg, through its `c0` entry (`DMSH_C0_CS_UBO`), bound as `SBUF` |
| `TEX` reg + `skind` | `COMBINED_IMAGE_SAMPLER` (or `SAMPLED_IMAGE`) | the texture ID of slot reg's handle (combined slots `0x20 + 8 r`, separate textures 128 + r) and the sampler the sampler half names: `SAMP_TEX` the same handle's sampler ID, `SAMP` separate sampler slot sreg, `SAMP_ID` the constant sampler ID sreg, `SAMP_UBO` the handle in uniform slot sreg at byte soff |
| `TEX_UBO` reg, off | `COMBINED_IMAGE_SAMPLER` | the 32-bit handle in uniform slot reg at byte off (low 20 bits texture ID, high 12 sampler ID), sampler as above |
| `TBUF` reg | `UNIFORM_TEXEL_BUFFER` | the buffer texture in slot reg. Flag `FETCH1D` on a `TEX`: a 1D integer fetch the translator made a 2D read of 16384-texel rows (`tbuf_as_2d`) |
| `IMG` reg | `STORAGE_IMAGE` / `STORAGE_TEXEL_BUFFER` | image slot reg (`c2 0x120 + 8 r`). Flags `RW`, `ATOMIC` (R32Uint / R32Sint only) |
| `IMG_UBO` reg, off | `STORAGE_IMAGE` / `STORAGE_TEXEL_BUFFER` | the 32-bit image handle the game keeps in uniform slot reg at byte off (low 20 bits the texture ID, with the pool base as `TEX_UBO`'s), bound as `IMG`; Unreal Engine 5 on the Switch 2 keeps its images there ([Images whose handle is in the game's uniform buffer](../../docs/reference/shaders.md#images-whose-handle-is-in-the-games-uniform-buffer)) |
| `TEX_C2A` / `SAMP_C2A` off | arrays, count elements | element k from the c2 handle at byte off + 8 k; `soff` a sampler word ORed into every element |
| `TEX_POOL` / `SAMP_POOL` | set 1 | nothing per draw: the pools |
| `GMEM_MAP` | `STORAGE_BUFFER` | the pool table for raw global memory (`DMSH_GMEM_MAP_*`), delta = buffer device address − guest address: the shader goes through `PhysicalStorageBuffer` pointers, so the device needs `bufferDeviceAddress` |
| `GMEM_LOG` | `STORAGE_BUFFER` | the write log of those stores, cleared per draw or dispatch |
| `SHARED_SPILL` | `STORAGE_BUFFER` | a compute program's shared memory past `shared_max`: the record's `bytes` per workgroup slice, slices for the dispatch's workgroups (or as many as the replay's spill buffer holds, the dispatch then made in parts) |
| `UNKNOWN` | | the replay refuses the shader (none on DKB) |

`dim` gives the image shape (SPIR-V `Dim`, array, multisample, depth compare, sampled type) for a null or placeholder descriptor of the right type. The aliased pool binding wants the descriptor at texture ID i to be a view of the type every shader samples it with; the same ID read as two view types needs a second set of views (none seen yet: DKB reads no pool).

### Depth and Y

- **Depth.** The game sets NVN's depth mode at run time. Modules that write a position (vertex, tess evaluation, geometry) carry the bool specialization constant `SpecId 0` (`DMSH_VK_SPEC_GL_DEPTH`, entry flag `F_GL_DEPTH`): false leaves z as translated (near = 0), true writes z' = fma(z, 0.5, w × 0.5) (near = −w, NVN's default). Set it on the last pre-raster stage only (a vertex shader that feeds a geometry shader keeps false), or keep false everywhere and use `VK_EXT_depth_clip_control` with `negativeOneToOne` where the device has it.
- **Y.** The replay uses a negative viewport height to flip Y and keeps the window origin at the upper left.

### Stage interface

- Vertex inputs: `Location` = NVN attribute index, all `vec4`; `vin_mask` / `vin_types` (2 bits a location: float, sint, uint) give the class the vertex input format must have (`VK_EXT_vertex_input_dynamic_state` takes the formats per draw). A float input fed a `UINT` / `SINT` format (DKB: RGBA8UI, RG8UI, R8UI, RG32UI) keeps that format, and the pipeline's vertex module is the base one rewritten (`vka_spv_vin_retype`, keyed by the locations in `vka_gkey.vin_u` / `vin_s`): the input becomes a `uvec4` / `ivec4` and every load of it (or of a component through an access chain) is bit-cast back to float, so the shader sees the integer bits Maxwell's fetch puts in the register. A USCALED stand-in gave the bits of the converted float (5 → `0x40a00000`). `t_android_spvpatch` checks the rewrite with spirv-val (`DM_VK_SPV_DIR=<folder of .spv>`: 400 DKB vertex modules, all rewritten and valid). 32-bit `*_I2F` formats into float inputs still bind a `UINT` format (logged).
- Colour outputs: `Location` = render target; `fout_mask` / `fout_types` (the base module's). `F_INT_OUT`: an output written from integer bits through a float output, which an integer attachment does not take: take the `MOD_UINT` or `MOD_UINT_MIXED` module ([Variants](#variants)).
- Compute: the workgroup size is in the module (`LocalSize`) and in `local`; shared memory is declared in the module, except a `SHARED_SPILL` program's, which is in its storage buffer.
- Entry point `main` in every module; `F_EARLY_Z` modules have `EarlyFragmentTests`.

## Library format

One file, `dmsh_vk.lib`, little-endian (structs in `dmsh_abi_vk.h`):

| Part | Size | |
|---|---|---|
| `dmsh_vk_header` | 128 | Magic, format version 1, 16 unused bytes, `shaders`, `game`, `inputs`, table counts and offsets, blob offset and size, subgroup size, storage alignment and the 12-byte library version (`abi`) |
| `dmsh_vk_entry` × n | 64 each | sorted by `key` (the 16-hex shader key as a big-endian number): binary search with the host's program key. Stage, flags, first module and count, first binding and count, compute size, c1 bytes (offset: `c1_off`, high 32 bits in `c1_off_hi`), vertex input and colour output types, `uint_mask` (the `MOD_UINT_MIXED` module's integer targets) |
| `dmsh_vk_bind` | 24 each | the records above |
| `dmsh_vk_module` | 16 each | offset in the blob (`off`, bits 32-47 in `off_hi`), SPIR-V size, stored size, variant (`MOD_*`, the base first), codec: `RAW` or `ZSTD` (one frame; the replay links zstd's decompressor) |
| blob | | from `blob_off`, 16-byte aligned pieces: the modules and the c1 bytes |

## What the replay does

`vka_shlib.c` maps and checks the library. `vka_shader.c` resolves program stages by key. `vka_bind.c` walks the binding records for each draw or dispatch. `vka_pso.c` manages pipelines and the driver cache. See [frame capture and replay](TESTING.md#frame-capture-and-replay-on-the-phone) to inspect a frame.
