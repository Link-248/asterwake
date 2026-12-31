# runtime/gpu: what the graphics API and the renderer share

`../nvn` implements the Switch's graphics API for the game and `../vulkan` draws. Neither the state both need nor the layout of the game's graphics memory belongs to one of them, so it is here. This module uses only `base` and `guest`, and never calls `nvn` or `vulkan`: where it needs something from above, it calls a hook (see `../../tools/modules.toml`).

## Files

| Files | Contents |
|---|---|
| `nvn.h`, `nvn_protos.h` | The API's constants, types and prototypes |
| `nvn_obj.h` | The host's view of the API's objects (memory pool, buffer, texture, program, window, ...) |
| `nvn_accel.h`, `nvn_timestamp.h` | Ray tracing's descriptors, and the unit of the API's timestamps |
| `nvn_mtl.h` | What the renderer offers the API layer: the `mtl_` functions, which `../vulkan` implements |
| `nvn_pools.c` `.h`, `nvn_dpool.h` | Live memory pools and the lock that keeps one alive while it is read, shader-code ranges, texture and sampler pool ranges |
| `nvn_program.c` `.h`, `nvn_keys.h` | Programs: control sections, the key of each stage, the copy a queue has bound |
| `nvn_sparse.c` `.h` | Virtual pools: their mappings, page tables and the runs of a buffer or of geometry |
| `nvn_sync.c` `.h` | Serial numbers, the gate that suspends graphics, flushed ranges, copy sizes |
| `nvn_present.c` `.h` | The game's frame rate, and the size and crop of its layer |
| `nvn_dirty.c` `.h` | Which pages of graphics memory the game wrote |
| `nvn_hmap.h` | A hash table without allocations for the drawing path |
| `nvn_message.h`, `nvn_push.h` | Bindless messages and push constants |
| `nvn_tex.c` `.h` | The size, levels and layers of a texture in memory |
| `nvn_deswizzle.c` `.h` | Block-linear to linear and back, for one level and layer |
| `nvn_capture.c` `.h` | Frame capture |
| `dmsh_abi.h`, `dmsh_abi_vk.h` | How a translated shader finds its resources. **A change makes every game prepare again** |

Short functions on the drawing path are `static inline` in the headers, with their state declared `extern`, so that they cost no call.

## Block-linear textures

The Switch stores a texture in blocks of 64 bytes × 8 rows (GOBs), stacked into larger blocks by a block height and a block depth. `nvn_tex.c` says where each level and layer starts and which block size it uses. `nvn_deswizzle.c` addresses and moves the data inside one level. Packaged parameters override the automatic block sizes: [Packaged texture block dimensions and linear storage rows](../../docs/reference/nvn-objects.md#packaged-texture-block-dimensions-and-linear-storage-rows).

`nvn_deswizzle()` returns -1 for multisampled textures, textures with the LINEAR flag and the BUFFER target. Cubes and cube arrays are layered textures.

## Tests

`make -C runtime/gpu/tests run` runs `t_tex`: round trips of random data, addresses compared with ones worked out by hand from the layout rules, and copies compared with a byte-address model in 1,029 layouts. A round trip alone proves only "one to one and within bounds". Most other tests of this module run with the graphics layer, in `../vulkan/tests`.
