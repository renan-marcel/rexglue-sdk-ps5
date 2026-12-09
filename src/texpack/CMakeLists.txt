# rex-texpack, the offline custom texture pack tool (experimental). A host tool: it is never built
# when cross-compiling, such as for PS5.

add_executable(rex-texpack main.cpp)
rexglue_link_host_allocator(rex-texpack)
target_include_directories(rex-texpack PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_include_directories(rex-texpack SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/thirdparty/cli11/include)
target_link_libraries(rex-texpack PRIVATE rexgpu-custom-texture)
