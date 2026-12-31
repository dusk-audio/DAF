#!/usr/bin/env bash
# The macOS checks: the steps of the macOS jobs that build.yml and cmake.yml used to have. They run on a
# Mac of our own rather than on GitHub's, which are often not available: run-macos-checks.sh sends a
# commit there, runs this and reports the result.
#
# Usage: .github/macos-checks.sh make|cmake
#
# Both suites write to build/, so each needs a source tree of its own. Needs the command line tools and
# cmake. The make suite builds the Cairo example as well where pkg-config finds cairo.
#
# Every step prints a line that starts with "@@" when it ends. The first one that fails ends the suite.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
JOBS=$(sysctl -n hw.logicalcpu)
export JOBS

werror=(CFLAGS=-Werror CXXFLAGS=-Werror)
asan_flags='-Werror -fsanitize=address -fno-omit-frame-pointer'
asan=(CFLAGS="$asan_flags" CXXFLAGS="$asan_flags" LDFLAGS=-fsanitize=address)

# step <name> [VARIABLE=value...], with the commands on standard input
step() {
    local name=$1 commands start=$SECONDS status=0
    shift
    commands=$(cat)
    echo "=== $name"
    env "$@" bash -e -c "$commands" </dev/null || status=$?
    if [ "$status" -ne 0 ]; then
        echo "@@ FAIL $name (exit status $status, $((SECONDS - start)) s)"
        exit "$status"
    fi
    echo "@@ pass $name ($((SECONDS - start)) s)"
}

