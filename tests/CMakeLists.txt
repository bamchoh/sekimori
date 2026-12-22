add_executable(sekimori_tests
  main.cpp
  test_bytes_frame.cpp
  test_pdu.cpp
  test_fault.cpp
  test_scenario.cpp
  test_api.cpp
  test_i18n.cpp
  test_simulate.cpp
  test_link.cpp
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

# The protocol templates (tools/protocol_template*, copied by tools/new_protocol.py) are built and
# tested here so they keep working. Each registers itself only in its own program.
function(sekimori_template_test target dir name)
  add_executable(${target}
    main.cpp
    ${dir}/src/core/${name}/protocol.cpp
    ${dir}/tests/test_${name}.cpp
  )
  target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${dir}/src/core)
  target_link_libraries(${target} PRIVATE sekimori_core doctest::doctest)
  target_compile_definitions(${target} PRIVATE SEKIMORI_EXAMPLES_DIR="${dir}/examples")
  add_test(NAME ${target} COMMAND ${target})
endfunction()
sekimori_template_test(sekimori_template_tests ${PROJECT_SOURCE_DIR}/tools/protocol_template example)
sekimori_template_test(sekimori_template_ascii_tests ${PROJECT_SOURCE_DIR}/tools/protocol_template_ascii example_ascii)
