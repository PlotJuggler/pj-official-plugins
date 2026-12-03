# WebAssembly build of this plugin, included by PlotJuggler's browser build (cmake/PjWasmPlugin.cmake),
# on the host's c-cpp-sdk-cansub source tree at this directory's pin (c_cpp_sdk_cansub_SOURCE_DIR).
#
# It connects through the browser's own WebSocket (common/websocket's pj_websocket_wasm) and fetch()
# (cansub_rest_wasm.cpp), which verify the CANsub against the browser's certificate store: the user
# installs the CANsub root.
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/PjWasmPlugin.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../common/websocket/wasm.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../common/can_dbc/wasm.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/cansub_protocol.cmake")

if(NOT TARGET pj_wasm_cansub_protocol)
  pj_add_cansub_protocol_library(pj_wasm_cansub_protocol "${c_cpp_sdk_cansub_SOURCE_DIR}")
endif()

pj_wasm_official_plugin(pj_wasm_cansub_source
  SOURCES cansub_source.cpp cansub_dialog.cpp cansub_phy.cpp cansub_rest_wasm.cpp cansub_frame_decoder.cpp
  MANIFEST cansub_manifest.hpp=kCansubManifest
  UI cansub_dialog.ui=kCansubDialogUi
  DATA_SOURCE CansubSource DIALOG CansubDialog
  LINKS pj_wasm_cansub_protocol pj_can_dbc pj_websocket_wasm nlohmann_json::nlohmann_json)
