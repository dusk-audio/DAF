#!/usr/bin/make -f
# Makefile for DGL #
# ---------------- #
# Created by falkTX
#

# The Demo, FileBrowserDialog, NanoImage and NanoSubWidgets targets link ../build/libdgl-*.a, which the
# top-level Makefile builds with USE_WEB_VIEW=true (it exports it for the example plugins). Match that
# default, or the build config sentinels in dgl/src/Application.cpp resolve to the "off" variant here and
# the "on" one in the library, and every one of those targets fails to link.
# The unit tests do not link the library and do not care either way; an explicit USE_WEB_VIEW still wins.
USE_WEB_VIEW ?= true

include ../Makefile.base.mk

# ---------------------------------------------------------------------------------------------------------------------

BUILD_C_FLAGS   += $(DGL_FLAGS) -I..
BUILD_CXX_FLAGS += $(DGL_FLAGS) -I.. -I../dgl/src/pugl-upstream/include -DDONT_SET_USING_DGL_NAMESPACE
LINK_FLAGS      += -lpthread

# TODO fix within pugl
BUILD_CXX_FLAGS += -Wno-extra -Wno-missing-field-initializers

ifeq ($(MACOS),true)
BUILD_CXX_FLAGS += -ObjC++ -DGL_SILENCE_DEPRECATION -Wno-deprecated-declarations
endif

# ---------------------------------------------------------------------------------------------------------------------

MANUAL_TESTS  =
UNIT_TESTS    = AudioUnitBufferList Color DuskWidgets FileDrop HostKeyFilter IdleCallbacks ImGuiKnobs Point StateParser Utils
ifneq ($(WASM),true)
UNIT_TESTS   += AudioDevice MidiDevice
# the system's file dialog, which on Linux is a stand-in for the desktop portal
UNIT_TESTS   += FileBrowser
endif
# the AU wrapper's MIDI input queue and output packet list, which need nothing from CoreAudio or CoreMIDI
UNIT_TESTS   += AUMidiInputQueue AUMidiPacketList

ifeq ($(MACOS),true)
UNIT_TESTS   += CocoaRetiredView FileDragCocoa FileDropCocoa
../build/tests/CocoaRetiredView.cpp.o: BUILD_CXX_FLAGS += -DDGL_OPENGL
../build/tests/CocoaRetiredView$(APP_EXT): LINK_FLAGS += $(OPENGL_LIBS)
ifeq ($(HAVE_STUB),true)
UNIT_TESTS   += CocoaApplication.stub
endif
endif

ifeq ($(WINDOWS),true)
UNIT_TESTS   += FileDragWin FileDropWin
../build/tests/FileBrowser$(APP_EXT): LINK_FLAGS += -lole32 -luuid -lshell32
../build/tests/FileDragWin$(APP_EXT): LINK_FLAGS += -lole32 -luuid -lshell32
../build/tests/FileDropWin$(APP_EXT): LINK_FLAGS += -lole32 -luuid -lshell32 -ldwmapi -lgdi32
endif

# ImGuiKnobs builds Dear ImGui itself, headless, and includes the knobs the way DearImGui.cpp does.
../build/tests/ImGuiKnobs.cpp.o: BUILD_CXX_FLAGS += -I../widgets/imgui
# DuskWidgets does the same for the Dusk widget kit, and drives it with pointer and key events.
../build/tests/DuskWidgets.cpp.o: BUILD_CXX_FLAGS += -I../widgets/imgui

# Build-time checks: the object compiling is the test, so it is never linked or run.
# StaticTarget is compiled as a plugin, so it needs a DafPluginInfo.h of its own.
BUILD_CHECKS  = StaticTarget
../build/tests/StaticTarget.cpp.o: BUILD_CXX_FLAGS += -Istatic-target

