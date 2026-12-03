# cansub_protocol.cmake -- the CANsub stream decoder of CSS Electronics' C SDK
# (CSS-Electronics/c-cpp-sdk-cansub, MIT) as a static library: HDLC unframing, the CRC-32 check and
# the CAN frame layout, compiled unmodified from the SDK tree with the two Zephyr sources it uses.
# The rest of the SDK (its own TLS, HTTP and socket stack) is not built. Shared by the plugin and
# PlotJuggler's WebAssembly build: each fetches the pinned SDK and calls
# pj_add_cansub_protocol_library(<target> <SDK source dir>).
#
# <target> also provides cansub_root_ca.hpp: the CANsub root CA (from the same SDK tree) that the
# device certificates chain to, as kCansubRootCa.
include_guard(GLOBAL)
# At file scope: enable_language() cannot run inside a function.
enable_language(C)

function(pj_add_cansub_protocol_library target sdk_dir)
  get_filename_component(sdk_dir "${sdk_dir}" ABSOLUTE)
  set(_zephyr "${sdk_dir}/src/thirdparty/zephyr-4.5.0")
  add_library(${target} STATIC
    "${sdk_dir}/src/src/cansub_protocol/cansub_protocol_common.c"
    "${sdk_dir}/src/src/cansub_protocol/cansub_protocol_decode.c"
    "${_zephyr}/lib/net_buf/buf_simple.c"
    "${_zephyr}/subsys/crc/crc32_sw.c")
  set_target_properties(${target} PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
  # SYSTEM: the SDK's C headers stay out of the plugins' C++ warning flags.
  target_include_directories(${target} SYSTEM PUBLIC
    "${sdk_dir}/include" "${sdk_dir}/src/src/cansub_protocol" "${_zephyr}/include")
  # What the SDK's own Zephyr CMakeLists sets in place of Kconfig.
  if(CMAKE_C_BYTE_ORDER STREQUAL "BIG_ENDIAN")
    target_compile_definitions(${target} PUBLIC CONFIG_BIG_ENDIAN)
  else()
    target_compile_definitions(${target} PUBLIC CONFIG_LITTLE_ENDIAN)
  endif()

  file(READ "${sdk_dir}/src/src/cansub_root_cert.crt" _pem)
  set(_generated "${CMAKE_CURRENT_BINARY_DIR}/${target}_generated")
  file(CONFIGURE OUTPUT "${_generated}/cansub_root_ca.hpp" CONTENT
    "#pragma once\n\n// Generated from the C SDK's src/src/cansub_root_cert.crt.\ninline constexpr char kCansubRootCa[] = R\"pem(@_pem@)pem\";\n"
    @ONLY)
  target_include_directories(${target} PUBLIC "${_generated}")
endfunction()
