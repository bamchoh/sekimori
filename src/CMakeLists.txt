add_library(sekimori_core STATIC
  core/bytes.cpp
  core/log.cpp
  core/i18n.cpp
  core/i18n_ja.cpp
  core/fault.cpp
  core/transport/tcp.cpp
  core/transport/udp.cpp
  core/transport/serial.cpp
  core/transport/loopback.cpp
  core/modbus/pdu.cpp
  core/modbus/frame.cpp
  core/modbus/server.cpp
  core/modbus/client.cpp
  core/modbus/protocol.cpp
  core/protocol/memory.cpp
  core/protocol/protocol.cpp
  core/protocol/request_client.cpp
  core/protocol/frame_cutter.cpp
  core/fins/fins.cpp
  core/fins/protocol.cpp
  core/slmp/slmp.cpp
  core/slmp/ascii.cpp
  core/slmp/request.cpp
  core/slmp/protocol.cpp
  core/enip/cip.cpp
  core/enip/io.cpp
  core/enip/logix.cpp
  core/enip/protocol.cpp
  core/keyence_kv/protocol.cpp
  core/mewtocol/protocol.cpp
  core/fa_m3/protocol.cpp
  core/omron_hostlink/protocol.cpp
  core/mc_serial/protocol.cpp
  core/mc_1e/protocol.cpp
  core/compoway_f/protocol.cpp
  core/df1/protocol.cpp
  core/ads/protocol.cpp
  core/fatek/protocol.cpp
  core/directnet/protocol.cpp
  core/saia_sbus/protocol.cpp
  core/dlt645/protocol.cpp
  core/bacnet/protocol.cpp
  core/xgt/cnet.cpp
  core/xgt/device.cpp
  core/xgt/protocol.cpp
  core/memlink/protocol.cpp
  core/scenario/condition.cpp
  core/scenario/config.cpp
  core/scenario/link.cpp
  core/scenario/scenario.cpp
  core/scenario/server_host.cpp
  core/scenario/simulate.cpp
  core/http/http_server.cpp
  core/http/api.cpp
  core/http/websocket.cpp
)
target_include_directories(sekimori_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
# yaml-cpp is public: a protocol (also one defined in a test) reads its own YAML keys.
target_link_libraries(sekimori_core
  PUBLIC sekimori_asio nlohmann_json::nlohmann_json ${SEKIMORI_YAML})
if(WIN32)
  # timeBeginPeriod: EtherNet/IP I/O needs 1 ms timers (core/enip/io.cpp).
  target_link_libraries(sekimori_core PRIVATE winmm)
endif()

# The browser UI (web/, React + Vite) is built into one HTML file and embedded.
set(SEKIMORI_WEB_CPP ${CMAKE_CURRENT_BINARY_DIR}/web_index.cpp)
sekimori_web_page(SEKIMORI_WEB_HTML)
sekimori_embed_file(${SEKIMORI_WEB_HTML} index_html ${SEKIMORI_WEB_CPP})

# What both programs run behind the UI (HTTP API on 127.0.0.1, the embedded page).
add_library(sekimori_backend STATIC app/backend.cpp ${SEKIMORI_WEB_CPP})
target_include_directories(sekimori_backend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/app)
target_link_libraries(sekimori_backend PUBLIC sekimori_core)
target_compile_definitions(sekimori_backend PUBLIC SEKIMORI_VERSION="${PROJECT_VERSION}")

# sekimori-cli: run scenarios (CI), serve the UI for UI development.
add_executable(sekimori-cli app/cli_main.cpp)
if(WIN32)
  target_sources(sekimori-cli PRIVATE app/sekimori.rc)
endif()
target_link_libraries(sekimori-cli PRIVATE sekimori_backend)

# sekimori: the UI in a WebView2 window. Windows only.
if(WIN32)
  add_executable(sekimori WIN32 app/gui_main.cpp app/sekimori.rc)
  target_link_libraries(sekimori PRIVATE sekimori_backend webview::core shell32 ole32)
  target_compile_definitions(sekimori PRIVATE UNICODE _UNICODE)
endif()
