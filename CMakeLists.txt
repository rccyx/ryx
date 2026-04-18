cmake_minimum_required(VERSION 3.25)
project(ryx LANGUAGES CXX)

include(GNUInstallDirs)

# header-only interface library target
add_library(ryx INTERFACE)
add_library(ryx::ryx ALIAS ryx)

# require c++23 (<expected>, <coroutine>, and structural string-literal nttps like ryx::step<"Tag">).
target_compile_features(ryx INTERFACE cxx_std_23)

# expose include/ during local builds and the installed include dir after cmake --install.
target_include_directories(
  ryx INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)

# package and export rules so external projects can consume ryx via find_package(ryx CONFIG).
install(TARGETS ryx EXPORT ryxTargets)
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT ryxTargets
  FILE ryxConfig.cmake
  NAMESPACE ryx::
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ryx"
)

# everything below only runs in dev
# ----
if(PROJECT_IS_TOP_LEVEL)
  # enforce strict iso c++23 without compiler-specific gnu/msvc extensions.
  set(CMAKE_CXX_EXTENSIONS OFF)

  # opt-in developer toggles driven by CMakePresets.json.
  option(ENABLE_CLANG_TIDY "run clang-tidy static analysis during test compilation" OFF)
  option(ENABLE_CPPCHECK "run cppcheck static analysis during test compilation" OFF)
  option(DISABLE_EXCEPTIONS "build tests with -fno-exceptions -fno-rtti to verify zero-exception mode" OFF)

  # wire clang-tidy into the compiler pipeline when the lint preset is active.
  if(ENABLE_CLANG_TIDY)
    find_program(CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
    set(CMAKE_CXX_CLANG_TIDY "${CLANG_TIDY_EXE}")
  endif()

  # wire cppcheck alongside clang-tidy when the lint preset is active.
  if(ENABLE_CPPCHECK)
    find_program(CPPCHECK_EXE NAMES cppcheck REQUIRED)
    set(CMAKE_CXX_CPPCHECK
      "${CPPCHECK_EXE}"
      "--enable=warning,style,performance,portability"
      "--std=c++23"
      "--error-exitcode=1"
      "--inline-suppr"
      "--suppress=missingIncludeSystem"
      "--suppress=unmatchedSuppression"
    )
  endif()

  # verify ryx headers compile and run cleanly when exceptions and rtti are stripped globally.
  # tests that explicitly exercise try/catch or std::rethrow_exception guard on __cpp_exceptions.
  if(DISABLE_EXCEPTIONS)
    if(MSVC)
      add_compile_options(/EHs-c- /GR-)
    else()
      add_compile_options(-fno-exceptions -fno-rtti)
    endif()
  endif()

  include(CTest)
  if(BUILD_TESTING)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
    include(Warnings)
    include(Sanitizers)
    add_subdirectory(tests)
  endif()
endif()