# format wrappers compiled into the test, which then acts as the host (see plugin-wrappers/)
WRAPPER_TESTS = CLAPWrapper LADSPAWrapper LV2Wrapper VST2Wrapper VST3Wrapper
# Plugin::reset() from the CLAP wrapper's host reset, on a plugin with DAF_PLUGIN_WANT_RESET (see plugin-reset/)
WRAPPER_TESTS += CLAPReset
../build/tests/CLAPReset.cpp.o: BUILD_CXX_FLAGS += -Iplugin-reset -I../daf
ifeq ($(LINUX),true)
../build/tests/CLAPReset$(APP_EXT): LINK_FLAGS += -ldl
endif
# Plugin::initRemoteControlPage() through the CLAP wrapper's remote controls extension, on a plugin with
# DAF_PLUGIN_WANT_REMOTE_CONTROLS (see plugin-remote-controls/)
WRAPPER_TESTS += CLAPRemoteControls
../build/tests/CLAPRemoteControls.cpp.o: BUILD_CXX_FLAGS += -Iplugin-remote-controls -I../daf
ifeq ($(LINUX),true)
../build/tests/CLAPRemoteControls$(APP_EXT): LINK_FLAGS += -ldl
endif
# a restored state that does not name every parameter, through the CLAP and VST3 wrappers (AU below), on a plugin with
# programs built with DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE and, as the *Legacy tests, from the same source
# without it (see plugin-programs/)
WRAPPER_TESTS += CLAPMissingParameters CLAPMissingParametersLegacy VST3MissingParameters VST3MissingParametersLegacy
../build/tests/CLAPMissingParameters.cpp.o: BUILD_CXX_FLAGS += -Iplugin-programs -I../daf
../build/tests/CLAPMissingParametersLegacy.cpp.o: CLAPMissingParameters.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $< (legacy restore)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -Iplugin-programs -I../daf -DDAF_PROGRAMS_TEST_LEGACY_RESTORE -c -o $@
../build/tests/VST3MissingParameters.cpp.o: BUILD_CXX_FLAGS += -Iplugin-programs -I../daf
../build/tests/VST3MissingParametersLegacy.cpp.o: VST3MissingParameters.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $< (legacy restore)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -Iplugin-programs -I../daf -DDAF_PROGRAMS_TEST_LEGACY_RESTORE -c -o $@
ifeq ($(LINUX),true)
../build/tests/CLAPMissingParameters$(APP_EXT): LINK_FLAGS += -ldl
../build/tests/CLAPMissingParametersLegacy$(APP_EXT): LINK_FLAGS += -ldl
../build/tests/VST3MissingParameters$(APP_EXT): LINK_FLAGS += -ldl
../build/tests/VST3MissingParametersLegacy$(APP_EXT): LINK_FLAGS += -ldl
endif
# changes that a host hands to process() and to the edit controller, on the same plugin
WRAPPER_TESTS += VST3ControllerChanges
../build/tests/VST3ControllerChanges.cpp.o: BUILD_CXX_FLAGS += -Iplugin-programs -I../daf
ifeq ($(LINUX),true)
../build/tests/VST3ControllerChanges$(APP_EXT): LINK_FLAGS += -ldl
endif
# what a host shows for a parameter's value and reads from its user, through the CLAP and VST3 wrappers (AU below), on a
# plugin with lists and numbers (see plugin-text/)
WRAPPER_TESTS += CLAPHostText VST3HostText
../build/tests/CLAPHostText.cpp.o ../build/tests/VST3HostText.cpp.o: BUILD_CXX_FLAGS += -Iplugin-text -I../daf
ifeq ($(LINUX),true)
../build/tests/CLAPHostText$(APP_EXT) ../build/tests/VST3HostText$(APP_EXT): LINK_FLAGS += -ldl
endif
# MIDI output into the LV2 host's buffer, up to its end (see au-midi/)
WRAPPER_TESTS += LV2MidiOutput
../build/tests/LV2MidiOutput.cpp.o: BUILD_CXX_FLAGS += -Iau-midi -I../daf
ifeq ($(LINUX),true)
../build/tests/LV2MidiOutput$(APP_EXT): LINK_FLAGS += -ldl
endif
ifeq ($(MACOS),true)
WRAPPER_TESTS += AUWrapper
../build/tests/AUWrapper$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# the AU wrapper's DAF_PLUGIN_SIDECHAIN_ON_EXTRA_IO, on a sidechain plugin of its own (see au-sidechain/)
WRAPPER_TESTS += AUSidechainLayout
../build/tests/AUSidechainLayout.cpp.o: BUILD_CXX_FLAGS += -Iau-sidechain -I../daf
../build/tests/AUSidechainLayout$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# the AU wrapper's latency notification, on a plugin whose latency follows a parameter (see au-latency/)
WRAPPER_TESTS += AULatency
../build/tests/AULatency.cpp.o: BUILD_CXX_FLAGS += -Iau-latency -I../daf
../build/tests/AULatency$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# the AU wrapper's latency watch against what host listeners do, on the same latency plugin (see au-latency/)
WRAPPER_TESTS += AULatencyWatch
../build/tests/AULatencyWatch.cpp.o: BUILD_CXX_FLAGS += -Iau-latency -I../daf
../build/tests/AULatencyWatch$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# the parameter info, value names and text of the AU wrapper, on the texts CLAPHostText and VST3HostText check
WRAPPER_TESTS += AUHostText
../build/tests/AUHostText.cpp.o: BUILD_CXX_FLAGS += -Iplugin-text -I../daf
../build/tests/AUHostText$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# what the AU wrapper tells its property listeners, and on which thread, on a plugin without latency (see
# au-notifications/)
WRAPPER_TESTS += AUNotifications
../build/tests/AUNotifications.cpp.o: BUILD_CXX_FLAGS += -Iau-notifications -I../daf
../build/tests/AUNotifications$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# MIDI against the AU wrapper's reconfigurations: a block that plays silence (see au-midi/), and a plugin without
# audio, which runs from the host's renders (see au-midi-only/)
WRAPPER_TESTS += AUMidiSilent AUMidiOnly
../build/tests/AUMidiSilent.cpp.o: BUILD_CXX_FLAGS += -Iau-midi -I../daf
../build/tests/AUMidiSilent$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
../build/tests/AUMidiOnly.cpp.o: BUILD_CXX_FLAGS += -Iau-midi-only -I../daf
../build/tests/AUMidiOnly$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# MIDI events at every offset into the render they are for, on the plugin without audio (see au-midi-only/), and the
# MIDI output packet list as hosts read it (MIDIPacketNext), on the effect (see au-midi/)
WRAPPER_TESTS += AUMidiOffsets AUMidiOutput
../build/tests/AUMidiOffsets.cpp.o: BUILD_CXX_FLAGS += -Iau-midi-only -I../daf
../build/tests/AUMidiOffsets$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
../build/tests/AUMidiOutput.cpp.o: BUILD_CXX_FLAGS += -Iau-midi -I../daf
../build/tests/AUMidiOutput$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# the output element of a plugin without audio: its sample rate, channel counts and renders (see au-midi-only/)
WRAPPER_TESTS += AUSilentOutput
../build/tests/AUSilentOutput.cpp.o: BUILD_CXX_FLAGS += -Iau-midi-only -I../daf
../build/tests/AUSilentOutput$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# sysex from a host buffer that is freed or reused once the call returns, built for the plugin without audio
# (AUSysEx, au-midi-only/) and from the same source for the effect (AUSysExEffect, au-midi/)
WRAPPER_TESTS += AUSysEx AUSysExEffect
../build/tests/AUSysEx.cpp.o: BUILD_CXX_FLAGS += -Iau-midi-only -I../daf
../build/tests/AUSysEx$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
../build/tests/AUSysExEffect.cpp.o: AUSysEx.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $< (effect)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -Iau-midi -I../daf -c -o $@
../build/tests/AUSysExEffect$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# the AU wrapper's reconfigurations against render, on the same sidechain layout (see au-sidechain/)
WRAPPER_TESTS += AUIoRender
../build/tests/AUIoRender.cpp.o: BUILD_CXX_FLAGS += -Iau-sidechain -I../daf
../build/tests/AUIoRender$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# the same Plugin::reset() from the AU wrapper's host reset, also against render on another thread (see plugin-reset/)
WRAPPER_TESTS += AUReset
../build/tests/AUReset.cpp.o: BUILD_CXX_FLAGS += -Iplugin-reset -I../daf
../build/tests/AUReset$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
# the AU wrapper's restore of a state that does not name every parameter, with and without
# DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE, as CLAPMissingParameters (see plugin-programs/)
WRAPPER_TESTS += AUMissingParameters AUMissingParametersLegacy
../build/tests/AUMissingParameters.cpp.o: BUILD_CXX_FLAGS += -Iplugin-programs -I../daf
../build/tests/AUMissingParameters$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
../build/tests/AUMissingParametersLegacy.cpp.o: AUMissingParameters.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $< (legacy restore)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -Iplugin-programs -I../daf -DDAF_PROGRAMS_TEST_LEGACY_RESTORE -c -o $@
../build/tests/AUMissingParametersLegacy$(APP_EXT): LINK_FLAGS += -framework AudioToolbox -framework CoreFoundation
endif
../build/tests/%Wrapper.cpp.o: BUILD_CXX_FLAGS += -Iplugin-wrappers -I../daf
ifeq ($(LINUX),true)
../build/tests/%Wrapper$(APP_EXT): LINK_FLAGS += -ldl
endif

