# 3.24 rather than 3.20: FindVulkan only exports the Vulkan::glslc target from 3.24
# onwards, and the viewer's shaders are compiled to SPIR-V through it.
cmake_minimum_required(VERSION 3.24)
project(linear LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# -march=native is in the spec's build line. Off by default for anyone cross-building
# or shipping the binary elsewhere; the optimiser is a hot inner loop so it matters.
option(LINEAR_NATIVE_ARCH "Build with -march=native" ON)

option(LINEAR_BUILD_VIEWER "Build the Vulkan viewer" ON)

# GLFW's Wayland backend dlopens libdecor for client-side decorations. Without
# libdecor-0-dev installed you get a window with no title bar -- which is exactly
# where the live stats go. XWayland is the safer default; flip this on once libdecor
# is available if you want the native backend.
option(LINEAR_GLFW_WAYLAND "Build GLFW with the native Wayland backend instead of X11" OFF)

# ---------------------------------------------------------------------------
# Core library. Everything except main() lives here so the tests can link it.
# ---------------------------------------------------------------------------
add_library(linear_core STATIC
  src/stb.cpp
  src/image_io.cpp
  src/optimizer.cpp
  src/lines_export.cpp
  src/runner.cpp
)
target_include_directories(linear_core PUBLIC src third_party/stb)

# Runner drives the optimiser on a worker thread. Nothing else in the core needs
# threads, and the viewer is not required for this -- the headless path can use it too.
find_package(Threads REQUIRED)
target_link_libraries(linear_core PUBLIC Threads::Threads)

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

include(FetchContent)

# ---------------------------------------------------------------------------
# Viewer (optional)
#
# Kept entirely separate from linear_core so the optimiser, the tests and the
# headless path still build and pass on a machine with no Vulkan, no GPU and no
# window system. Configure with -DLINEAR_BUILD_VIEWER=OFF to skip it explicitly.
# ---------------------------------------------------------------------------
if(LINEAR_BUILD_VIEWER)
  find_package(Vulkan QUIET)
  if(NOT Vulkan_FOUND)
    message(STATUS "linear: Vulkan not found -- viewer disabled (apt install libvulkan-dev)")
    set(LINEAR_BUILD_VIEWER OFF)
  elseif(NOT TARGET Vulkan::glslc)
    message(STATUS "linear: no SPIR-V compiler -- viewer disabled (apt install glslc)")
    set(LINEAR_BUILD_VIEWER OFF)
  else()
    message(STATUS "linear: Vulkan ${Vulkan_VERSION} -- building the viewer")
  endif()
endif()

if(LINEAR_BUILD_VIEWER)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
  set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_X11      ON  CACHE BOOL "" FORCE)
  set(GLFW_BUILD_WAYLAND  ${LINEAR_GLFW_WAYLAND} CACHE BOOL "" FORCE)

  # Fetched rather than taken from the system: Ubuntu 24.04 ships GLFW 3.3.10 split
  # awkwardly across libglfw3 / libglfw3-wayland, and glm is a thousand headers that
  # would be silly to vendor by hand. Pinned to exact tags -- CMake 4.x rejects the
  # pre-3.5 cmake_minimum_required that older revisions of both still carry.
  FetchContent_Declare(glfw URL https://github.com/glfw/glfw/archive/refs/tags/3.4.zip)
  FetchContent_Declare(glm  URL https://github.com/g-truc/glm/archive/refs/tags/1.0.1.zip)

  # Dear ImGui ships no CMakeLists of its own -- the documented way to use it is to
  # compile the handful of sources into your own target, which is what happens below.
  # MakeAvailable therefore only downloads it; there is no add_subdirectory to do.
  #
  # Pinned to 1.91.9b rather than the 1.92 line: 1.92 reworked the font atlas to be
  # dynamic and added fields to ImGui_ImplVulkan_InitInfo, and there is nothing in it
  # this viewer wants.
  FetchContent_Declare(imgui URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.zip)
  FetchContent_MakeAvailable(glfw glm imgui)

  add_library(imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp"
  )
  target_include_directories(imgui SYSTEM PUBLIC
    "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
  target_link_libraries(imgui PUBLIC glfw Vulkan::Vulkan)

  # Third-party, and it does not build clean under this project's warning level.
  if(NOT MSVC)
    target_compile_options(imgui PRIVATE -w)
  endif()

  # glslc's -mfmt=c emits a bare C initialiser list, braces included, so embedding
  # SPIR-V needs no generator tool of our own:
  #     static const uint32_t kSpv[] =
  #     #include "shaders/thing.vert.inc"
  #     ;
  # Embedded rather than loaded at runtime so the binary stays self-contained and
  # does not care what directory it is run from.
  function(linear_add_shader OUT_VAR SRC NAME)
    set(dst "${CMAKE_CURRENT_BINARY_DIR}/shaders/${NAME}.inc")
    add_custom_command(
      OUTPUT "${dst}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
      COMMAND Vulkan::glslc --target-env=vulkan1.0 -mfmt=c -O
              "${CMAKE_CURRENT_SOURCE_DIR}/${SRC}" -o "${dst}"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${SRC}"
      COMMENT "glslc ${SRC}"
      VERBATIM)
    set(${OUT_VAR} "${dst}" PARENT_SCOPE)
  endfunction()

  linear_add_shader(SPV_LINE_VERT src/viewer/shaders/line.vert     line.vert)
  linear_add_shader(SPV_LINE_FRAG src/viewer/shaders/line.frag     line.frag)
  linear_add_shader(SPV_DENS_FRAG src/viewer/shaders/density.frag  density.frag)
  linear_add_shader(SPV_TONE_VERT src/viewer/shaders/tonemap.vert  tonemap.vert)
  linear_add_shader(SPV_TONE_FRAG src/viewer/shaders/tonemap.frag  tonemap.frag)
  add_custom_target(linear_shaders DEPENDS
    ${SPV_LINE_VERT} ${SPV_LINE_FRAG} ${SPV_DENS_FRAG} ${SPV_TONE_VERT} ${SPV_TONE_FRAG})

  add_library(linear_viewer STATIC
    src/viewer/vk_context.cpp
    src/viewer/line_renderer.cpp
    src/viewer/density_target.cpp
    src/viewer/ui_panel.cpp
    src/viewer/viewer.cpp
  )
  add_dependencies(linear_viewer linear_shaders)
  target_include_directories(linear_viewer PUBLIC src/viewer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(linear_viewer PUBLIC linear_core glfw glm::glm Vulkan::Vulkan PRIVATE imgui)
  target_compile_definitions(linear_viewer PUBLIC
    LINEAR_HAVE_VIEWER=1
    GLFW_INCLUDE_VULKAN
    GLM_FORCE_DEPTH_ZERO_TO_ONE  # Vulkan clip space is [0,1], not OpenGL's [-1,1]
    GLM_FORCE_RADIANS
  )

  target_link_libraries(linear PRIVATE linear_viewer)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/archive/03597a01ee50ed33e9dfd640b249b4be3799d395.zip
)
FetchContent_MakeAvailable(googletest)

enable_testing()
include(GoogleTest)

set(LINEAR_TEST_SOURCES
  tests/test_image_io.cpp
  tests/test_raster.cpp
  tests/test_optimizer.cpp
  tests/test_placement.cpp
  tests/test_equivalence.cpp
  tests/test_adaptive.cpp
  tests/test_cull.cpp
  tests/test_refit.cpp
  tests/test_view.cpp
  tests/test_transform.cpp
  tests/test_lines_export.cpp
  tests/test_runner.cpp
)

# The camera is pure glm arithmetic with no Vulkan in it, so it is testable -- but
# only when the viewer is configured, since that is what brings glm in. The motion
# smoother needs neither glm nor Vulkan, only Line, and rides along on the same
# include path.
if(LINEAR_BUILD_VIEWER)
  list(APPEND LINEAR_TEST_SOURCES tests/test_camera.cpp tests/test_motion.cpp)
endif()

add_executable(linear_tests ${LINEAR_TEST_SOURCES})
target_link_libraries(linear_tests PRIVATE linear_core GTest::gtest_main)

# glm only -- deliberately NOT Vulkan or GLFW, so the suite still runs headless.
if(LINEAR_BUILD_VIEWER)
  target_include_directories(linear_tests PRIVATE src/viewer)
  target_link_libraries(linear_tests PRIVATE glm::glm)
  target_compile_definitions(linear_tests PRIVATE
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_FORCE_RADIANS
  )
endif()
target_compile_definitions(linear_tests PRIVATE
  LINEAR_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  LINEAR_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
)
# PRE_TEST rather than the default POST_BUILD: discovery runs the test binary to
# enumerate cases, and doing that at build time breaks sanitizer builds -- a
# ThreadSanitizer binary needs ASLR disabled to start at all, and its startup blows
# past the discovery timeout, after which CMake deletes the executable it just linked.
# Deferring discovery to test time keeps `-fsanitize=thread` builds usable.
gtest_discover_tests(linear_tests DISCOVERY_MODE PRE_TEST)
