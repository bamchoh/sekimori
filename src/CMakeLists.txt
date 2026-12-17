add_library(sekimori_core STATIC
  core/bytes.cpp
  core/log.cpp
  core/fault.cpp
  core/transport/tcp.cpp
  core/transport/udp.cpp
  core/transport/serial.cpp
  core/transport/loopback.cpp
  core/modbus/pdu.cpp
  core/modbus/frame.cpp
  core/modbus/server.cpp
  core/modbus/client.cpp
  core/scenario/config.cpp
  core/scenario/scenario.cpp
  core/scenario/server_host.cpp
  core/http/http_server.cpp
  core/http/api.cpp
)
target_include_directories(sekimori_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(sekimori_core
  PUBLIC sekimori_asio nlohmann_json::nlohmann_json
  PRIVATE ${SEKIMORI_YAML})

set(SEKIMORI_WEB_CPP ${CMAKE_CURRENT_BINARY_DIR}/web_index.cpp)
sekimori_embed_file(${PROJECT_SOURCE_DIR}/web/index.html index_html ${SEKIMORI_WEB_CPP})

add_executable(sekimori app/main.cpp ${SEKIMORI_WEB_CPP})
target_link_libraries(sekimori PRIVATE sekimori_core)
target_compile_definitions(sekimori PRIVATE SEKIMORI_VERSION="${PROJECT_VERSION}")