# hosts that load a plugin bundle built apart, by its path, so `run` leaves them out: an AU's Cocoa view kept past its
# unit, on the bundle `make -C au-view au` builds (run as AUViewDispose ../bin/d_au_view_test.component). It links
# libAUViewDisposeWatch, which watches what the plugin binary calls (see AUViewDisposeWatch.hpp).
HOST_TESTS =
ifeq ($(MACOS),true)
HOST_TESTS += AUViewDispose
# rules of their own: target-specific LINK_FLAGS would reach the library too, which make builds as a prerequisite
../build/tests/AUViewDispose$(APP_EXT): ../build/tests/AUViewDispose.cpp.o ../build/tests/libAUViewDisposeWatch.dylib
	@echo "Linking AUViewDispose"
	$(SILENT)$(CXX) $< ../build/tests/libAUViewDisposeWatch.dylib $(LINK_FLAGS) \
		-framework AppKit -framework AudioToolbox -framework AudioUnit -framework CoreFoundation -o $@
../build/tests/libAUViewDisposeWatch.dylib: ../build/tests/AUViewDisposeWatch.cpp.o
	@echo "Linking AUViewDisposeWatch"
	$(SILENT)$(CXX) $< $(LINK_FLAGS) -dynamiclib -install_name @executable_path/libAUViewDisposeWatch.dylib \
		-framework AudioToolbox -framework CoreFoundation -o $@
