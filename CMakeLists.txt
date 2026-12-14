cmake_minimum_required(VERSION 3.28...4.2)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

# ASIO is a Windows-only driver model.
if(NOT OS_WINDOWS)
  message(FATAL_ERROR "${_name} builds on Windows only.")
endif()

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" OFF)
option(ENABLE_QT "Use Qt functionality" OFF)

set(
  OBS_STUDIO_DIR
  ""
  CACHE PATH
  "Local obs-studio checkout (configured) to build against, build first, copy the plugin into and run. Empty: use the template's .deps."
)

include(compilerconfig)
include(defaults)
include(helpers)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/juce.cmake")

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs obs-asio-juce)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets Core)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
endif()

target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/asio-input.cpp src/ring.hpp)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

include("${CMAKE_CURRENT_SOURCE_DIR}/installer/windows/installer.cmake")
obs_asio_add_installer_target(${CMAKE_PROJECT_NAME})

if(OBS_STUDIO_DIR)
  obs_studio_tree_setup_target(${CMAKE_PROJECT_NAME})
endif()

# Unit tests for src/ring.hpp (the audio path between the ASIO callback and OBS sources).
# They need neither OBS, JUCE nor an audio interface.
# Run with: ctest --test-dir build_x64 -C RelWithDebInfo --output-on-failure
option(ENABLE_TESTS "Build the unit tests" OFF)
if(ENABLE_TESTS)
  enable_testing()
  add_executable(
    obs-asio-tests
    tests/test-main.cpp
    tests/test-framework.hpp
    tests/ring-tests.cpp
    tests/ring-stress-tests.cpp
    src/ring.hpp
  )
  target_include_directories(obs-asio-tests PRIVATE src tests)
  # One CTest test per TEST_CASE, so Test Explorer shows them individually. The names are read
  # from the test sources; CMAKE_CONFIGURE_DEPENDS re-runs configure when those files change.
  file(GLOB _test_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*-tests.cpp")
  foreach(_test_source IN LISTS _test_sources)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_test_source}")
    file(STRINGS "${_test_source}" _test_lines REGEX "^TEST_CASE\\(")
    foreach(_test_line IN LISTS _test_lines)
      string(REGEX REPLACE "^TEST_CASE\\(([A-Za-z0-9_]+)\\).*" "\\1" _test_name "${_test_line}")
      add_test(NAME ${_test_name} COMMAND obs-asio-tests "--exact=${_test_name}")
    endforeach()
  endforeach()
endif()
