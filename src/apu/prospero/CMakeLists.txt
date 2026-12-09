# PS5 audio driver. The PS5 build links every module statically, so this is a static library that
# the app adds to its code modules; there is no shared library to load by name.
add_library(rexapu-prospero STATIC prospero_audio_driver.cpp)
add_library(rex::apu-prospero ALIAS rexapu-prospero)
rexglue_link_host_allocator(rexapu-prospero)
set_target_properties(
  rexapu-prospero
  PROPERTIES EXPORT_NAME apu-prospero
             CXX_VISIBILITY_PRESET hidden
             VISIBILITY_INLINES_HIDDEN ON
             POSITION_INDEPENDENT_CODE ON
)
target_include_directories(rexapu-prospero PRIVATE ${REXGLUE_ROOT}/src)
target_link_libraries(rexapu-prospero PUBLIC rexbase)
# libSceAudioOut provides the audio port calls; libkernel provides sceKernelUsleep.
target_link_libraries(rexapu-prospero PRIVATE -lSceAudioOut -lkernel)
