find_package(nlohmann_json REQUIRED)
find_package(ixwebsocket REQUIRED)

# Fix ixwebsocket include dirs when built inside the PJ4 tree without conan toolchain.
if(DEFINED IXWEBSOCKET_INCLUDE_DIR AND TARGET ixwebsocket::ixwebsocket)
  set_target_properties(ixwebsocket::ixwebsocket PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${IXWEBSOCKET_INCLUDE_DIR}")
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/CPM.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/EmbedUi.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/EmbedManifest.cmake)

# The CANsub stream decoder of CSS Electronics' C SDK, pinned by commit tarball + SHA256 and compiled
# unmodified (cmake/cansub_protocol.cmake). The SDK is not otherwise built.
CPMAddPackage(
  NAME c_cpp_sdk_cansub
  URL https://github.com/CSS-Electronics/c-cpp-sdk-cansub/archive/afbc7d1e2c276d133b5ae72065c04ab5044ea40d.tar.gz
  URL_HASH SHA256=ace00739cb6793fbf21b85581a2d9853ab0720a557b89363e3dc79aa635bf80b
  DOWNLOAD_ONLY YES
)
include(${CMAKE_CURRENT_LIST_DIR}/cmake/cansub_protocol.cmake)
pj_add_cansub_protocol_library(cansub_protocol ${c_cpp_sdk_cansub_SOURCE_DIR})

add_library(cansub_frame_decoder STATIC cansub_frame_decoder.cpp)
set_target_properties(cansub_frame_decoder PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(cansub_frame_decoder PUBLIC cxx_std_20)
target_compile_options(cansub_frame_decoder PRIVATE ${PJ_WARNING_FLAGS})
target_include_directories(cansub_frame_decoder PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cansub_frame_decoder PUBLIC cansub_protocol)

# The WebSocket transport is common/websocket and REST is cansub_rest: their IXWebSocket backends here;
# a WebAssembly build compiles their browser backends instead and needs no IXWebSocket.
add_library(cansub_source_plugin SHARED cansub_source.cpp cansub_dialog.cpp cansub_phy.cpp cansub_rest_native.cpp)
target_compile_features(cansub_source_plugin PRIVATE cxx_std_20)
target_compile_options(cansub_source_plugin PRIVATE ${PJ_WARNING_FLAGS})
target_link_libraries(cansub_source_plugin PRIVATE
  plotjuggler_sdk::plugin_sdk nlohmann_json::nlohmann_json cansub_frame_decoder pj_can_dbc pj_websocket_native
  ixwebsocket::ixwebsocket
)

pj_embed_ui(cansub_source_plugin
  UI_FILE  ${CMAKE_CURRENT_SOURCE_DIR}/cansub_dialog.ui
  HEADER   ${CMAKE_CURRENT_BINARY_DIR}/generated/cansub_dialog_ui.hpp
  VAR_NAME kCansubDialogUi
)

pj_embed_manifest(cansub_source_plugin
  HEADER   ${CMAKE_CURRENT_BINARY_DIR}/generated/cansub_manifest.hpp
  VAR_NAME kCansubManifest
)

# Sidecar .pjmanifest.json (manifest.json + abi_major + family) the host scans before dlopen.
pj_emit_plugin_manifest(cansub_source_plugin
  FAMILY        data_source
  MANIFEST_FILE ${CMAKE_CURRENT_SOURCE_DIR}/manifest.json
)

# The frame decoder against synthetic streams, the bit-rate presets, and the source and dialog against the
# fake transport and a fake REST API (in cansub_source_test.cpp).
add_executable(cansub_source_test
  tests/cansub_frame_decoder_test.cpp
  tests/cansub_phy_test.cpp
  tests/cansub_source_test.cpp
  cansub_dialog.cpp
  cansub_phy.cpp
)
target_compile_features(cansub_source_test PRIVATE cxx_std_20)
target_compile_options(cansub_source_test PRIVATE ${PJ_WARNING_FLAGS})
target_include_directories(cansub_source_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}/generated
  ${CMAKE_CURRENT_LIST_DIR}/../common/can_dbc/tests
)
target_link_libraries(cansub_source_test PRIVATE
  plotjuggler_sdk::plugin_sdk plotjuggler_sdk::plugin_host nlohmann_json::nlohmann_json cansub_frame_decoder pj_can_dbc
  pj_websocket_fake pj_test_support GTest::gtest_main
)
# cansub_dialog.cpp includes the headers generated for the plugin target above.
add_dependencies(cansub_source_test cansub_source_plugin)
add_test(NAME cansub_source_test COMMAND cansub_source_test)

include(${CMAKE_CURRENT_LIST_DIR}/../cmake/HardenPluginExports.cmake)
pj_harden_plugin_exports(cansub_source_plugin
  REQUIRED_EXPORTS PJ_get_data_source_vtable PJ_get_dialog_vtable)
