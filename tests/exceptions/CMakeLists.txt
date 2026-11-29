add_ryx_tests(sync_propagation.cpp async_propagation.cpp)

add_ryx_test_executable(ryx_invoice_request invoice_request.cpp)
foreach(scenario IN ITEMS failure success)
  add_test(NAME exceptions.invoice_request.${scenario}
    COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_invoice_request>"
      "-DSCENARIO=${scenario}" -P "${CMAKE_CURRENT_SOURCE_DIR}/invoice_output.cmake")
endforeach()
