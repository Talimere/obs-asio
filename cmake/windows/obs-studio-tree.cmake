# obs-asio: build against, build, and run a local obs-studio build tree
#
# When OBS_STUDIO_DIR is set (usually in CMakeUserPresets.json), this module replaces the
# template's buildspec step (.deps download + private OBS build):
#
# * libobs, obs-frontend-api, w32-pthreads, obs-deps and Qt all come from the obs-studio
#   build tree, so the plugin is compiled against exactly the OBS it runs in.
# * obs_studio_tree_setup_target() adds an `obs-studio` target that builds obs-studio
#   (same configuration) before the plugin, copies the plugin into obs-studio's rundir after
#   each build, and adds the `run-obs` launcher (tools/run-obs) as a startup item that runs
#   (Ctrl+F5) or debugs (F5) that OBS in portable mode.
#
# obs-studio must already be configured (cmake --preset ... in OBS_STUDIO_DIR).

include_guard(GLOBAL)

set(OBS_STUDIO_BUILD_DIR "" CACHE PATH "obs-studio build directory (empty: <OBS_STUDIO_DIR>/build_x64)")
option(OBS_STUDIO_BUILD "Build obs-studio before building the plugin" ON)

file(TO_CMAKE_PATH "${OBS_STUDIO_DIR}" _obs_src)
if(OBS_STUDIO_BUILD_DIR)
  file(TO_CMAKE_PATH "${OBS_STUDIO_BUILD_DIR}" _obs_build)
else()
  set(_obs_build "${_obs_src}/build_x64")
endif()

if(NOT EXISTS "${_obs_src}/libobs/obs.h")
  message(FATAL_ERROR "OBS_STUDIO_DIR does not point to an obs-studio checkout: ${_obs_src}")
endif()

if(NOT EXISTS "${_obs_build}/CMakeCache.txt" OR NOT EXISTS "${_obs_build}/libobs/libobsConfig.cmake")
  message(
    FATAL_ERROR
    "obs-studio is not configured in ${_obs_build}.\n"
    "Configure it first, from ${_obs_src}:\n"
    "  cmake --preset windows-x64-local"
  )
endif()

# Switching an existing build directory from the template's .deps to OBS_STUDIO_DIR leaves
# Qt and OBS package paths in the cache that point at the wrong copies.
string(FIND "${CMAKE_PREFIX_PATH};${Qt6_DIR};${libobs_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/.deps" _stale_deps)
if(_stale_deps GREATER -1)
  message(
    FATAL_ERROR
    "This build directory was configured with the template's .deps. Delete it "
    "(build_x64) and configure again."
  )
endif()

load_cache("${_obs_build}" READ_WITH_PREFIX _obs_ CMAKE_PREFIX_PATH CMAKE_GENERATOR CMAKE_GENERATOR_PLATFORM Qt6_DIR)

if(NOT _obs_CMAKE_GENERATOR STREQUAL CMAKE_GENERATOR)
  message(
    FATAL_ERROR
    "obs-studio in ${_obs_build} uses generator '${_obs_CMAKE_GENERATOR}', "
    "but this project uses '${CMAKE_GENERATOR}'. Use the same one for both."
  )
endif()
if(NOT _obs_CMAKE_GENERATOR_PLATFORM MATCHES "^x64")
  message(FATAL_ERROR "obs-studio in ${_obs_build} is not an x64 build (${_obs_CMAKE_GENERATOR_PLATFORM}).")
endif()

message(STATUS "Using obs-studio from ${_obs_src} (build: ${_obs_build})")

# obs-deps and Qt, exactly as obs-studio found them
list(PREPEND CMAKE_PREFIX_PATH ${_obs_CMAKE_PREFIX_PATH})
list(REMOVE_DUPLICATES CMAKE_PREFIX_PATH)
set(Qt6_DIR "${_obs_Qt6_DIR}" CACHE PATH "Qt6 from obs-studio" FORCE)

# libobs' build-tree package config needs obs-studio's finders (FindSIMDe)
list(APPEND CMAKE_MODULE_PATH "${_obs_src}/cmake/finders")

# Build-tree package configs exported by obs-studio
set(libobs_DIR "${_obs_build}/libobs" CACHE PATH "libobs from obs-studio" FORCE)
set(obs-frontend-api_DIR "${_obs_build}/frontend/api" CACHE PATH "obs-frontend-api from obs-studio" FORCE)
set(w32-pthreads_DIR "${_obs_build}/deps/w32-pthreads" CACHE PATH "w32-pthreads from obs-studio" FORCE)

set(OBS_STUDIO_TREE_SOURCE_DIR "${_obs_src}")
set(OBS_STUDIO_TREE_BUILD_DIR "${_obs_build}")

# obs_studio_tree_setup_target: build obs-studio first, copy the plugin into its rundir,
# and set up launching it
function(obs_studio_tree_setup_target target)
  set(_build "${OBS_STUDIO_TREE_BUILD_DIR}")
  set(_rundir "${_build}/rundir/$<CONFIG>")

  if(OBS_STUDIO_BUILD)
    add_custom_target(
      obs-studio
      COMMAND "${CMAKE_COMMAND}" --build "${_build}" --config $<CONFIG> --parallel
      COMMENT "Build obs-studio ($<CONFIG>) in ${_build}"
      VERBATIM
    )
    add_dependencies(${target} obs-studio)
  endif()

  add_custom_command(
    TARGET ${target}
    POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_rundir}/obs-plugins/64bit"
    COMMAND
      "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${target}>"
      "$<$<CONFIG:Debug,RelWithDebInfo,Release>:$<TARGET_PDB_FILE:${target}>>" "${_rundir}/obs-plugins/64bit"
    COMMAND
      "${CMAKE_COMMAND}" -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data"
      "${_rundir}/data/obs-plugins/$<TARGET_FILE_BASE_NAME:${target}>"
    COMMENT "Copy ${target} into obs-studio rundir (${_rundir})"
    VERBATIM
  )

  # Launcher: an executable startup item for Visual Studio's CMake mode. Building it builds
  # the plugin (and so obs-studio) first; running it starts obs64.exe --portable, and under
  # the debugger (F5) it attaches Visual Studio to OBS (see tools/run-obs/run-obs.cpp).
  add_executable(run-obs WIN32 "${CMAKE_CURRENT_SOURCE_DIR}/tools/run-obs/run-obs.cpp")
  target_compile_definitions(run-obs PRIVATE "OBS_BIN_DIR=\"${_rundir}/bin/64bit\"" UNICODE _UNICODE)
  target_link_libraries(run-obs PRIVATE ole32 oleaut32)
  add_dependencies(run-obs ${target})

  # Debugging from the generated solution (build_x64/*.slnx)
  set_target_properties(
    ${target}
    PROPERTIES
      VS_DEBUGGER_COMMAND "${_rundir}/bin/64bit/obs64.exe"
      VS_DEBUGGER_WORKING_DIRECTORY "${_rundir}/bin/64bit"
      VS_DEBUGGER_COMMAND_ARGUMENTS "--portable"
  )
  set_property(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" PROPERTY VS_STARTUP_PROJECT ${target})
endfunction()
