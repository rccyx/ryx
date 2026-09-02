add_ryx_test(ryx_task_lifecycle lifecycle.cpp)

add_test(NAME ryx_task_await_consumed
  COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_task_lifecycle>"
    "-DARG=--await-moved" "-DEXPECTED_STATUS=91"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/../support/expect_exit.cmake")

add_test(NAME ryx_task_terminate_from_match
  COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_task_lifecycle>"
    "-DARG=--terminate" "-DEXPECTED_STATUS=91"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/../support/expect_exit.cmake")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
  target_sources(ryx_task_lifecycle PRIVATE mixed_exceptions.cpp)
  target_compile_definitions(ryx_task_lifecycle PRIVATE RYX_NO_EXCEPTIONS_OBJECT)
  set_source_files_properties(mixed_exceptions.cpp PROPERTIES COMPILE_OPTIONS "-fno-exceptions")
endif()
