add_ryx_test_executable(ryx_invoice_request invoice_request.cpp)
foreach(scenario IN ITEMS failure success)
  add_test(NAME integration.invoice_request.${scenario}
    COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_invoice_request>"
      "-DSCENARIO=${scenario}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/invoice_output.cmake"
  )
endforeach()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
  add_ryx_tests(task/mixed_exception_modes.cpp)
  target_sources(ryx_integration_task_mixed_exception_modes PRIVATE
    task/no_exceptions_task.cpp
  )
  set_source_files_properties(task/no_exceptions_task.cpp PROPERTIES
    COMPILE_OPTIONS "-fno-exceptions"
  )
endif()