endif

# the LV2 wrapper's TTL exporter, run on a plugin of its own (see lv2-preset-export/)
../build/tests/LV2PresetExport.cpp.o: BUILD_CXX_FLAGS += -Ilv2-preset-export -I../daf
ifeq ($(LINUX),true)
../build/tests/LV2PresetExport$(APP_EXT): LINK_FLAGS += -ldl
endif

ifeq ($(HAVE_CAIRO),true)
MANUAL_TESTS += Demo.cairo
endif

# a window that takes file drops and prints what it hears, for end-to-end runs (see dgl/src/drop-targets.md);
# Cairo, since a Wayland window shows only once something has drawn into it
ifeq ($(LINUX)$(HAVE_CAIRO),truetrue)
MANUAL_TESTS += FileDropDemo
endif

ifeq ($(HAVE_OPENGL),true)
MANUAL_TESTS += Demo.opengl
MANUAL_TESTS += FileBrowserDialog
MANUAL_TESTS += NanoImage
MANUAL_TESTS += NanoSubWidgets
ifeq ($(LINUX),true)
MANUAL_TESTS += WaylandActivation
endif
endif

ifneq ($(WASM),true)
UNIT_TESTS   += Application Thread
UNIT_TESTS   += $(WRAPPER_TESTS)
ifneq ($(WINDOWS),true)
UNIT_TESTS   += LV2PresetExport
endif
ifeq ($(HAVE_CAIRO),true)
UNIT_TESTS   += Window.cairo
endif
ifeq ($(HAVE_OPENGL),true)
UNIT_TESTS   += NanoSubWidgetsClip
UNIT_TESTS   += Window.opengl
ifeq ($(LINUX),true)
UNIT_TESTS   += StaticTarget.opengl
../build/tests/StaticTarget.cpp.opengl.o: BUILD_CXX_FLAGS += -Istatic-target -I../daf -I../dgl -DDAF_TEST_STATIC_TARGET_RUNTIME
endif
endif
ifeq ($(HAVE_STUB),true)
UNIT_TESTS   += KnobEventHandler.stub
UNIT_TESTS   += Widget.stub
UNIT_TESTS   += Window.stub
endif
ifeq ($(HAVE_VULKAN),true)
UNIT_TESTS   += Window.vulkan
endif
endif

