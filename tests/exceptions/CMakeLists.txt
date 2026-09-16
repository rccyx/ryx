add_ryx_test(ryx_exception_sync_propagation sync_propagation.cpp)
add_ryx_test(ryx_exception_async_propagation async_propagation.cpp)
add_ryx_executable(ryx_exceptions boundary_demo.cpp)

foreach(scenario IN ITEMS failure success)
  add_test(NAME ryx_exception_boundary_${scenario}
    COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:ryx_exceptions>"
      "-DSCENARIO=${scenario}" -P "${CMAKE_CURRENT_SOURCE_DIR}/verify_boundary_output.cmake")
endforeach()
