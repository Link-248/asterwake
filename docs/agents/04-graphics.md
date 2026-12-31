# 04 — NVN on Vulkan

Follow a program from [recording to replay](../../runtime/README.md) before changing its profile.

## 1. Find every shader container

`prepare/shaders/shader_split.py` reads the RomFS and executable. Check the [container readers](../reference/shaders.md#containers-by-engine). Compare the map with `[shaders-missing]` lines during play. A missing program may come from a loadable module or a second archive.

## 2. Key shaders by control section and code

Use `prepare/shaders/shader_key.py` and the host in `runtime/gpu/nvn_keys.h` to check which bytes enter the key. Programs can share a control section and differ in code.

## 3. Find the binding layout by census

Group bindings by stage, slot and offset. Compare the records with the actual buffers and image handles in a captured draw. Check the driver tables in `runtime/gpu/dmsh_abi.h` and the [descriptor layout](../../platform/android/SHADERS.md#descriptor-abi).

## 4. Bindless textures

Check the texture and sampler IDs against the active pools. Check the view format and mip range before changing translation.

## 5. Depth convention

Check the game's depth mode and the last stage that writes position. See [Depth and Y](../../platform/android/SHADERS.md#depth-and-y).

## 6. Per-title findings

Record shader keys and the affected passes in the [game note](../../titles/README.md#games).

## 7. Diagnostic switches (host)

- `DM_VK_SHADER_STATS=1` counts work by shader.
- `DM_VK_TEX_STATS=<fragment key>` logs sampled textures.
- `DM_VK_NANSCAN=1` looks for invalid floating-point results.
- Use [capture and replay](../../platform/android/TESTING.md#frame-capture-and-replay-on-the-phone) to compare the same frame.