ifeq ($(DGL_BACKEND_WAYLAND),true)
UNIT_TESTS   += Wayland
UNIT_TESTS   += WaylandDrop
endif

# open GL windows on whichever backend a DGL_BACKEND=both build picks in the environment they run in,
# RuntimeBackend through pugl and RuntimeBackendWindow through DGL's Window
ifeq ($(DGL_RUNTIME_BACKEND)$(HAVE_OPENGL),truetrue)
UNIT_TESTS   += RuntimeBackend
UNIT_TESTS   += RuntimeBackendWindow
../build/tests/RuntimeBackend.cpp.o: BUILD_CXX_FLAGS += $(OPENGL_FLAGS) -DDGL_OPENGL -DDGL_USE_OPENGL3
../build/tests/RuntimeBackend$(APP_EXT): LINK_FLAGS += $(OPENGL_LIBS)
../build/tests/RuntimeBackendWindow.cpp.o: BUILD_CXX_FLAGS += $(OPENGL_FLAGS) -DDGL_OPENGL
../build/tests/RuntimeBackendWindow$(APP_EXT): LINK_FLAGS += $(OPENGL_LIBS)
endif

# drives the X11 backend directly, so it needs one (macOS uses Cocoa even where X11 is installed)
ifeq ($(LINUX),true)
ifeq ($(HAVE_X11),true)
UNIT_TESTS   += X11Drop
UNIT_TESTS   += X11Focus
UNIT_TESTS   += X11Frames
ifeq ($(HAVE_OPENGL),true)
../build/tests/X11Frames.cpp.o: BUILD_CXX_FLAGS += $(OPENGL_FLAGS) -DDGL_OPENGL
../build/tests/X11Frames$(APP_EXT): LINK_FLAGS += $(OPENGL_LIBS)
endif
ifneq ($(DGL_BACKEND_WAYLAND),true)
ifeq ($(HAVE_OPENGL),true)
UNIT_TESTS   += WindowState.opengl
endif
endif
endif
endif

# leaves out tests the environment cannot run, e.g. SKIP_UNIT_TESTS="X11Drop X11Focus X11Frames" under a Wayland compositor
# with no X server (see headless-wayland.sh)
UNIT_TESTS    := $(filter-out $(SKIP_UNIT_TESTS),$(UNIT_TESTS))

MANUAL_TARGETS = $(MANUAL_TESTS:%=../build/tests/%$(APP_EXT))
UNIT_TARGET    = $(UNIT_TESTS:%=../build/tests/%$(APP_EXT))
HOST_TARGETS   = $(HOST_TESTS:%=../build/tests/%$(APP_EXT))
CHECK_TARGETS  = $(BUILD_CHECKS:%=../build/tests/%.cpp.o)

