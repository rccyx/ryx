cmake_minimum_required(VERSION 3.25)
project(ryx LANGUAGES CXX)

include(GNUInstallDirs)

add_library(ryx INTERFACE)
add_library(ryx::ryx ALIAS ryx)
target_compile_features(ryx INTERFACE cxx_std_23)
target_include_directories(
  ryx INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)

install(TARGETS ryx EXPORT ryxTargets)
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT ryxTargets
  FILE ryxConfig.cmake
  NAMESPACE ryx::
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ryx"
)

if(PROJECT_IS_TOP_LEVEL)
  set(CMAKE_CXX_EXTENSIONS OFF)
  include(CTest)
  if(BUILD_TESTING)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
    include(Warnings)
    include(Sanitizers)
    add_subdirectory(tests)
  endif()
endif()
