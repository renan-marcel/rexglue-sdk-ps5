# Custom Textures

!!! warning "Experimental"
    Custom textures are an experimental feature of the Vulkan backend. They are off by default, and with both settings off the texture cache works as it did before. The file formats can still change; the `version` and `id_version` fields of the manifests say which one a file uses.

The feature has three parts:

1. The runtime **dumps** the textures the title loads, each once, with a stable ID and a manifest.
2. The offline tool `rex-texpack` **builds a pack** from the dumped textures you edited or upscaled with any program. It validates them, encodes them to BC1 to BC7 and generates mips.
3. The runtime **loads the pack** and samples each replacement in place of the guest texture with the same ID. On any failure it logs the reason and keeps the original texture.

The SDK holds no game textures and no packs. Dumps and packs stay on your machine.

## Settings

Every setting takes effect at the next start, except `custom_textures_diagnostics`. Set them in the app's TOML file, in the environment, or on the command line, such as `--gpu.xenos.custom_textures_dump=true`. See [Settings](../app/settings.md).

| Setting | Default | Meaning |
|---|---|---|
| `gpu.xenos.custom_textures_dump` | `false` | Dump the textures the title loads. |
| `gpu.xenos.custom_textures_dump_path` | `custom_textures/dump` | Dump folder, relative to the working folder unless absolute. |
| `gpu.xenos.custom_textures_dump_preview` | `true` | Also write a PNG preview of each dump the SDK can decode. |
| `gpu.xenos.custom_textures_dump_max_count` | `0` | Most textures dumped in one session. 0 means no limit. |
| `gpu.xenos.custom_textures_replace` | `false` | Load the pack and use its replacements. |
| `gpu.xenos.custom_textures_pack_path` | `custom_textures/pack` | Folder that holds `pack.toml`. |
| `gpu.xenos.custom_textures_memory_limit` | `512` | GPU memory replacements may use, in MB. A replacement that would pass the limit is not loaded, and the guest texture is kept. |
| `gpu.xenos.custom_textures_max_size` | `4096` | Largest replacement width or height. The device limit also applies. |
| `gpu.xenos.custom_textures_diagnostics` | `false` | Log every dump, replacement and fallback, and the statistics every 10 seconds. |

Dumping and replacing can run together. A pack that is missing or invalid turns replacing off, logs the reason, and leaves dumping on.

## Texture IDs

A texture ID is a 64-bit XXH3 hash written as 16 lowercase hex digits, such as `3f9a01c2d4e5b6a7`. It covers these values:

- A metadata block of 11 little-endian 32-bit words:
    1. The ID version, currently `1`.
    2. The guest format.
    3. The dimension.
    4. The width.
    5. The height.
    6. The depth or array size.
    7. The pitch.
    8. The highest mip level.
    9. The endianness.
    10. Whether the texture is tiled.
    11. Whether the mips are packed.
- The guest bytes of the base level as they are in guest memory: tiled and byte-swapped.

The ID does not depend on the guest address, so a texture loaded again at another address, or in another session, keeps its ID. Two textures with the same pixels but different metadata get different IDs. A texture that the title changes in place gets a new ID for each version, and each version is dumped once.

The ID changes when its definition changes. Packs record the `id_version` they were built for, and the runtime refuses a pack built for another version.

## Dump format

The dump folder holds three files per texture, named by the ID:

| File | Content |
|---|---|
| `<id>.dds` | The base level, untiled and in host byte order. Lossless: the bytes are the guest data rearranged, never decoded or converted. DX10 header. |
| `<id>.png` | A preview, if `custom_textures_dump_preview` is on and the SDK can decode the format. Array layers and cube faces are stacked vertically, top to bottom. |
| `<id>.toml` | The manifest, written last. |

Each file is first written to a temporary file ending in `.rextmp`, then renamed. A dump without its manifest, or whose image does not match the size in its manifest, is incomplete. The runtime writes it again the next time it sees the texture. At startup the runtime removes leftover `.rextmp` files and skips textures that already have a complete dump, so a texture is dumped once across sessions.

### Formats

| Guest format | Dump format |
|---|---|
| `k_8`, `k_8_A` | `R8_UNORM` |
| `k_8_8` | `R8G8_UNORM` |
| `k_8_8_8_8`, `k_8_8_8_8_AS_16_16_16_16` | `R8G8B8A8_UNORM` |
| `k_16_16_16_16_FLOAT` | `R16G16B16A16_FLOAT` |
| `k_DXT1`, `k_DXT1_AS_16_16_16_16` | `BC1` |
| `k_DXT2_3`, `k_DXT2_3_AS_16_16_16_16` | `BC2` |
| `k_DXT4_5`, `k_DXT4_5_AS_16_16_16_16` | `BC3` |
| `k_DXT5A` | `BC4` |
| `k_DXN` | `BC5` |

Any other format, such as `k_CTX1`, `k_5_6_5` or the 16-bit integer formats, has no lossless DDS mapping and is not dumped. 3D textures, resolved render targets and textures read with a separate signed view are not dumped either. Such a texture is counted once in `dump_unsupported`, and with diagnostics on its ID and format are logged once. The runtime never writes a converted or approximate dump.