# A test called Name.variant (Window.opengl, KnobEventHandler.stub) is built from Name.cpp into
# ../build/tests/Name.cpp.variant.o. Its object has to be listed under that name, or the -include at the end misses
# its dependency file and a header change never rebuilds it.
ALL_OBJS  = $(foreach test,$(MANUAL_TESTS) $(UNIT_TESTS),../build/tests/$(basename $(test)).cpp$(suffix $(test)).o)
ALL_OBJS += $(HOST_TESTS:%=../build/tests/%.cpp.o) $(HOST_TESTS:%=../build/tests/%Watch.cpp.o)
ALL_OBJS += $(CHECK_TARGETS)
ALL_OBJS += ../build/tests/WaylandActivation.cpp.opengl.o
ALL_OBJS += ../build/tests/WaylandDecoration.cpp.opengl.o

# ---------------------------------------------------------------------------------------------------------------------

all: $(MANUAL_TARGETS) $(UNIT_TARGET) $(HOST_TARGETS) $(CHECK_TARGETS)

# ---------------------------------------------------------------------------------------------------------------------

Demo.opengl: ../build/tests/Demo.opengl$(APP_EXT)
FileBrowserDialog: ../build/tests/FileBrowserDialog$(APP_EXT)
NanoImage: ../build/tests/NanoImage$(APP_EXT)
NanoSubWidgets: ../build/tests/NanoSubWidgets$(APP_EXT)

# ---------------------------------------------------------------------------------------------------------------------

define RUN_TEST

	${1}
endef

# 	valgrind --leak-check=full $@

run: $(UNIT_TARGET) $(CHECK_TARGETS)
	$(foreach TEST,$(UNIT_TARGET),$(call RUN_TEST,$(TEST)))

# ---------------------------------------------------------------------------------------------------------------------

clean:
	rm -rf ../build/tests

# ---------------------------------------------------------------------------------------------------------------------
# building steps

../build/tests/%.c.o: %.c
	-@mkdir -p ../build/tests
	@echo "Compiling $<"
	$(SILENT)$(CC) $< $(BUILD_C_FLAGS) -c -o $@

../build/tests/%.cpp.o: %.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $<"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -c -o $@

../build/tests/%.cpp.cairo.o: %.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $< (Cairo)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) $(CAIRO_FLAGS) -DDGL_CAIRO -c -o $@

../build/tests/%.cpp.opengl.o: %.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $< (OpenGL)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) $(OPENGL_FLAGS) -DDGL_OPENGL -c -o $@

../build/tests/%.cpp.stub.o: %.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $< (Stub)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -c -o $@

../build/tests/%.cpp.vulkan.o: %.cpp
	-@mkdir -p ../build/tests
	@echo "Compiling $< (Vulkan)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) $(OPENGL_FLAGS) -DDGL_VULKAN -c -o $@

# ---------------------------------------------------------------------------------------------------------------------
# linking steps

../build/tests/%$(APP_EXT): ../build/tests/%.cpp.o
	@echo "Linking $*"
	$(SILENT)$(CXX) $< $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) -o $@

../build/tests/%.cairo$(APP_EXT): ../build/tests/%.cpp.cairo.o
	@echo "Linking $*"
	$(SILENT)$(CXX) $< $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(CAIRO_LIBS) -o $@

../build/tests/%.opengl$(APP_EXT): ../build/tests/%.cpp.opengl.o
	@echo "Linking $*"
	$(SILENT)$(CXX) $< $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

../build/tests/%.stub$(APP_EXT): ../build/tests/%.cpp.stub.o
	@echo "Linking $*"
	$(SILENT)$(CXX) $< $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) -o $@

../build/tests/%.vulkan$(APP_EXT): ../build/tests/%.cpp.vulkan.o
	@echo "Linking $*"
	$(SILENT)$(CXX) $< $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(VULKAN_LIBS) -o $@

# The standalone device tests build without DGL flags or libraries.
.PHONY: ../build/tests/AudioDevice$(APP_EXT) ../build/tests/MidiDevice$(APP_EXT)
../build/tests/AudioDevice$(APP_EXT):
	$(MAKE) -C ../audio test-bin
../build/tests/MidiDevice$(APP_EXT):
	$(MAKE) -C ../midi test-bin

# ---------------------------------------------------------------------------------------------------------------------
# linking steps (special, links against DGL static lib)

