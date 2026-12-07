cmake_minimum_required(VERSION 3.25)
project(rexglue_prospero_probe LANGUAGES CXX)

option(REXGLUE_PROSPERO_HOST_TEST "Run the probe on desktop Linux for comparison" OFF)

if (REXGLUE_PROSPERO_HOST_TEST)
  if (CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Host comparison requires a native Linux build")
  endif ()
  find_package(Threads REQUIRED)
else ()
  include(CheckCXXSourceCompiles)
  check_cxx_source_compiles(
    [=[
      #if !defined(__PROSPERO__) || !defined(__x86_64__)
      #error Expected the x86-64 Prospero compiler target
      #endif
      int main() {}
    ]=]
    REXGLUE_COMPILER_TARGETS_PROSPERO
  )
  if (NOT REXGLUE_COMPILER_TARGETS_PROSPERO)
    message(FATAL_ERROR "Configure a fresh build directory with the local Prospero toolchain")
  endif ()
endif ()

get_filename_component(REXGLUE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if (NOT EXISTS "${REXGLUE_ROOT}/thirdparty/simde/simde/x86/sse2.h")
  message(FATAL_ERROR "Initialize the SIMDe submodule: git submodule update --init thirdparty/simde")
endif ()

add_executable(rexglue-prospero-probe probe.cpp)
set_target_properties(rexglue-prospero-probe PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON
                                                       CXX_EXTENSIONS OFF)
target_include_directories(rexglue-prospero-probe PRIVATE "${REXGLUE_ROOT}/include")
target_include_directories(rexglue-prospero-probe SYSTEM PRIVATE "${REXGLUE_ROOT}/thirdparty/simde")

if (REXGLUE_PROSPERO_HOST_TEST)
  target_compile_definitions(rexglue-prospero-probe PRIVATE REXGLUE_PROSPERO_HOST_TEST=1)
  target_link_libraries(rexglue-prospero-probe PRIVATE Threads::Threads)
  enable_testing()
  add_test(NAME prospero-probe-host COMMAND rexglue-prospero-probe)
endif ()
