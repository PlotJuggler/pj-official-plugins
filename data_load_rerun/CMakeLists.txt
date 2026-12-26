find_package(nlohmann_json REQUIRED)
if(NOT TARGET Arrow::arrow_static)
  find_package(Arrow REQUIRED)
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/EmbedUi.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/EmbedManifest.cmake)

# Everything but the plugin entry point, shared with the unit tests.
add_library(rerun_loader_core STATIC
  annotation_convert.cpp
  chunk.cpp
  class_colors.cpp
  cloud_convert.cpp
  component_values.cpp
  object_convert.cpp
  recording_index.cpp
  relations.cpp
  rrd_file.cpp
  scalar_fields.cpp
  scene_convert.cpp
  transform_math.cpp
)
target_compile_features(rerun_loader_core PUBLIC cxx_std_20)
target_compile_options(rerun_loader_core PRIVATE ${PJ_WARNING_FLAGS})
target_include_directories(rerun_loader_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(rerun_loader_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(rerun_loader_core PUBLIC
  plotjuggler_sdk::plugin_sdk Arrow::arrow_static pj_arrow_helpers pj_utf8_path
)

add_library(rerun_source_plugin SHARED rerun_source.cpp)
target_compile_options(rerun_source_plugin PRIVATE ${PJ_WARNING_FLAGS})
target_link_libraries(rerun_source_plugin PRIVATE rerun_loader_core nlohmann_json::nlohmann_json)

pj_embed_ui(rerun_source_plugin
  UI_FILE  ${CMAKE_CURRENT_SOURCE_DIR}/dialog_rerun.ui
  HEADER   ${CMAKE_CURRENT_BINARY_DIR}/generated/dialog_rerun_ui.hpp
  VAR_NAME kDialogRerunUi
)

pj_embed_manifest(rerun_source_plugin
  HEADER   ${CMAKE_CURRENT_BINARY_DIR}/generated/rerun_manifest.hpp
  VAR_NAME kRerunManifest
)

pj_emit_plugin_manifest(rerun_source_plugin
  FAMILY        data_source
  MANIFEST_FILE ${CMAKE_CURRENT_SOURCE_DIR}/manifest.json
)

add_executable(rerun_loader_test
  tests/annotation_convert_test.cpp
  tests/cloud_convert_test.cpp
  tests/object_convert_test.cpp
  tests/recording_host.cpp
  tests/rerun_source_test.cpp
  tests/rrd_file_test.cpp
  tests/scene_convert_test.cpp
)
target_compile_options(rerun_loader_test PRIVATE ${PJ_WARNING_FLAGS})
target_compile_definitions(rerun_loader_test PRIVATE
  RERUN_SOURCE_PLUGIN_PATH="$<TARGET_FILE:rerun_source_plugin>"
  RERUN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test_data")
target_link_libraries(rerun_loader_test PRIVATE
  rerun_loader_core plotjuggler_sdk::plugin_host nlohmann_json::nlohmann_json GTest::gtest_main)
add_dependencies(rerun_loader_test rerun_source_plugin)
add_test(NAME rerun_loader_test COMMAND rerun_loader_test)

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/HardenPluginExports.cmake)
pj_harden_plugin_exports(rerun_source_plugin
  REQUIRED_EXPORTS PJ_get_data_source_vtable PJ_get_dialog_vtable)
