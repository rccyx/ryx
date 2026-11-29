add_ryx_tests(ownership.cpp)

add_ryx_test_executable(ryx_task_termination termination.cpp)
foreach(scenario IN ITEMS await_consumed terminate_from_match)
  add_test(NAME task.termination.${scenario}
    COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_task_termination>"
      "-DARG=${scenario}" "-DEXPECTED_STATUS=91"
      -P "${PROJECT_SOURCE_DIR}/tests/harness/expect_exit.cmake")
endforeach()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
  add_ryx_tests(mixed_exception_modes.cpp)
  target_sources(ryx_task_mixed_exception_modes PRIVATE no_exceptions_task.cpp)
  set_source_files_properties(no_exceptions_task.cpp PROPERTIES COMPILE_OPTIONS "-fno-exceptions")
endif()