1D textures are dumped as 2D textures of height 1. Cube maps are dumped as 6-layer cube DDS files. Array textures keep their layers.

### Dump manifest

```toml
version = 1

[texture]          # The guest texture
id = "3f9a01c2d4e5b6a7"
id_version = 1
guest_format = "k_DXT4_5"
dimension = "2d"   # 1d, 2d, 3d or cube
width = 256
height = 128
array_size = 1     # 6 for cube maps
guest_mip_levels = 8
pitch = 8          # In 32-texel units
endianness = 1
tiled = true
packed_mips = true

[dump]             # The files written
format = "BC3"
file = "3f9a01c2d4e5b6a7.dds"
preview = "3f9a01c2d4e5b6a7.png"
width = 256
height = 128
array_size = 1
mip_levels = 1     # The base level only
cube = false
data_size = 32916  # Size of the DDS file in bytes
data_hash = "..."  # XXH3-64 of the DDS file
```

## Building a pack

1. Run the title with `--gpu.xenos.custom_textures_dump=true` and play the parts whose textures you want.
2. Copy the textures to replace into a separate input folder and edit or upscale them with any tool. Each file keeps the ID as its name, with any of these extensions: `.png`, `.tga`, `.dds`, `.hdr`, `.jpg`, `.bmp`. Array layers and cube faces stay stacked vertically, as in the preview.
3. Build the pack:

   ```
   rex-texpack build --dump custom_textures/dump --input edited --output custom_textures/pack --name "My pack"
   ```

4. Check the pack, and run the title with `--gpu.xenos.custom_textures_replace=true`:

   ```
   rex-texpack verify-pack --pack custom_textures/pack
   ```

`rex-texpack verify-dump --dump <folder>` lists invalid and incomplete dumps.

`build` handles every dump that has an edited image and continues past failures. It prints one line per failed texture, with its ID, the file and the reason, then a total. It writes `pack.toml` with only the textures that built. It exits with 1 if any texture failed, and with 2 if the whole build failed. Dumps without an edited image are left out silently.

`rex-texpack` reads and writes files only. It runs no upscaler or AI model and contacts no service.

### What `build` checks

- **The dump.** The dump is complete and its image matches the manifest's size and hash. `--skip-dump-hash` checks the size only.
- **Dimensions.**
    - The per-layer size keeps the exact aspect ratio of the original. Any integer or fractional scale is fine.
    - Cube faces are square.
    - Neither side exceeds 16384.
- **Layers.** The image height is the layer height times the number of layers or faces. A DDS source must have the same number of layers and the same cube flag as the original.
- **Channels.**
    - If the original uses alpha, a source without an alpha channel is refused, because alpha is easy to lose when exporting from an editor.
    - BC1 is refused if the source has partial alpha.
    - BC6H is refused if the source uses alpha.
- **Format.** The pack format must provide every component the guest format provides. For example, BC4 cannot replace an RGBA texture, and BC5 cannot replace a texture whose blue or alpha is used. BC6H can replace only floating-point guest formats.
- **Range.** An HDR source with values outside 0 to 1 is refused unless the format is BC6H.
- **Mips.** The level count is valid for the size.

### Choosing formats

By default `build` picks the format from the guest format:

| Content | Guest formats | Default | Other choices |
|---|---|---|---|
| Color, with or without alpha | `k_8_8_8_8`, DXT1 to DXT5 | BC7 | BC1 for opaque or 1-bit alpha, at half the size. BC3 for smooth alpha. BC2 for sharp 4-bit alpha. |
| Normal maps (2 channels) | `k_DXN`, `k_8_8` | BC5 | Use `mip_filter = "normal"`. |
| Scalar: masks, heights, roughness | `k_DXT5A`, `k_8` | BC4 | BC7 if the source needs more than one channel. |
| HDR | `k_16_16_16_16_FLOAT` | BC6H (unsigned) | BC7 only if every value is within 0 to 1. |

`--format` sets another default for every texture, and a profile sets it per guest format or per ID. `auto` restores the automatic choice.

A DDS source that is already BC encoded goes into the pack unchanged. If the profile asks for a different format, or for mips the file does not contain, `build` refuses the texture instead of decoding and re-encoding it.

### Mips

`--mips` sets the levels, with one of these values:

- `generate` (default): the full chain from the base level.
- `keep`: the levels of a DDS source.
- `none`: the base level only.

`--mip-filter` sets the filter, with one of these values:

- `color` (default): averages in linear light, treating RGB as sRGB.
- `linear`: averages the stored values.
- `normal`: decodes the vectors, averages and renormalizes them, rebuilding Z for 2-channel maps.

### Profiles

`--profile` reads a TOML file with a `[default]` table and `[[rule]]` tables. The first rule that matches a texture wins. A rule matches by `id`, by `guest_format`, or by both, and can set `format`, `mips` and `mip_filter`. Command-line options replace the `[default]` values, and rules still apply on top.