../build/tests/Demo.cairo$(APP_EXT): ../build/tests/Demo.cpp.cairo.o ../build/libdgl-cairo.a
	@echo "Linking Demo (Cairo)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(CAIRO_LIBS) -o $@

../build/tests/Demo.opengl$(APP_EXT): ../build/tests/Demo.cpp.opengl.o ../build/libdgl-opengl.a
	@echo "Linking Demo (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

../build/tests/Demo.vulkan$(APP_EXT): ../build/tests/Demo.cpp.vulkan.o ../build/libdgl-vulkan.a
	@echo "Linking Demo (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(VULKAN_LIBS) -o $@

../build/tests/FileBrowserDialog$(APP_EXT): ../build/tests/FileBrowserDialog.cpp.o ../build/libdgl-opengl.a
	@echo "Linking FileBrowserDialog (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

../build/tests/NanoImage$(APP_EXT): ../build/tests/NanoImage.cpp.o ../build/libdgl-opengl.a
	@echo "Linking NanoImage (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

../build/tests/NanoSubWidgets$(APP_EXT): ../build/tests/NanoSubWidgets.cpp.o ../build/libdgl-opengl.a
	@echo "Linking NanoSubWidgets (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

../build/tests/NanoSubWidgetsClip$(APP_EXT): ../build/tests/NanoSubWidgetsClip.cpp.o ../build/libdgl-opengl.a
	@echo "Linking NanoSubWidgetsClip (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

../build/tests/WindowState.opengl$(APP_EXT): ../build/tests/WindowState.cpp.opengl.o ../build/libdgl-opengl.a
	@echo "Linking WindowState (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

../build/tests/CocoaApplication.stub$(APP_EXT): ../build/tests/CocoaApplication.cpp.stub.o ../build/libdgl-stub.a
	@echo "Linking CocoaApplication (Stub)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) -o $@

../build/tests/KnobEventHandler.stub$(APP_EXT): ../build/tests/KnobEventHandler.cpp.stub.o ../build/libdgl-stub.a
	@echo "Linking KnobEventHandler (Stub)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) -o $@

../build/tests/Widget.stub$(APP_EXT): ../build/tests/Widget.cpp.stub.o ../build/libdgl-stub.a
	@echo "Linking Widget (Stub)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) -o $@

../build/tests/FileDropDemo$(APP_EXT): ../build/tests/FileDropDemo.cpp.cairo.o ../build/libdgl-cairo.a
	@echo "Linking FileDropDemo (Cairo)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(CAIRO_LIBS) -o $@

../build/tests/WaylandActivation$(APP_EXT): ../build/tests/WaylandActivation.cpp.opengl.o ../build/libdgl-opengl.a
	@echo "Linking WaylandActivation (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

# These two targets run only with the dedicated Weston fixture in wayland.yml.
../build/tests/WaylandDecoration$(APP_EXT): ../build/tests/WaylandDecoration.cpp.opengl.o ../build/libdgl-opengl.a
	@echo "Linking WaylandDecoration (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

../build/tests/weston-decoration-test.so: weston-decoration-test.c wayland-decoration-test.h
	-@mkdir -p ../build/tests
	@echo "Building the Weston 9 decoration test module"
	$(SILENT)$(CC) -std=gnu99 -Wall -Wextra -Werror -fPIC -shared -Wl,-z,defs $< \
		$(shell $(PKG_CONFIG) --cflags --libs libweston-9 wayland-server) -o $@

../build/tests/StaticTarget.opengl$(APP_EXT): ../build/tests/StaticTarget.cpp.opengl.o ../build/libdgl-opengl.a
	@echo "Linking StaticTarget (OpenGL)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(DGL_SYSTEM_LIBS) $(OPENGL_LIBS) -o $@

# ---------------------------------------------------------------------------------------------------------------------

.PHONY: Demo.opengl FileBrowserDialog NanoImage NanoSubWidgets

-include $(ALL_OBJS:%.o=%.d)

# ---------------------------------------------------------------------------------------------------------------------
