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
  test_fins.cpp
  test_slmp.cpp
  test_enip.cpp
)
target_link_libraries(sekimori_tests PRIVATE sekimori_core doctest::doctest)
target_compile_definitions(sekimori_tests PRIVATE SEKIMORI_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/examples")
add_test(NAME sekimori_tests COMMAND sekimori_tests)
