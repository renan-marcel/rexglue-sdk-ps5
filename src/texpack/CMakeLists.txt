# rex-texpack, the offline custom texture pack tool (experimental). A host tool: it is never built
# when cross-compiling, such as for PS5.

add_executable(rex-texpack main.cpp)
target_include_directories(rex-texpack PRIVATE ${REXGLUE_ROOT}/src)
target_include_directories(rex-texpack SYSTEM PRIVATE ${REXGLUE_ROOT}/thirdparty/cli11/include)
target_link_libraries(rex-texpack PRIVATE rexgpu-custom-texture)
