cmake_minimum_required(VERSION 3.20)
project(linear LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# -march=native is in the spec's build line. Off by default for anyone cross-building
# or shipping the binary elsewhere; the optimiser is a hot inner loop so it matters.
option(LINEAR_NATIVE_ARCH "Build with -march=native" ON)

# ---------------------------------------------------------------------------
# Core library. Everything except main() lives here so the tests can link it.
# ---------------------------------------------------------------------------
add_library(linear_core STATIC
  src/stb.cpp
  src/image_io.cpp
  src/optimizer.cpp
)
target_include_directories(linear_core PUBLIC src third_party/stb)

if(MSVC)
  target_compile_options(linear_core PUBLIC $<$<CONFIG:Release>:/O2>)
else()
  target_compile_options(linear_core PUBLIC $<$<CONFIG:Release>:-O3>)
  if(LINEAR_NATIVE_ARCH)
    target_compile_options(linear_core PUBLIC $<$<CONFIG:Release>:-march=native>)
  endif()
endif()

# stb is third-party; its warnings are not ours to fix.
if(NOT MSVC)
  set_source_files_properties(src/stb.cpp PROPERTIES COMPILE_OPTIONS "-w")
endif()

add_executable(linear src/main.cpp)
target_link_libraries(linear PRIVATE linear_core)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/archive/03597a01ee50ed33e9dfd640b249b4be3799d395.zip
)
FetchContent_MakeAvailable(googletest)

enable_testing()
include(GoogleTest)

add_executable(linear_tests
  tests/test_image_io.cpp
  tests/test_raster.cpp
  tests/test_optimizer.cpp
  tests/test_equivalence.cpp
)
target_link_libraries(linear_tests PRIVATE linear_core GTest::gtest_main)
target_compile_definitions(linear_tests PRIVATE
  LINEAR_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  LINEAR_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
)
gtest_discover_tests(linear_tests)
