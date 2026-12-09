# PS5 UI driver. The PS5 build links every module statically, so this is a static library that the
# app adds to its code modules.
add_library(rexui-prospero STATIC prospero_ui_driver.cpp)
add_library(rex::ui-prospero ALIAS rexui-prospero)
rexglue_link_host_allocator(rexui-prospero)
set_target_properties(
  rexui-prospero
  PROPERTIES EXPORT_NAME ui-prospero
             CXX_VISIBILITY_PRESET hidden
             VISIBILITY_INLINES_HIDDEN ON
             POSITION_INDEPENDENT_CODE ON
)
target_include_directories(rexui-prospero PRIVATE ${REXGLUE_ROOT}/src)
target_link_libraries(rexui-prospero PUBLIC rexbase)
# libSceSystemService hides the splash screen.
target_link_libraries(rexui-prospero PRIVATE -lSceSystemService)
