function(add_ryx_test_executable target source)
  add_executable(${target} "${source}")
  target_link_libraries(${target} PRIVATE ryx::ryx)
  target_include_directories(${target} PRIVATE
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/harness"
  )
  enable_warnings(${target})
  enable_sanitizers(${target})
endfunction()

function(add_ryx_tests)
  foreach(source IN LISTS ARGN)
    file(RELATIVE_PATH path
      "${CMAKE_CURRENT_FUNCTION_LIST_DIR}"
      "${CMAKE_CURRENT_SOURCE_DIR}/${source}"
    )
    cmake_path(REMOVE_EXTENSION path)
    string(REPLACE "/" "." test "${path}")
    string(REPLACE "/" "_" target "${path}")
    add_ryx_test_executable(ryx_${target} "${source}")
    add_test(NAME ${test} COMMAND ryx_${target})
  endforeach()
endfunction()

add_subdirectory(chain)
add_subdirectory(compile)
add_subdirectory(result)
add_subdirectory(task)
if(NOT DISABLE_EXCEPTIONS)
  add_subdirectory(integration)
endif()
