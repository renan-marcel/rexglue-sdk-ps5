# rexgpu-custom-texture: the custom texture pack library. It dumps guest textures, reads packs
# built by rex-texpack and holds the manager the Vulkan texture cache draws replacements from.
# A static library, linked into the graphics plugin and the pack tool.

set(REXGPU_CUSTOM_TEXTURE_SOURCES
    bc_codec.cpp
    dds.cpp
    dumper.cpp
    file_io.cpp
    formats.cpp
    manager.cpp
    manifest.cpp
    mipgen.cpp
    pack.cpp
    pack_builder.cpp
    texture_id.cpp
    xenos_compat.cpp
)

add_library(rexgpu-custom-texture STATIC ${REXGPU_CUSTOM_TEXTURE_SOURCES})
add_library(rex::gpu-custom-texture ALIAS rexgpu-custom-texture)
set_target_properties(
  rexgpu-custom-texture
  PROPERTIES POSITION_INDEPENDENT_CODE ON
             CXX_VISIBILITY_PRESET hidden
             VISIBILITY_INLINES_HIDDEN ON
)
target_include_directories(rexgpu-custom-texture PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_include_directories(
  rexgpu-custom-texture SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/thirdparty/stb
)
target_link_libraries(rexgpu-custom-texture PUBLIC rexbase rexxenos PRIVATE tomlplusplus xxHash::xxhash)
