# Custom Textures (experimental backport)

This branch backports the custom texture feature of the ReXGlue main branch (PR #3, merge
`5be5d4c1`) to the v0.10.0 based `prospero-platform` tree. The file formats, the texture IDs and
the validation rules are the main branch's, unchanged, so dumps made here build with main's
`rex-texpack`, and packs built by either tool load here. The unit test
`The backport computes the same ids and dump files as the main branch` pins this with values
computed by the main branch code.

The feature is off by default. With dumping and replacing off, the texture cache creates no
custom texture manager and runs no custom texture code.

The feature has three parts:

1. The runtime **dumps** the textures the title loads, each once, with a stable ID and a manifest.
2. The host tool `rex-texpack` **builds a pack** from the dumps you edited or upscaled. It
   validates them, encodes them to BC1 to BC7 and generates mips.
3. The runtime **loads the pack** and samples each replacement in place of the guest texture with
   the same ID. On any failure it logs the reason and keeps the original texture.

The SDK holds no game textures and no packs.

## Settings

The settings live in the `gpu.xenos` owner (`src/gpu/xenos/xenos_settings.h`), the `[gpu.xenos]` table of the config file. Every one takes effect at the next
start, except `custom_textures_diagnostics`, which applies at the next frame.

| Setting | Default | Meaning |
|---|---|---|
| `custom_textures_dump` | `false` | Dump the textures the title loads. |
| `custom_textures_dump_path` | `custom_textures/dump` | Dump folder, relative to the working folder unless absolute. |
| `custom_textures_dump_preview` | `true` | Also write a PNG preview of each dump the SDK can decode. |
| `custom_textures_dump_max_count` | `0` | Most textures dumped in one session, 0 for no limit. Range 0 to 1000000. |
| `custom_textures_replace` | `false` | Load the pack and use its replacements. |
| `custom_textures_pack_path` | `custom_textures/pack` | Folder that holds `pack.toml`. |
| `custom_textures_memory_limit` | `512` | GPU memory replacements may use, in MB. Range 16 to 16384. |
| `custom_textures_max_size` | `4096` | Largest replacement width or height. Range 16 to 16384. The device limit also applies. |
| `custom_textures_diagnostics` | `false` | Log every dump, replacement and fallback, and the statistics every 10 seconds. |

Dumping and replacing can run together. A pack that is missing or invalid turns replacing off,
logs the reason, and leaves dumping on.

### PS5

`/app0` is read-only, and the working folder of a PS5 title is `/app0`, so the relative defaults
cannot be written there: dumping would turn itself off with a logged error. A title sets absolute
paths under its `/data` folder in its title config, such as:

```toml
[gpu.xenos]
custom_textures_dump_path = "/data/ds2/custom_textures/dump"
custom_textures_pack_path = "/data/ds2/custom_textures/pack"
```

`rex-texpack` is a host tool. It is not built when cross-compiling: `REXGLUE_BUILD_TEXPACK`
defaults to `ON` on the host and is forced `OFF` for Prospero or any cross build.

## Texture IDs

A texture ID is a 64-bit XXH3 hash, written as 16 lowercase hex digits. It covers a block of 11
little-endian 32-bit words (ID version `1`, guest format, dimension, width, height, depth or array
size, pitch, highest mip level, endianness, tiled, packed mips) followed by the guest bytes of the
base level as they are in guest memory, tiled and byte-swapped. The guest address is not part of
it, so a texture keeps its ID across addresses and sessions. Packs record the `id_version` they
were built for, and the runtime refuses a pack built for another version.

## Dumps

The dump folder holds `<id>.dds` (the base level untiled, in host byte order, never converted),
`<id>.png` (an optional preview, layers and cube faces stacked vertically) and `<id>.toml` (the
manifest, written last). Every file is written to a `.rextmp` file and renamed. At startup the
runtime removes leftover `.rextmp` files and skips textures whose dump is complete, so each
texture is dumped once across sessions.

