# rex-texpack, the offline custom texture pack tool (experimental)

add_executable(rex-texpack main.cpp)
target_include_directories(rex-texpack PRIVATE ${REXGLUE_ROOT}/src)
target_include_directories(rex-texpack SYSTEM PRIVATE ${REXGLUE_ROOT}/thirdparty/cli11/include)
target_link_libraries(rex-texpack PRIVATE rexgpu-custom-texture)
rexglue_link_host_allocator(rex-texpack)
