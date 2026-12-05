find_package(nlohmann_json REQUIRED)

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/EmbedManifest.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/EmbedUi.cmake)

add_library(toolbox_quaternion_plugin SHARED quaternion_plugin.cpp)
target_compile_features(toolbox_quaternion_plugin PRIVATE cxx_std_20)
target_compile_options(toolbox_quaternion_plugin PRIVATE ${PJ_WARNING_FLAGS})

target_link_libraries(toolbox_quaternion_plugin PRIVATE
  plotjuggler_sdk::plugin_sdk
  nlohmann_json::nlohmann_json
)

pj_embed_manifest(toolbox_quaternion_plugin
  HEADER   ${CMAKE_CURRENT_BINARY_DIR}/generated/quaternion_manifest.hpp
  VAR_NAME kQuaternionManifest
)

pj_embed_ui(toolbox_quaternion_plugin
  UI_FILE  ${CMAKE_CURRENT_SOURCE_DIR}/quaternion_dialog.ui
  HEADER   ${CMAKE_CURRENT_BINARY_DIR}/generated/quaternion_dialog_ui.hpp
  VAR_NAME kQuaternionDialogUi
)

# v4 plugin discovery: emit a sidecar .pjmanifest.json the host can scan
# pre-dlopen. Content derived from manifest.json + {abi_major, family}.
pj_emit_plugin_manifest(toolbox_quaternion_plugin
  FAMILY        toolbox
  MANIFEST_FILE ${CMAKE_CURRENT_SOURCE_DIR}/manifest.json
)

# Pure component-matching helpers: header-only, no SDK, so they build and run on any host.
if(TARGET GTest::gtest_main)
  add_executable(quaternion_field_match_test quaternion_field_match_test.cpp)
  target_compile_features(quaternion_field_match_test PRIVATE cxx_std_20)
  target_compile_options(quaternion_field_match_test PRIVATE ${PJ_WARNING_FLAGS})
  target_include_directories(quaternion_field_match_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(quaternion_field_match_test PRIVATE GTest::gtest_main)
  add_test(NAME quaternion_field_match_test COMMAND quaternion_field_match_test)
endif()

# Disabled: quaternion_plugin_test mocks the pre-plotjuggler_sdk-0.15 create_data_processor vtable signature.
# The plugin .so is unaffected; re-enable once the test is ported.
if(FALSE AND TARGET GTest::gtest_main)
  add_executable(quaternion_plugin_test quaternion_plugin_test.cpp)
  target_compile_features(quaternion_plugin_test PRIVATE cxx_std_20)
  target_compile_options(quaternion_plugin_test PRIVATE ${PJ_WARNING_FLAGS})
  target_compile_definitions(quaternion_plugin_test PRIVATE
    PJ_QUATERNION_PLUGIN_PATH="$<TARGET_FILE:toolbox_quaternion_plugin>"
  )
  target_link_libraries(quaternion_plugin_test PRIVATE
    plotjuggler_sdk::plugin_host
    plotjuggler_sdk::plugin_sdk
    GTest::gtest_main
  )
  add_test(NAME quaternion_plugin_test COMMAND quaternion_plugin_test)
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/HardenPluginExports.cmake)
pj_harden_plugin_exports(toolbox_quaternion_plugin
  REQUIRED_EXPORTS PJ_get_toolbox_vtable PJ_get_dialog_vtable)