suite_make() {
step 'Without any warnings' "${werror[@]}" <<'STEP'
make clean >/dev/null
make -j "$JOBS"
STEP

step 'Build widget gallery' <<'STEP'
make -C widgets/tests -j "$JOBS"
STEP

step 'Test the dummy audio device' <<'STEP'
make -C audio test-bin
./build/tests/AudioDevice
STEP

step 'Cocoa retired-view regression' "${werror[@]}" <<'STEP'
make -C tests ../build/tests/CocoaRetiredView USE_WEB_VIEW=false -j5
./build/tests/CocoaRetiredView
STEP

step 'Test display enumeration' <<'STEP'
cmake -S tests/displays -B build-displays -DCMAKE_BUILD_TYPE=Release
cmake --build build-displays -j "$JOBS"
ctest --test-dir build-displays -V --no-tests=error
STEP

step 'Cocoa application menu and staged quit' "${werror[@]}" <<'STEP'
make -C tests ../build/tests/CocoaApplication.stub -j5
./build/tests/CocoaApplication.stub
STEP

step 'Cocoa file drop target' "${werror[@]}" <<'STEP'
make -C tests ../build/tests/FileDrop ../build/tests/FileDropCocoa USE_WEB_VIEW=false -j5
./build/tests/FileDrop
./build/tests/FileDropCocoa
STEP

# The wrapper, a sidechain on a mono main bus, latency and parameter notifications, a new configuration while
# rendering, the host's reset, MIDI, a restore with a parameter missing, and the text hosts are given.
step 'AU wrapper and host text' "${werror[@]}" <<'STEP'
make -C tests ../build/tests/AUWrapper ../build/tests/AUSidechainLayout ../build/tests/AULatency ../build/tests/AULatencyWatch ../build/tests/AUNotifications ../build/tests/AUIoRender ../build/tests/AUMidiSilent ../build/tests/AUMidiOnly ../build/tests/AUReset ../build/tests/AUMidiOffsets ../build/tests/AUMidiOutput ../build/tests/AUSilentOutput ../build/tests/AUSysEx ../build/tests/AUSysExEffect ../build/tests/AUMidiInputQueue ../build/tests/AUMidiPacketList ../build/tests/AUMissingParameters ../build/tests/AUMissingParametersLegacy ../build/tests/AUHostText ../build/tests/CLAPHostText ../build/tests/VST3HostText ../build/tests/VST3ControllerChanges USE_WEB_VIEW=false -j5
./build/tests/AUWrapper
./build/tests/AUSidechainLayout
./build/tests/AULatency
./build/tests/AULatencyWatch
./build/tests/AUNotifications
./build/tests/AUIoRender
./build/tests/AUMidiSilent
./build/tests/AUMidiOnly
./build/tests/AUReset
./build/tests/AUMidiOffsets
./build/tests/AUMidiOutput
./build/tests/AUSilentOutput
./build/tests/AUSysEx
./build/tests/AUSysExEffect
./build/tests/AUMidiInputQueue
./build/tests/AUMidiPacketList
./build/tests/AUMissingParameters
./build/tests/AUMissingParametersLegacy
# the last three run on Linux too, but only here are locales without a decimal point sure to be installed
./build/tests/AUHostText
./build/tests/CLAPHostText
./build/tests/VST3HostText
./build/tests/VST3ControllerChanges
STEP

# The MIDI output list fills a fixed buffer to its last byte, and a sysex whose host buffer is freed once the call
# returns must never be read again: a packet placed past the list's end or a sysex read from the freed buffer
# passes the tests above and is a memory error here.
step 'AU MIDI under AddressSanitizer' "${asan[@]}" <<'STEP'
for test in AUMidiOutput AUMidiOffsets AUSysEx AUSysExEffect AUMidiInputQueue AUMidiPacketList; do
  rm -f build/tests/$test build/tests/$test.cpp.o
done
make -C tests ../build/tests/AUMidiOutput ../build/tests/AUMidiOffsets ../build/tests/AUSysEx ../build/tests/AUSysExEffect ../build/tests/AUMidiInputQueue ../build/tests/AUMidiPacketList USE_WEB_VIEW=false -j5
./build/tests/AUMidiOutput
./build/tests/AUMidiOffsets
./build/tests/AUSysEx
./build/tests/AUSysExEffect
./build/tests/AUMidiInputQueue
./build/tests/AUMidiPacketList
STEP

# A listener watch that reads a disposed unit, or tells a listener the host has removed, can pass the tests above
# and is a use after free here.
step 'AU latency watch and notifications under AddressSanitizer' "${asan[@]}" <<'STEP'
for test in AULatency AULatencyWatch AUNotifications; do rm -f build/tests/$test build/tests/$test.cpp.o; done
make -C tests ../build/tests/AULatency ../build/tests/AULatencyWatch ../build/tests/AUNotifications USE_WEB_VIEW=false -j5
./build/tests/AULatency
./build/tests/AULatencyWatch
./build/tests/AUNotifications
STEP

# A host keeping an AU's view past its unit, on a real bundle loaded by its path. USE_WEB_VIEW=true matches the DGL
# library the first step built, which the bundle links. Scenario 11 runs again with guard malloc: letting go of the
# lock in a freed link is only seen there.
step 'AU view outliving its unit' "${werror[@]}" <<'STEP'
make -C tests/au-view au USE_WEB_VIEW=true -j5
make -C tests ../build/tests/AUViewDispose USE_WEB_VIEW=false -j5
status=0
./build/tests/AUViewDispose bin/d_au_view_test.component > build/tests/AUViewDispose.log 2>&1 || status=$?
[ "$status" -ne 0 ] || DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib ./build/tests/AUViewDispose \
  bin/d_au_view_test.component 11 >> build/tests/AUViewDispose.log 2>&1 || status=$?
cat build/tests/AUViewDispose.log
exit "$status"
STEP

# The test UI's own checks still fire first here, before ASan can see their read: this run adds a use after free
# anywhere else, in the wrappers or DGL, which those checks cannot see. DGL goes too, so that it is rebuilt
# instrumented: make rebuilds it only when a source is newer than the library.
step 'AU view outliving its unit under AddressSanitizer' "${asan[@]}" <<'STEP'
rm -rf bin/d_au_view_test.component build/d_au_view_test build/tests/AUViewDispose build/tests/AUViewDispose.cpp.o \
  build/tests/libAUViewDisposeWatch.dylib build/tests/AUViewDisposeWatch.cpp.o build/libdgl-opengl.a build/dgl
make -C tests/au-view au USE_WEB_VIEW=true -j5
make -C tests ../build/tests/AUViewDispose USE_WEB_VIEW=false -j5
status=0
./build/tests/AUViewDispose bin/d_au_view_test.component > build/tests/AUViewDispose.log 2>&1 || status=$?
cat build/tests/AUViewDispose.log
exit "$status"
STEP

# gnu++98 dropped: this fork's C++ floor is C++11 (std::atomic in the CLAP wrapper)
step 'As C++11 mode' CFLAGS=-Werror CXXFLAGS='-Werror -std=gnu++11' <<'STEP'
make clean >/dev/null
make -j "$JOBS"
STEP

step 'As C++20 mode' CFLAGS=-Werror CXXFLAGS='-Werror -std=gnu++20' <<'STEP'
make clean >/dev/null
make -j "$JOBS"
STEP

step 'Custom namespace' CFLAGS=-Werror CXXFLAGS='-Werror -DDAF_NAMESPACE=WubbWubb -DDGL_NAMESPACE=DabDab' <<'STEP'
make clean >/dev/null
make -j "$JOBS"
STEP

step 'With UI_TYPE=opengl3' "${werror[@]}" <<'STEP'
make clean >/dev/null
env UI_TYPE=opengl3 make -j "$JOBS" -C examples/Parameters jack
STEP
}

