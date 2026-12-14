# obs-asio

An OBS Studio plugin that captures audio from ASIO devices, such as audio interfaces from
Focusrite, RME, Steinberg or MOTU. Each **ASIO Input Capture** source picks its own channels,
so one interface can feed several sources: for example four mono sources for a 4-input
interface, or two stereo pairs.

This is a fork of [Andersama/obs-asio](https://github.com/Andersama/obs-asio), updated for
current OBS and JUCE.

## Requirements

- Windows 10 or 11, x64
- OBS Studio **32.2.0 or newer**
- The ASIO driver for your audio interface

## Usage

1. In a scene, add **ASIO Input Capture**.
2. Pick the **Device**, then the **Format** (Mono, Stereo, ... 7.1). The format sets how many
   channels the source has.
3. For each OBS channel, pick the ASIO input that feeds it, or **Mute**.

Add more sources on the same device for more channels. The device's sample rate and buffer
size come from its driver; **Device Control Panel** opens the driver's settings. Keep the
sample rate the same as OBS's (Settings → Audio) to avoid resampling.

Many ASIO drivers allow only one program at a time, so a DAW may not be able to use the
interface while OBS has it open.

Background on the original plugin: [the upstream wiki](https://github.com/Andersama/obs-asio/wiki).

## Building

Builds use the current [OBS plugin template](https://github.com/obsproject/obs-plugintemplate)
layout. You need:

- Visual Studio 2026 with the "Desktop development with C++" workload
- Windows SDK 10.0.26100.0
- CMake 4.2 or newer
- Inno Setup 6.3 or newer, only for the installer

Configuring downloads JUCE (see below). In the plain `windows-x64` preset it also downloads
the OBS 32.2.0 sources, obs-deps and Qt into `.deps` and builds libobs, which takes a while
the first time:

```
cmake --preset windows-x64
cmake --build --preset windows-x64
```

The plugin is in `build_x64/rundir/RelWithDebInfo/`. To build the installer, build the
`installer` target in RelWithDebInfo or Release:

```
cmake --build --preset windows-x64 --target installer
```

It installs to `C:\ProgramData\obs-studio\plugins\obs-asio`, in both the OBS 32 layout
(`bin\64bit\`) and the OBS 33+ layout, and removes a 3.x install from OBS's program folder.

### Releases

`.github/workflows/release.yaml` builds the installer on GitHub Actions. Pushing a tag that
matches `buildspec.json`'s version (for example `4.0.0`, or `4.1.0-beta1` for a prerelease)
builds and tests the plugin, then creates a **draft** release with the installer attached;
publish it from the Releases page. Running the workflow by hand only builds the installer, as
a workflow artifact.

### Tests

The unit tests cover the audio path between the ASIO callback and OBS sources
(`src/ring.hpp`), including multi-threaded stress tests. They need neither OBS, JUCE nor an
audio interface. Configure with `-DENABLE_TESTS=ON`, build, then run:

```
ctest --test-dir build_x64 -C RelWithDebInfo --output-on-failure
```

Each test case is its own CTest test, so they also show up in Visual Studio's Test Explorer.
Because they have no dependencies, they also build with any C++17 compiler:

```
g++ -std=c++17 -O2 -Wall -Wextra -Isrc -Itests tests/*.cpp -o obs-asio-tests -lpthread
./obs-asio-tests
```

### Building against a local obs-studio

Set `OBS_STUDIO_DIR` to an obs-studio checkout that has been configured with the same
generator (for example in a git-ignored `CMakeUserPresets.json` preset that inherits
`windows-x64`). Then the plugin:

- builds against that checkout's libobs and obs-deps instead of `.deps`
- builds obs-studio first (turn off with `OBS_STUDIO_BUILD=OFF`)
- copies itself into obs-studio's `rundir`
- adds a `run-obs` target. In Visual Studio, pick it as the startup item: Ctrl+F5 runs OBS,
  F5 debugs it.

## JUCE and licensing

ASIO access comes from [JUCE](https://github.com/juce-framework/JUCE): only its
`juce_audio_devices` module and the modules that module needs. `cmake/juce.cmake` pins the
release (currently 9.0.7) by URL and SHA-256. To use a fork or another release, change
`OBS_ASIO_JUCE_URL` and `OBS_ASIO_JUCE_SHA256` there. To use a local JUCE checkout, configure
with `-DFETCHCONTENT_SOURCE_DIR_JUCE=<path>`.

- This plugin is licensed under the **GPL, version 3 or later** (`LICENSE`).
- JUCE's modules are used under the **AGPLv3**.
- JUCE bundles Steinberg's ASIO SDK headers, which are used under the **GPLv3**.

ASIO is a trademark and software of Steinberg Media Technologies GmbH.

## Authors

Andersama (original author) and pkv, with contributions from Talimere.
