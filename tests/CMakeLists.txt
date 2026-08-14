set(suites sync async task contracts result composition)
if(NOT DISABLE_EXCEPTIONS)
  list(APPEND suites exceptions)
endif()

foreach(suite IN LISTS suites)
  add_executable(ryx_${suite} ${suite}.cpp)
  target_link_libraries(ryx_${suite} PRIVATE ryx::ryx)
  enable_warnings(ryx_${suite})
  enable_sanitizers(ryx_${suite})
  if(NOT suite STREQUAL "exceptions")
    add_test(NAME ryx_${suite} COMMAND ryx_${suite})
  endif()
endforeach()

add_test(NAME ryx_task_await_consumed
  COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_task>"
    "-DARG=--await-moved" "-DEXPECTED_STATUS=91"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_exit.cmake")

add_test(NAME ryx_task_terminate_from_match
  COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_task>"
    "-DARG=--terminate" "-DEXPECTED_STATUS=91"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_exit.cmake")

if(TARGET ryx_exceptions)
  foreach(scenario IN ITEMS failure success)
    add_test(NAME ryx_exceptions_${scenario}
      COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_exceptions>"
        "-DSCENARIO=${scenario}" -P "${CMAKE_CURRENT_SOURCE_DIR}/exceptions.cmake")
  endforeach()
endif()

function(expect_rejection scenario diagnostic)
  try_compile(compiled
    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/compile_fail.cpp"
    NO_CACHE
    COMPILE_DEFINITIONS "-D${scenario}"
    CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${PROJECT_SOURCE_DIR}/include"
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    OUTPUT_VARIABLE build_log
  )
  if(compiled OR NOT build_log MATCHES "${diagnostic}")
    message(FATAL_ERROR "${scenario} did not fail as expected\n${build_log}")
  endif()
endfunction()

foreach(scenario IN ITEMS MISSING_ARM UNKNOWN_ARM DUPLICATE_ARM MISSING_CHILD_ARM)
  expect_rejection(${scenario} "ryx match requires exactly one on arm per tag")
endforeach()
foreach(scenario IN ITEMS DUPLICATE_TAG DUPLICATE_CHILD_TAG DUPLICATE_SIBLING_TAG)
  expect_rejection(${scenario} "ryx requires unique tags across the chain")
endforeach()
foreach(scenario IN ITEMS WRONG_RETURN WRONG_ASYNC_RETURN)
  expect_rejection(${scenario} "ryx match arms must return the same type")
endforeach()
foreach(scenario IN ITEMS VOID_STAGE_ARITY VOID_MATCH_ARITY)
  expect_rejection(${scenario} "ryx callback after void takes no arguments")
endforeach()
expect_rejection(VALUE_STAGE_ARITY "ryx callback must accept the previous value")
expect_rejection(WRONG_ERROR_TYPE "ryx error handler must accept its tagged failure type")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
  target_sources(ryx_task PRIVATE no_exceptions.cpp)
  target_compile_definitions(ryx_task PRIVATE RYX_NO_EXCEPTIONS_OBJECT)
  set_source_files_properties(no_exceptions.cpp PROPERTIES COMPILE_OPTIONS "-fno-exceptions")
endif()