```toml
[default]
format = "BC7"
mip_filter = "color"

[[rule]]
guest_format = "k_DXN"
format = "BC5"
mip_filter = "normal"

[[rule]]
guest_format = "k_DXT5A"
format = "BC4"
mip_filter = "linear"

[[rule]]
id = "3f9a01c2d4e5b6a7"
format = "BC1"
mips = "none"
```

### Encoder quality

The built-in encoders are simple:

- BC1 to BC5 use a principal-axis endpoint fit.
- BC7 uses mode 6 only.
- BC6H uses mode 11 only: one region with 10-bit endpoints.

They are correct but not as good as dedicated encoders. For the best quality, encode with another tool and give `build` the BC DDS file, which it validates and copies unchanged.

## Pack format

A pack is a folder holding `pack.toml` and the DDS files it names:

```toml
[pack]
version = 1
id_version = 1
name = "My pack"

[[texture]]
id = "3f9a01c2d4e5b6a7"
file = "textures/3f9a01c2d4e5b6a7.dds"
format = "BC7"            # BC1, BC2, BC3, BC4, BC5, BC6H or BC7
width = 1024
height = 512
mip_levels = 11
array_size = 1
cube = false
data_size = 699192        # Size of the DDS file in bytes
data_hash = "..."         # XXH3-64 of the DDS file
source_file = "3f9a01c2d4e5b6a7.png"
source_format = ".png 8 bit, 4 components"
guest_format = "k_DXT4_5" # The guest texture it replaces
guest_dimension = "2d"
guest_width = 256
guest_height = 128
guest_array_size = 1
```

Pack DDS files can only be BC1 to BC7. File paths are relative to the pack and cannot leave it. The runtime skips an entry that is invalid, or whose ID is already in the pack, and logs it. The other entries still load.

## At runtime

At startup the Vulkan backend queries each BC format with `vkGetPhysicalDeviceFormatProperties`. A format is usable if the device can sample it, filter it linearly and copy into it. Support for BC1 to BC5 does not imply BC6H or BC7: each format is checked separately, and the support table is logged.

When the texture cache loads a guest texture, the runtime hashes the base level. It then looks the ID up in the pack and checks the entry against the guest texture and the device:

1. The entry describes the same guest format, dimension, size and layers.
2. The entry's format is compatible with the guest format.
3. The device supports the format, and the image is within `custom_textures_max_size`, the device limits and `vkGetPhysicalDeviceImageFormatProperties`.
4. The image fits in `custom_textures_memory_limit`.
5. The DDS file matches the manifest's size and hash, and its header matches the entry.

If every check passes, the runtime uploads the replacement to its own image, and unsigned views of the texture sample it. If any check fails, or the upload fails, the runtime logs the ID, file and reason (once per ID unless diagnostics are on), counts a fallback and samples the guest texture as before. The runtime never converts a replacement to another format.

The guest texture stays loaded beside its replacement:

- Signed views (`k_8_8_8_8` read as signed, for example) keep sampling the guest texture.
- A fallback needs no reload.
- When the title overwrites the texture, the cache reloads the guest data and hashes it again. The replacement is kept if the ID is the same, and released otherwise.

A replacement is released with its texture, and the memory counts toward the cache's own limits. Released images are destroyed only after the GPU has finished the submissions that used them.

### Statistics

The statistics are logged every 10 seconds when `custom_textures_diagnostics` is on, and at shutdown when the feature was on:

| Counter | Meaning |
|---|---|
| `identified` | Guest texture loads hashed. |
| `dumped`, `dump_duplicates`, `dump_unsupported`, `dump_failures` | Textures dumped, already dumped, without a dump path, and failed writes. |
| `applied`, `released` | Replacements uploaded and released. |
| `validation_failures` | Pack entries refused for the guest texture, limits or file content. |
| `unsupported_formats` | Pack entries the device cannot sample. |
| `fallbacks` | Textures in the pack that kept the guest texture, for any reason. |
| `memory_used`, `memory_peak` | GPU memory held by replacements. |

## Limitations

- **Vulkan only.** The Direct3D 12 backend does not dump or replace textures.
- **Not tested on PS5 hardware.**
    - Dumping, the pack tool and the validation rules are covered by unit tests on Windows.
    - The upload into the Vulkan texture cache compiles, but has not been run against a title on PS5 or on a desktop GPU.
- **Texture kinds.** 3D textures, resolved render targets and the guest formats outside the dump table are neither dumped nor replaced.
- **Extra memory.** The guest texture stays loaded beside its replacement.
- **Possible hitches.**
    - A texture load hashes its base level on the CPU.
    - The first load of a replacement reads its DDS file from disk on the render thread, so a large pack can cause hitches on first use.
- **Mips.**
    - A replacement's mip chain replaces the guest's. The title's LOD settings apply to the new chain, so an upscaled texture can look sharper at a distance than the original.
    - The guest's own mips are not dumped. Generate them from the edited base level.
- **No alpha in BC6H.** BC6H stores no alpha, and its alpha reads as 1.
- **Changing textures.** A texture the title rewrites often gets a new ID each time, so only the versions in the pack are replaced.