suite_cmake() {
# Universal: the arm64 slice we ship, and the x86_64 one for free. Built for DAF's own default deployment target
# (11.0, see Makefile.base.mk), as the plugins ship. No pkg-config, because the cairo it finds in Homebrew has one
# architecture only and does not link.
step 'Configure CMake' PKG_CONFIG=/usr/bin/false <<'STEP'
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release '-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64'
STEP

step 'Build all' <<'STEP'
cmake --build build -j "$JOBS"
STEP

step 'Verify the example application' <<'STEP'
plutil -lint build/bin/daf-example.app/Contents/Info.plist
codesign --verify --deep --strict --verbose=2 build/bin/daf-example.app
STEP

step 'Test the bundle and signature of an application' <<'STEP'
cmake -S tests/application -B build-application -DCMAKE_BUILD_TYPE=Release '-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64'
cmake --build build-application -j "$JOBS"
ctest --test-dir build-application --output-on-failure --no-tests=error
STEP

step 'Test standalone audio devices' <<'STEP'
cmake -S tests/audio-devices -B build-audio-tests -DCMAKE_BUILD_TYPE=Release
cmake --build build-audio-tests -j "$JOBS"
ctest --test-dir build-audio-tests --output-on-failure
STEP

step 'Test standalone MIDI devices' <<'STEP'
cmake -S tests/midi-devices -B build-midi-tests -DCMAKE_BUILD_TYPE=Release
cmake --build build-midi-tests -j "$JOBS"
ctest --test-dir build-midi-tests --output-on-failure --no-tests=error
STEP

step 'Test top-level window state' <<'STEP'
cmake -S tests/window-state -B build-window-state -DCMAKE_BUILD_TYPE=Release
cmake --build build-window-state -j "$JOBS"
ctest --test-dir build-window-state -V
STEP

step 'Test the native file dialog' <<'STEP'
cmake -S tests/file-browser -B build-file-browser -DCMAKE_BUILD_TYPE=Release
cmake --build build-file-browser -j "$JOBS"
ctest --test-dir build-file-browser --output-on-failure --no-tests=error
STEP

step 'Embed CLAP and VST3 editors' <<'STEP'
cmake -S tests/plugin-editor-host -B build-editor-host -DCMAKE_BUILD_TYPE=Release \
  -DDAF_EDITOR_TEST_PLUGIN_DIR="$PWD/build/bin"
cmake --build build-editor-host -j "$JOBS"
ctest --test-dir build-editor-host --output-on-failure --no-tests=error
STEP

# The source tree is an export without .git, where the script would look up the name.
step 'Package bundles' MACOS_PKG_NAME=DAF <<'STEP'
./utils/package-osx-bundles.sh
STEP
}

case "${1:-}" in
make | cmake) "suite_$1" ;;
*)
    echo "Usage: $0 make|cmake" >&2
    exit 2
    ;;
esac
