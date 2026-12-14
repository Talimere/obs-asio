# obs-asio: JUCE (juce_audio_devices with ASIO only) as a static library, obs-asio-juce
#
# JUCE comes from the official repository at a fixed release, checked by SHA-256. To build
# against a fork or another release, change OBS_ASIO_JUCE_URL and OBS_ASIO_JUCE_SHA256
# below (for a fork, use its archive URL for a tag or commit:
# https://github.com/<owner>/JUCE/archive/<tag or commit>.tar.gz). To build against a local
# JUCE checkout without downloading, configure with -DFETCHCONTENT_SOURCE_DIR_JUCE=<path>.
#
# Only JUCE's modules are configured (JUCE_MODULES_ONLY), so JUCE's helper tool (juceaide) is
# not built. juce_audio_devices brings in juce_audio_basics, juce_events and juce_core.
#
# JUCE's sources are compiled in obs-asio-juce rather than in the plugin target, so warnings in
# them don't fail the plugin build (which treats warnings as errors). The plugin gets JUCE's
# include path and configuration through obs-asio-juce's PUBLIC usage requirements; both must
# see the same JUCE_* configuration, so set it only here.
#
# Licensing: JUCE's modules are used under the AGPLv3, and the ASIO headers JUCE bundles
# (modules/juce_audio_devices/native/asio) under the GPLv3. Both are compatible with this
# plugin's GPLv3.

include_guard(GLOBAL)

include(FetchContent)

set(OBS_ASIO_JUCE_VERSION 9.0.7)
set(OBS_ASIO_JUCE_URL "https://github.com/juce-framework/JUCE/archive/refs/tags/${OBS_ASIO_JUCE_VERSION}.tar.gz")
set(OBS_ASIO_JUCE_SHA256 3c05d36036cd218d4102183e202175a73560b97b083ae3b31a39e02ea012d4d9)

set(JUCE_MODULES_ONLY ON)

FetchContent_Declare(
  JUCE
  URL "${OBS_ASIO_JUCE_URL}"
  URL_HASH SHA256=${OBS_ASIO_JUCE_SHA256}
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  EXCLUDE_FROM_ALL
  SYSTEM
)
FetchContent_MakeAvailable(JUCE)

add_library(obs-asio-juce STATIC)

# Compiles the module sources (juce_audio_devices and its dependencies) into this library.
# The plugin links obs-asio-juce, so it only gets JUCE's link dependencies from this.
target_link_libraries(obs-asio-juce PRIVATE juce::juce_audio_devices)

target_include_directories(obs-asio-juce SYSTEM PUBLIC "${JUCE_MODULES_DIR}")

target_compile_definitions(
  obs-asio-juce
  PUBLIC
    JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
    JUCE_MODULE_AVAILABLE_juce_core=1
    JUCE_MODULE_AVAILABLE_juce_events=1
    JUCE_MODULE_AVAILABLE_juce_audio_basics=1
    JUCE_MODULE_AVAILABLE_juce_audio_devices=1
    # ASIO is the only device type the plugin uses; OBS captures WASAPI devices itself.
    JUCE_ASIO=1
    JUCE_WASAPI=0
    JUCE_DIRECTSOUND=0
    JUCE_USE_WINRT_MIDI=0
    JUCE_USE_WINDOWS_MIDI_SERVICES=0
)

target_compile_options(obs-asio-juce PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)

set_target_properties(
  obs-asio-juce
  PROPERTIES COMPILE_WARNING_AS_ERROR OFF POSITION_INDEPENDENT_CODE ON FOLDER "Dependencies"
)
