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
  if(NOT DEFINED CMAKE_CXX_STANDARD OR CMAKE_CXX_STANDARD MATCHES "^(98|11|14|17|20)$")
    set(CMAKE_CXX_STANDARD 23)
  endif()
  set(CMAKE_CXX_STANDARD_REQUIRED ON)

  # disable compiler-specific extensions (-std=c++23 instead of -std=gnu++23) for strict portability.
  if(NOT DEFINED CMAKE_CXX_EXTENSIONS)
    set(CMAKE_CXX_EXTENSIONS OFF)
  endif()

  # opt-in cache toggles controlled by CMakePresets.json.
  option(ENABLE_CLANG_TIDY "run clang-tidy static analysis during test compilation" OFF)
  option(ENABLE_CPPCHECK "run cppcheck static analysis during test compilation" OFF)
  option(DISABLE_EXCEPTIONS "compile tests with -fno-exceptions -fno-rtti to verify zero-exception mode" OFF)

  # attach clang-tidy to every c++ compilation unit when the lint preset is active.
  if(ENABLE_CLANG_TIDY)
    find_program(CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
    set(CMAKE_CXX_CLANG_TIDY "${CLANG_TIDY_EXE}")
  endif()

  # attach cppcheck static analysis alongside clang-tidy when the lint preset is active.
  if(ENABLE_CPPCHECK)
    find_program(CPPCHECK_EXE NAMES cppcheck REQUIRED)
    set(CMAKE_CXX_CPPCHECK
      "${CPPCHECK_EXE}"
      # clang-tidy owns style checks.
      "--enable=warning,performance,portability"
      # parse source files using c++23 syntax rules.
      "--std=c++23"
      # return exit code 1 if any issue is found so the build fails.
      "--error-exitcode=1"
      # allow `// cppcheck-suppress <id>` comments when needed.
      "--inline-suppr"
      # ignore missing system headers so cppcheck does not choke on stdlib include paths.
      "--suppress=missingIncludeSystem"
      # do not fail if an inline suppression is inactive in a different compiler configuration.
      "--suppress=unmatchedSuppression"
    )
  endif()

  # strip C++ exceptions and RTTI globally.
  if(DISABLE_EXCEPTIONS)
    if(MSVC)
      # /EHs-c-: disable synchronous and extern "C" exceptions; /GR-: disable runtime type info (dynamic_cast/typeid).
      add_compile_options(/EHs-c- /GR-)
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
