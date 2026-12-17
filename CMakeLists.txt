# require cmake 3.25+ for PROJECT_IS_TOP_LEVEL, cxx_std_23, and preset v6 support.
cmake_minimum_required(VERSION 3.25)

# declare project name and restrict enabled languages to C++ only (skips c compiler checks).
project(ryx LANGUAGES CXX)

# provides standard cross-platform install directories (CMAKE_INSTALL_INCLUDEDIR, CMAKE_INSTALL_LIBDIR).
include(GNUInstallDirs)

# define ryx as a header-only INTERFACE library (no compiled .a/.so binary).
add_library(ryx INTERFACE)
# create namespaced alias ryx::ryx so local builds and find_package() consumers use identical syntax.
add_library(ryx::ryx ALIAS ryx)

# require C++23 (<expected>, <coroutine>, and structural string-literal NTTPs like ryx's "Tag".
target_compile_features(ryx INTERFACE cxx_std_23)

# expose include/ during local development builds and the installed include dir after cmake --install.
target_include_directories(
  ryx INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)

# register target and headers for `cmake --install`.
install(TARGETS ryx EXPORT ryxTargets)
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
# generate ryxConfig.cmake so downstream projects can integrate via `find_package(ryx CONFIG REQUIRED)`.
install(EXPORT ryxTargets
  FILE ryxConfig.cmake
  NAMESPACE ryx::
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ryx"
)

# guard all developer tooling, warnings, sanitizers, and tests so they never leak into downstream consumers.
if(PROJECT_IS_TOP_LEVEL)
  if(NOT DEFINED CMAKE_CXX_STANDARD)
    set(CMAKE_CXX_STANDARD 23)
  elseif(CMAKE_CXX_STANDARD MATCHES "^(98|11|14|17|20)$")
    message(FATAL_ERROR "Ryx requires C++23 or later")
  endif()

  # these are some known toolchain floors. Other compilers must implement the C++23 contract.
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR "Ryx requires GCC 14 or later")
  elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19)
    message(FATAL_ERROR "Ryx requires Clang 19 or later")
  elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 17)
    message(FATAL_ERROR "Ryx requires Xcode 16.4 (Apple Clang 17) or later")
  elseif(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19.52.37029)
    message(FATAL_ERROR "Ryx requires stable MSVC 19.52.37029 or later")
  endif()
  set(CMAKE_CXX_STANDARD_REQUIRED ON)

  # disable compiler-specific extensions (-std=c++23 instead of -std=gnu++23) for strict portability.
  if(NOT DEFINED CMAKE_CXX_EXTENSIONS)
    set(CMAKE_CXX_EXTENSIONS OFF)
  endif()

  option(DISABLE_EXCEPTIONS "compile tests without exceptions and RTTI" OFF)

  # no C++ exceptions and RTTI globally.
  if(DISABLE_EXCEPTIONS)
    if(MSVC)
      # /EHs-c-: disable synchronous and extern "C" exceptions; /GR-: disable runtime type info (dynamic_cast/typeid).
      add_compile_options(/EHs-c- /GR-)
      add_compile_definitions(_HAS_EXCEPTIONS=0)
    else()
      # -fno-exceptions: forbid throw/try/catch. -fno-rtti: strip typeinfo tables and dynamic_cast.
      add_compile_options(-fno-exceptions -fno-rtti)
    endif()
  endif()

  # enable ctest integration (defines BUILD_TESTING option, ON by default for top-level builds).
  include(CTest)
  if(BUILD_TESTING)
    # add cmake/ directory to module search path so include(Warnings) and include(Sanitizers) resolve.
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
    include(Warnings)
    include(Sanitizers)
    add_subdirectory(tests)
  endif()
endif()
