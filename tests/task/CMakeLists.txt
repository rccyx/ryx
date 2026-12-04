add_ryx_tests(ownership.cpp)

add_ryx_test_executable(ryx_task_termination termination.cpp)
foreach(scenario IN ITEMS await_consumed terminate_from_match)
  add_test(NAME task.termination.${scenario}
    COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_task_termination>"
      "-DARG=${scenario}" "-DEXPECTED_STATUS=91"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_termination.cmake")
endforeach()

if(NOT DISABLE_EXCEPTIONS)
  add_ryx_tests(output_exceptions.cpp)
endif()
