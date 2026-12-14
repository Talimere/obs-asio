# Builds the Windows installer. Run by the "installer"
# target as a script:
#   cmake -DBUILD_DIR=... -DCONFIG=... -DSTAGING_DIR=... -DISS_FILE=... -DOUTPUT_DIR=...
#         -P package-installer.cmake
# Stages the plugin with "cmake --install", then compiles ISS_FILE with Inno Setup.

cmake_minimum_required(VERSION 3.28)

foreach(
  _var
  IN
  ITEMS BUILD_DIR CONFIG STAGING_DIR ISS_FILE OUTPUT_DIR
)
  if(NOT DEFINED ${_var})
    message(FATAL_ERROR "package-installer.cmake: ${_var} not set")
  endif()
endforeach()

# A Debug plugin needs OBS's debug Qt and runtime, which an installed OBS doesn't have.
if(CONFIG STREQUAL "Debug")
  message(
    FATAL_ERROR
    "Build the installer in RelWithDebInfo or Release, not Debug: an installed OBS can't load a Debug plugin."
  )
endif()

# Looked up here (not at configure time) so installing Inno Setup needs no reconfigure.
# Newest major version first; each installs to its own "Inno Setup <n>" folder. The PATH
# is searched too.
set(_program_files_x86 "ProgramFiles(x86)")
set(_iscc_paths "")
foreach(_major IN ITEMS 7 6)
  list(
    APPEND _iscc_paths
    "$ENV{ProgramFiles}/Inno Setup ${_major}"
    "$ENV{${_program_files_x86}}/Inno Setup ${_major}"
    "$ENV{LOCALAPPDATA}/Programs/Inno Setup ${_major}"
  )
endforeach()
find_program(_iscc NAMES ISCC iscc PATHS ${_iscc_paths} NO_CACHE)
if(NOT _iscc)
  message(
    FATAL_ERROR
    "Inno Setup (ISCC.exe) wasn't found in an \"Inno Setup 7\" or \"Inno Setup 6\" folder under Program Files, "
    "Program Files (x86) or LOCALAPPDATA/Programs, nor on the PATH. Install Inno Setup 6.3 or newer "
    "(https://jrsoftware.org/isinfo.php), then build the installer target again."
  )
endif()
message(STATUS "Using Inno Setup: ${_iscc}")

file(REMOVE_RECURSE "${STAGING_DIR}")
execute_process(
  COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}" --prefix "${STAGING_DIR}"
  RESULT_VARIABLE _result
)
if(NOT _result EQUAL 0)
  message(FATAL_ERROR "cmake --install failed (${_result})")
endif()

cmake_path(GET ISS_FILE STEM _name)
if(NOT EXISTS "${STAGING_DIR}/${_name}/bin/64bit/${_name}.dll")
  message(FATAL_ERROR "The staged plugin is missing: ${STAGING_DIR}/${_name}/bin/64bit/${_name}.dll")
endif()

file(TO_NATIVE_PATH "${STAGING_DIR}" _staging_native)
file(TO_NATIVE_PATH "${OUTPUT_DIR}" _output_native)
file(MAKE_DIRECTORY "${OUTPUT_DIR}")
execute_process(
  COMMAND "${_iscc}" /Qp "/DStagingDir=${_staging_native}" "/O${_output_native}" "${ISS_FILE}"
  RESULT_VARIABLE _result
)
if(NOT _result EQUAL 0)
  message(FATAL_ERROR "Inno Setup failed (${_result})")
endif()
message(STATUS "Installer written to ${OUTPUT_DIR}")