Dumped guest formats: `k_8`, `k_8_A`, `k_8_8`, `k_8_8_8_8`, `k_8_8_8_8_AS_16_16_16_16`,
`k_16_16_16_16_FLOAT`, `k_DXT1`, `k_DXT2_3`, `k_DXT4_5` (and their `_AS_16_16_16_16` forms),
`k_DXT5A` and `k_DXN`. Other formats, 3D textures, resolution-scaled resolve targets and
separate signed copies are neither dumped nor replaced.

## Building a pack

On a PC, with `rex-texpack` from this branch or from the main branch:

```
rex-texpack verify-dump --dump custom_textures/dump
rex-texpack build --dump custom_textures/dump --input edited --output custom_textures/pack --name "My pack"
rex-texpack verify-pack --pack custom_textures/pack
```

Edited images keep the ID as their name, with any of `.png`, `.tga`, `.dds`, `.hdr`, `.jpg` or
`.bmp`, and keep the original aspect ratio. `build` checks each image against its dump, picks a
BC format from the guest format (`--format` and `--profile` override it), generates mips and
writes `pack.toml` with the textures that built. See the main branch documentation
(`docs/site/pages/devices/custom-textures.md`) for the profile format and every check.

## At runtime

At startup the Vulkan texture cache queries BC1 to BC7 one by one with
`vkGetPhysicalDeviceFormatProperties` and logs the table, with the sample, linear filter and
transfer features of each. When a guest texture's base level loads, the runtime hashes it, dumps
it if dumping is on, and looks its ID up in the pack. An entry is used only if it matches the
guest texture, its format is compatible and supported, it fits `custom_textures_max_size`, the
device limits (`vkGetPhysicalDeviceImageFormatProperties`) and `custom_textures_memory_limit`,
and its DDS file matches the manifest's size and hash.

A replacement is a separate `VkImage`. Unsigned views sample it; signed views keep sampling the
guest texture, which stays loaded and is the fallback. Any failure is logged once per ID (every
time with diagnostics on) and keeps the guest texture. When the title rewrites a texture, the
runtime hashes it again: the replacement stays if the ID is the same and is released otherwise.
Released images and upload staging buffers are destroyed only after the GPU completes the
submissions that used them. Replacement memory counts toward the texture cache's own memory use.

### Statistics and timing

With diagnostics on the runtime logs the counters every 10 seconds, and at shutdown when the
feature was on: textures identified, dumped, duplicate, not dumpable, dump failures, replaced,
released, invalid, unsupported formats, fallbacks, and the memory in use and at peak. A second
line gives the render thread cost: total, average and worst time of the hash, of the dump writes,
and of the replacement DDS reads.

## Differences from the main branch

- Cvars in `src/graphics/flags.cpp` with unscoped names, in place of the `gpu.xenos.*`
  `XenosSettings` of main.
- The library lives in `src/graphics/custom_texture/` and is the static library
  `rexgpu-custom-texture`. `xenos_compat.h` maps main's `rex::xenos` names to this tree; it keeps
  main's guest format table because format names are written into manifests and packs.
- `vkGetPhysicalDeviceImageFormatProperties` is loaded only while the feature is on, so the
  instance's required function list is unchanged. Without it the per-image limit check is
  skipped and the device limits still apply.
- `custom_textures_diagnostics` applies without a restart.
- The render thread timing statistics are new.

## Limitations

- Experimental, Vulkan only.
- Extra memory: the guest texture stays loaded beside its replacement.
- Possible hitches: a texture load hashes its base level on the CPU, and the first use of a
  replacement reads its DDS file on the render thread.
- No 3D textures and no render targets.
- BC6H stores no alpha; its alpha reads as 1.
- A texture the title rewrites often gets a new ID each time, so only the versions in the pack
  are replaced.
- Not yet run against a title on PS5 hardware.
