# The "installer" target: a Windows setup program for the plugin.
# Build it in RelWithDebInfo or Release; it needs Inno Setup 6.3+ or 7 (looked up when it runs).
# Output: <build dir>/installer/<name>-<version>-windows-x64-installer.exe

include_guard(GLOBAL)

function(obs_asio_add_installer_target target)
  file(READ "${CMAKE_SOURCE_DIR}/buildspec.json" _buildspec)
  string(JSON PLUGIN_DISPLAY_NAME GET "${_buildspec}" displayName)
  set(PLUGIN_NAME "${target}")
  file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" PLUGIN_SOURCE_DIR)

  set(_iss "${CMAKE_BINARY_DIR}/installer/${target}.iss")
  configure_file("${CMAKE_SOURCE_DIR}/installer/windows/obs-asio.iss.in" "${_iss}" @ONLY)

  add_custom_target(
    installer
    COMMAND
      "${CMAKE_COMMAND}" "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DCONFIG=$<CONFIG>"
      "-DSTAGING_DIR=${CMAKE_BINARY_DIR}/installer/staging/$<CONFIG>" "-DISS_FILE=${_iss}"
      "-DOUTPUT_DIR=${CMAKE_BINARY_DIR}/installer" -P "${CMAKE_SOURCE_DIR}/installer/windows/package-installer.cmake"
    COMMENT "Building the Windows installer"
    SOURCES
      "${CMAKE_SOURCE_DIR}/installer/windows/obs-asio.iss.in"
      "${CMAKE_SOURCE_DIR}/installer/windows/package-installer.cmake"
    VERBATIM
  )
  add_dependencies(installer ${target})
endfunction()
