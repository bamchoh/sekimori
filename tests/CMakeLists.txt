add_executable(sekimori_tests
  main.cpp
  test_bytes_frame.cpp
  test_pdu.cpp
  test_fault.cpp
  test_scenario.cpp
  test_api.cpp
  test_i18n.cpp
  test_simulate.cpp
  test_protocol.cpp
  test_protocol_sdk.cpp
  test_fins.cpp
  test_slmp.cpp
  test_enip.cpp
  test_enip_io.cpp
  test_keyence_kv.cpp
  test_mewtocol.cpp
  test_fa_m3.cpp
  test_omron_hostlink.cpp
  test_mc_serial.cpp
  test_mc_1e.cpp
  test_compoway_f.cpp
  test_df1.cpp
  test_ads.cpp
  test_xgt.cpp
  test_fatek.cpp
  test_directnet.cpp
  test_memlink.cpp
  test_saia_sbus.cpp
  test_dlt645.cpp
  test_bacnet.cpp
)
target_link_libraries(sekimori_tests PRIVATE sekimori_core doctest::doctest)
target_compile_definitions(sekimori_tests PRIVATE SEKIMORI_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/examples")
add_test(NAME sekimori_tests COMMAND sekimori_tests)

# The protocol template (tools/protocol_template, copied by tools/new_protocol.py) is built and
# tested here so it keeps working. It registers itself only in this program.
set(SEKIMORI_TEMPLATE_DIR ${PROJECT_SOURCE_DIR}/tools/protocol_template)
add_executable(sekimori_template_tests
  main.cpp
  ${SEKIMORI_TEMPLATE_DIR}/src/core/example/protocol.cpp
  ${SEKIMORI_TEMPLATE_DIR}/tests/test_example.cpp
)
target_include_directories(sekimori_template_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${SEKIMORI_TEMPLATE_DIR}/src/core)
target_link_libraries(sekimori_template_tests PRIVATE sekimori_core doctest::doctest)
target_compile_definitions(sekimori_template_tests PRIVATE SEKIMORI_EXAMPLES_DIR="${SEKIMORI_TEMPLATE_DIR}/examples")
add_test(NAME sekimori_template_tests COMMAND sekimori_template_tests)
