# PS5 controller input. The PS5 build links every module statically, so this is a static library
# that the app adds to its code modules.
add_library(rexhid-prospero STATIC prospero_pad_input_driver.cpp)
add_library(rex::hid-prospero ALIAS rexhid-prospero)
rexglue_link_host_allocator(rexhid-prospero)
set_target_properties(
  rexhid-prospero
  PROPERTIES EXPORT_NAME hid-prospero
             CXX_VISIBILITY_PRESET hidden
             VISIBILITY_INLINES_HIDDEN ON
             POSITION_INDEPENDENT_CODE ON
)
target_include_directories(rexhid-prospero PRIVATE ${REXGLUE_ROOT}/src)
target_link_libraries(rexhid-prospero PUBLIC rexbase)
# libScePad reads the controllers, libSceUserService maps users to them.
target_link_libraries(rexhid-prospero PRIVATE -lScePad -lSceUserService)
