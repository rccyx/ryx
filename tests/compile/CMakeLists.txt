if(NOT DEFINED CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 23)
endif()

function(expect_rejections source diagnostic)
  foreach(scenario IN LISTS ARGN)
    try_compile(compiled
      SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/${source}"
      NO_CACHE
      COMPILE_DEFINITIONS "-D${scenario}"
      CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${PROJECT_SOURCE_DIR}/include"
      CXX_STANDARD ${CMAKE_CXX_STANDARD}
      CXX_STANDARD_REQUIRED ON
      CXX_EXTENSIONS ${CMAKE_CXX_EXTENSIONS}
      OUTPUT_VARIABLE build_log
    )
    if(compiled OR NOT build_log MATCHES "${diagnostic}")
      message(FATAL_ERROR
        "${source} (${scenario}) did not fail as expected\n${build_log}"
      )
    endif()
  endforeach()
endfunction()

expect_rejections(match_arms.cpp "ryx match requires exactly one on arm per tag"
  MISSING_ARM UNKNOWN_ARM DUPLICATE_ARM MISSING_CHILD_ARM)
expect_rejections(unique_tags.cpp "ryx requires unique tags across the chain"
  DUPLICATE_TAG DUPLICATE_CHILD_TAG DUPLICATE_SIBLING_TAG DUPLICATE_DESCRIBED_TAG)
expect_rejections(callback_signatures.cpp
  "ryx match arms must return the same type" WRONG_RETURN WRONG_ASYNC_RETURN)
expect_rejections(callback_signatures.cpp
  "ryx callback after void takes no arguments" VOID_STAGE_ARITY VOID_MATCH_ARITY)
expect_rejections(callback_signatures.cpp
  "ryx callback must accept the previous value" VALUE_STAGE_ARITY)
expect_rejections(callback_signatures.cpp
  "ryx error handler must accept its tagged failure type"
  WRONG_ERROR_TYPE WRONG_MSG_TYPE WRONG_CONTEXT_TYPE)
expect_rejections(stage_messages.cpp "ryx msg already set for stage" DUPLICATE_MSG)
expect_rejections(stage_messages.cpp "ryx msg must not be empty" EMPTY_MSG)
expect_rejections(stage_messages.cpp "ryx msg requires a tagged stage" NESTED_MSG)
expect_rejections(result_monadic.cpp "ryx and_then requires the same error type"
  AND_THEN_ERROR)
expect_rejections(result_monadic.cpp "ryx or_else requires the same value type"
  OR_ELSE_VALUE)
expect_rejections(result_monadic.cpp
  "ryx and_then requires a Result or std::expected" AND_THEN_RAW)
expect_rejections(result_monadic.cpp
  "ryx or_else requires a Result or std::expected" OR_ELSE_RAW)
expect_rejections(result_monadic.cpp
  "ryx transform requires an object or void value" TRANSFORM_REFERENCE)
