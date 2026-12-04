add_ryx_tests(access.cpp construction.cpp monadic.cpp transformation.cpp)

if(NOT DISABLE_EXCEPTIONS)
  add_ryx_tests(failed_value_access.cpp)
endif()
