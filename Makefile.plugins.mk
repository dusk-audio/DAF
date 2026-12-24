#!/usr/bin/make -f
# Makefile for DAF #
# ---------------- #
# Created by falkTX
#

# NOTE: NAME, FILES_DSP and FILES_UI must have been defined before including this file!

# extra useful variables to define before including this file:
# - DAF_BUILD_DIR: where to place temporary build files
# - DAF_TARGET_DIR: where to place final binary files
# - UI_TYPE: one of cairo, external, gles2, gles3, opengl, opengl3 or webview.
#            default is opengl everywhere except macOS, which defaults to opengl3 (see below for why).
#            ("generic" is also allowed if only using basic DAF classes like image widgets)
#            gles2/gles3 are not available on macOS at all.

# override the "all" target after including this file to define which plugin formats to build, like so:
# all: au clap jack lv2_sep vst2 vst3

# NOTE the "lv2" target refers to a monolithic build (dsp and ui combined),
#      while "lv2_sep" target has dsp and ui in separate binaries.
#      use of this target must match the definition of `DAF_PLUGIN_WANT_DIRECT_ACCESS`

# ---------------------------------------------------------------------------------------------------------------------
# Try to figure out where DAF is located

ifeq ($(DAF_PATH),)

# find path to this makefile
DAF_PLUGINS_MAKEFILE = $(lastword $(filter %Makefile.plugins.mk,$(MAKEFILE_LIST)))

# error out if wrongly named or referencing it without any path
ifeq (,$(findstring /Makefile.plugins.mk,$(DAF_PLUGINS_MAKEFILE)))
$(error wrong inclusion of Makefile.plugins.mk, must be either absolute or relative path)
endif

# find path to DAF
DAF_PATH = $(patsubst %/Makefile.plugins.mk,%,$(DAF_PLUGINS_MAKEFILE))

# best guess for where to place binary files
ifeq ($(DAF_PATH),..)
BASE_PATH = $(DAF_PATH)
else ifeq ($(DAF_PATH),../..)
BASE_PATH = $(DAF_PATH)
else ifeq ($(DAF_PATH),../../..)
BASE_PATH = $(DAF_PATH)
else
BASE_PATH = $(patsubst %/,%,$(dir $(DAF_PATH)))
endif

endif

# ---------------------------------------------------------------------------------------------------------------------
# Pick the default UI_TYPE
#
# macOS defaults to opengl3, every other platform keeps opengl.
#
# WHY: UI_TYPE=opengl builds dgl/src/OpenGL2.cpp, which draws with glBegin/glEnd immediate mode, and makes
# dgl/src/pugl.cpp ask for a *compatibility* profile at version 2. On macOS dgl/src/pugl-upstream/src/mac_gl.m
# turns that request into NSOpenGLProfileVersionLegacy, i.e. the frozen OpenGL 2.1 context. Immediate mode
# exists in no replacement Apple has ever shipped or is likely to: ANGLE, Metal and every other GL-exit path
# speaks core profile (or an ES/Metal translation of it) only. Keeping opengl as the macOS default means every
# plugin built here would have to be rewritten the day that context stops being handed out. opengl3 builds
# dgl/src/OpenGL3.cpp (shaders + VBOs, NANOVG_GL3) and asks for core profile 3.x, which mac_gl.m maps to
# NSOpenGLProfileVersion3_2Core -- the only renderer with a future on macOS, so it is what plugins get by
# default there.
#
# An explicit UI_TYPE from a plugin Makefile or the environment still wins: this only fills in a blank.
#
# Platform detection is duplicated from Makefile.base.mk (same $(CC) -dumpmachine probe, same "already set by
# the caller" guards) rather than reused, because base.mk is included further down but *consumes* the
# USE_GLES2 / USE_GLES3 / USE_OPENGL3 variables that the UI_TYPE check right below sets. base.mk also guards
# itself against multiple inclusion, so it cannot be included early and then again after the check. The
# default therefore has to be resolved before the include.
ifeq ($(UI_TYPE),)
ifeq ($(MACOS),true)
UI_TYPE = opengl3
else ifeq (,$(filter true,$(BSD) $(HAIKU) $(HURD) $(LINUX) $(WASM) $(WINDOWS)))
ifneq (,$(findstring apple,$(shell $(CC) -dumpmachine)))
UI_TYPE = opengl3
endif
endif
endif

# ---------------------------------------------------------------------------------------------------------------------
# Check for proper UI_TYPE parameter

ifeq ($(UI_TYPE),)
else ifeq ($(UI_TYPE),cairo)
else ifeq ($(UI_TYPE),external)
else ifeq ($(UI_TYPE),generic)
else ifeq ($(UI_TYPE),gles2)
USE_GLES2 = true
else ifeq ($(UI_TYPE),gles3)
USE_GLES3 = true
else ifeq ($(UI_TYPE),opengl)
else ifeq ($(UI_TYPE),opengl3)
USE_OPENGL3 = true
else ifeq ($(UI_TYPE),vulkan)
else ifeq ($(UI_TYPE),webview)
USE_CLAP_BUNDLE = true
USE_VST2_BUNDLE = true
USE_WEB_VIEW = true
else
$(error unknown UI_TYPE $(UI_TYPE))
endif

# ---------------------------------------------------------------------------------------------------------------------
# Include DAF base setup

include $(DAF_PATH)/Makefile.base.mk

# ---------------------------------------------------------------------------------------------------------------------
# Basic setup

ifeq ($(MODGUI_BUILD),true)
BUILD_DIR_SUFFIX = -modgui
endif

ifneq ($(DAF_BUILD_DIR),)
BUILD_DIR = $(DAF_BUILD_DIR)$(BUILD_DIR_SUFFIX)
else
BUILD_DIR = $(BASE_PATH)/build$(BUILD_DIR_SUFFIX)/$(NAME)
endif

ifneq ($(DAF_TARGET_DIR),)
TARGET_DIR = $(DAF_TARGET_DIR)
else
TARGET_DIR = $(BASE_PATH)/bin
endif

DGL_BUILD_DIR = $(DAF_PATH)/build$(BUILD_DIR_SUFFIX)

BUILD_C_FLAGS   += -I.
BUILD_CXX_FLAGS += -I. -I$(DAF_PATH)/daf -I$(DAF_PATH)/dgl -I$(DAF_PATH)/dgl/src/pugl-upstream/include
BUILD_CXX_FLAGS += -I$(DAF_PATH)/widgets/imgui -I$(DAF_PATH)/widgets/dusk

ifeq ($(HAVE_ALSA),true)
BASE_FLAGS += -DHAVE_ALSA
endif

ifeq ($(HAVE_JACK),true)
BASE_FLAGS += -DHAVE_JACK
endif

ifeq ($(HAVE_LIBLO),true)
BASE_FLAGS += -DHAVE_LIBLO
endif

ifeq ($(HAVE_PULSEAUDIO),true)
BASE_FLAGS += -DHAVE_PULSEAUDIO
endif

ifeq ($(HAVE_RTAUDIO),true)
BASE_FLAGS += -DHAVE_RTAUDIO
endif

ifeq ($(HAVE_SDL2),true)
BASE_FLAGS += -DHAVE_SDL2
endif

ifneq ($(MODGUI_CLASS_NAME),)
BASE_FLAGS += -DDAF_PLUGIN_MODGUI_CLASS_NAME='"$(MODGUI_CLASS_NAME)"'
endif

# always needed
ifneq ($(HAIKU_OR_MACOS_OR_WASM_OR_WINDOWS),true)
ifneq ($(STATIC_BUILD),true)
LINK_FLAGS += -ldl
endif
endif

# ---------------------------------------------------------------------------------------------------------------------
# JACK/Standalone setup

ifeq ($(WASM),true)

JACK_FLAGS += -sUSE_SDL=2
JACK_LIBS  += -sUSE_SDL=2
JACK_LIBS  += -sMAIN_MODULE -ldl

ifeq ($(USE_FILE_BROWSER),true)
JACK_LIBS  += -sEXPORTED_RUNTIME_METHODS=FS,cwrap
endif

else ifneq ($(SKIP_RTAUDIO_FALLBACK),true)

JACK_FLAGS += -DHAVE_GETTIMEOFDAY

ifeq ($(MACOS),true)
JACK_LIBS  += -framework CoreAudio -framework CoreFoundation -framework CoreMIDI
else ifeq ($(WINDOWS),true)
JACK_LIBS  += -lole32 -lwinmm
# DirectSound
# JACK_LIBS  += -ldsound
# WASAPI
JACK_LIBS  += -lksuser -lmfplat -lmfuuid -lwmcodecdspuuid
else
ifeq ($(HAVE_PULSEAUDIO),true)
JACK_FLAGS += $(PULSEAUDIO_FLAGS)
JACK_LIBS  += $(PULSEAUDIO_LIBS)
endif
ifeq ($(HAVE_ALSA),true)
JACK_FLAGS += $(ALSA_FLAGS)
JACK_LIBS  += $(ALSA_LIBS)
endif
endif

ifeq ($(HAVE_RTAUDIO),true)
ifneq ($(HAIKU),true)
JACK_LIBS  += -lpthread
endif
endif

ifeq ($(HAVE_SDL2),true)
JACK_FLAGS += $(SDL2_FLAGS)
JACK_LIBS  += $(SDL2_LIBS)
endif

endif

# ---------------------------------------------------------------------------------------------------------------------
# Set files to build

OBJS_DSP = $(FILES_DSP:%=$(BUILD_DIR)/%.o)
OBJS_UI  = $(FILES_UI:%=$(BUILD_DIR)/%.o)

ifeq ($(MACOS),true)
OBJS_UI += $(BUILD_DIR)/DafUI_macOS_$(NAME).mm.o
else ifeq ($(WINDOWS)$(USE_WEB_VIEW),truetrue)
OBJS_UI += $(BUILD_DIR)/DafUI_win32.cpp.o
endif

# ---------------------------------------------------------------------------------------------------------------------
# Handle UI stuff, disable UI support automatically

ifeq ($(FILES_UI),)
HAVE_DGL = false
UI_TYPE = none
endif

ifeq ($(UI_TYPE),)
ifeq ($(WASM),true)
UI_TYPE = gles2
else
# NOTE macOS never reaches here with an empty UI_TYPE: its opengl3 default is resolved near the top of this
#      file, before Makefile.base.mk is included, because base.mk reads USE_OPENGL3 and this block runs
#      after it. Changing the macOS default here instead would silently drop -DDGL_USE_OPENGL3.
UI_TYPE = opengl
endif
endif

# There is no OpenGL ES on macOS. Apple never shipped a desktop GLES implementation, and dgl/OpenGL-include.hpp
# has no GLES include path for DAF_OS_MAC -- it used to silently #undef DGL_USE_GLES* and build desktop GL3
# instead, so a "gles2" build on macOS quietly produced a non-GLES binary. That header now errors out, and this
# check exists only to fail with a sentence a human can act on instead of a preprocessor error deep in DGL.
ifeq ($(MACOS),true)
ifneq (,$(filter $(UI_TYPE),gles2 gles3))
$(error UI_TYPE=$(UI_TYPE) is not supported on macOS, use UI_TYPE=opengl3 instead)
endif
endif

ifeq ($(UI_TYPE),generic)
ifeq ($(HAVE_OPENGL),true)
UI_TYPE = opengl
else ifeq ($(HAVE_CAIRO),true)
UI_TYPE = cairo
else
HAVE_DGL = false
UI_TYPE = none
endif
endif

ifeq ($(UI_TYPE),cairo)
ifeq ($(HAVE_CAIRO),true)
DGL_FLAGS += -DDGL_CAIRO -DHAVE_DGL
DGL_FLAGS += $(CAIRO_FLAGS)
DGL_LIBS  += $(CAIRO_LIBS)
DGL_LIB    = $(DGL_BUILD_DIR)/libdgl-cairo.a
HAVE_DGL   = true
else
HAVE_DGL   = false
endif
endif

ifeq ($(UI_TYPE),gles2)
ifeq ($(HAVE_OPENGL),true)
DGL_FLAGS += -DDGL_OPENGL -DHAVE_DGL -DDGL_USE_OPENGL3 -DDGL_USE_GLES -DDGL_USE_GLES2
DGL_FLAGS += $(OPENGL_FLAGS)
DGL_LIBS  += $(OPENGL_LIBS)
DGL_LIB    = $(DGL_BUILD_DIR)/libdgl-gles2.a
HAVE_DGL   = true
else
HAVE_DGL   = false
endif
endif

ifeq ($(UI_TYPE),gles3)
ifeq ($(HAVE_OPENGL),true)
DGL_FLAGS += -DDGL_OPENGL -DHAVE_DGL -DDGL_USE_OPENGL3 -DDGL_USE_GLES -DDGL_USE_GLES3
DGL_FLAGS += $(OPENGL_FLAGS)
DGL_LIBS  += $(OPENGL_LIBS)
DGL_LIB    = $(DGL_BUILD_DIR)/libdgl-gles3.a
HAVE_DGL   = true
else
HAVE_DGL   = false
endif
endif

ifeq ($(UI_TYPE),opengl)
ifeq ($(HAVE_OPENGL),true)
DGL_FLAGS += -DDGL_OPENGL -DHAVE_DGL
DGL_FLAGS += $(OPENGL_FLAGS)
DGL_LIBS  += $(OPENGL_LIBS)
DGL_LIB    = $(DGL_BUILD_DIR)/libdgl-opengl.a
HAVE_DGL   = true
else
HAVE_DGL   = false
endif
endif

ifeq ($(UI_TYPE),opengl3)
ifeq ($(HAVE_OPENGL),true)
DGL_FLAGS += -DDGL_OPENGL -DHAVE_DGL -DDGL_USE_OPENGL3
DGL_FLAGS += $(OPENGL_FLAGS)
DGL_LIBS  += $(OPENGL_LIBS)
DGL_LIB    = $(DGL_BUILD_DIR)/libdgl-opengl3.a
HAVE_DGL   = true
else
HAVE_DGL   = false
endif
endif

ifeq ($(UI_TYPE),vulkan)
ifeq ($(HAVE_VULKAN),true)
DGL_FLAGS += -DDGL_VULKAN -DHAVE_DGL
DGL_FLAGS += $(VULKAN_FLAGS)
DGL_LIBS  += $(VULKAN_LIBS)
DGL_LIB    = $(DGL_BUILD_DIR)/libdgl-vulkan.a
HAVE_DGL   = true
else
HAVE_DGL   = false
endif
endif

ifeq ($(UI_TYPE),external)
DGL_FLAGS += -DDGL_EXTERNAL -DHAVE_DGL
ifeq ($(HAVE_STUB),true)
DGL_FLAGS += $(STUB_FLAGS)
DGL_LIBS  += $(STUB_LIBS)
DGL_LIB    = $(DGL_BUILD_DIR)/libdgl-stub.a
HAVE_DGL   = true
else
HAVE_DGL   = false
endif
endif

ifeq ($(UI_TYPE),webview)
DGL_FLAGS += -DDGL_EXTERNAL -DHAVE_DGL
ifeq ($(HAVE_STUB),true)
DGL_FLAGS += $(STUB_FLAGS)
DGL_LIBS  += $(STUB_LIBS)
DGL_LIB    = $(DGL_BUILD_DIR)/libdgl-stub.a
HAVE_DGL   = true
else
HAVE_DGL   = false
endif
endif

ifeq ($(HAVE_DGL)$(LINUX)$(USE_WEB_VIEW),truetruetrue)
DGL_LIB_SHARED = $(shell $(CC) -print-file-name=Scrt1.o)
endif

DGL_LIBS += $(DGL_SYSTEM_LIBS) -lm

# TODO split dsp and ui object build flags
BASE_FLAGS += $(DGL_FLAGS)

# ---------------------------------------------------------------------------------------------------------------------
# Set CLAP filename, either single binary or inside a bundle

ifeq ($(MACOS),true)
CLAP_FILENAME = $(NAME).clap/$(CLAP_BINARY_DIR)/$(NAME)
else ifeq ($(USE_CLAP_BUNDLE),true)
CLAP_FILENAME = $(NAME).clap/$(NAME).clap
else
CLAP_FILENAME = $(NAME).clap
endif

# ---------------------------------------------------------------------------------------------------------------------
# Set VST2 filename, either single binary or inside a bundle

ifeq ($(MACOS),true)
VST2_FILENAME = $(NAME).vst/$(VST2_BINARY_DIR)/$(NAME)
else ifeq ($(USE_VST2_BUNDLE),true)
VST2_FILENAME = $(NAME).vst/$(NAME)$(LIB_EXT)
else
VST2_FILENAME = $(NAME)-vst$(LIB_EXT)
endif

# ---------------------------------------------------------------------------------------------------------------------
# Set VST3 filename, see https://vst3sdk-doc.diatonic.jp/doc/vstinterfaces/vst3loc.html

ifeq ($(LINUX),true)
VST3_FILENAME = $(NAME).vst3/$(VST3_BINARY_DIR)/$(NAME)$(LIB_EXT)
else ifeq ($(MACOS),true)
VST3_FILENAME = $(NAME).vst3/$(VST3_BINARY_DIR)/$(NAME)
else ifneq ($(VST3_BINARY_DIR),)
VST3_FILENAME = $(NAME).vst3/$(VST3_BINARY_DIR)/$(NAME).vst3
endif

# ---------------------------------------------------------------------------------------------------------------------
# Set plugin binary file targets

ifeq ($(MACOS)$(HAVE_DGL),truetrue)
MACOS_APP_BUNDLE = true
endif

ifeq ($(WINDOWS)$(HAVE_DGL),truetrue)
JACK_LIBS += -Wl,-subsystem,windows
endif

ifeq ($(WASM),true)
MAPI_EXT    = -mapi.js
MAPI_SHARED = \
	-sEXPORT_NAME="$(MAPI_MODULE_NAME)" \
	-sEXPORTED_RUNTIME_METHODS=['addFunction','lengthBytesUTF8','stringToUTF8','UTF8ToString'] \
	-sMAIN_MODULE=2 \
	-sMODULARIZE=1
else
MAPI_EXT    = $(LIB_EXT)
MAPI_SHARED = $(SHARED)
endif

ifeq ($(MACOS_APP_BUNDLE),true)
jack       = $(TARGET_DIR)/$(NAME).app/Contents/MacOS/$(NAME)
jackfiles  = $(TARGET_DIR)/$(NAME).app/Contents/Info.plist
else
jack       = $(TARGET_DIR)/$(NAME)$(APP_EXT)
endif

clap       = $(TARGET_DIR)/$(CLAP_FILENAME)
dssi_dsp   = $(TARGET_DIR)/$(NAME)-dssi$(LIB_EXT)
dssi_ui    = $(TARGET_DIR)/$(NAME)-dssi/$(NAME)_ui$(APP_EXT)
ladspa_dsp = $(TARGET_DIR)/$(NAME)-ladspa$(LIB_EXT)
lv2        = $(TARGET_DIR)/$(NAME).lv2/$(NAME)$(LIB_EXT)
lv2_dsp    = $(TARGET_DIR)/$(NAME).lv2/$(NAME)_dsp$(LIB_EXT)
lv2_ui     = $(TARGET_DIR)/$(NAME).lv2/$(NAME)_ui$(LIB_EXT)
mapi       = $(TARGET_DIR)/$(NAME)$(MAPI_EXT)
static     = $(TARGET_DIR)/$(NAME).a
vst2       = $(TARGET_DIR)/$(VST2_FILENAME)
ifneq ($(VST3_FILENAME),)
vst3       = $(TARGET_DIR)/$(VST3_FILENAME)
endif

ifeq ($(MACOS),true)
BUNDLE_RESOURCES = Info.plist PkgInfo Resources/empty.lproj
au         = $(TARGET_DIR)/$(NAME).component/Contents/MacOS/$(NAME)
aufiles   += $(BUNDLE_RESOURCES:%=$(TARGET_DIR)/$(NAME).component/Contents/%)
vst2files += $(BUNDLE_RESOURCES:%=$(TARGET_DIR)/$(NAME).vst/Contents/%)
vst3files += $(BUNDLE_RESOURCES:%=$(TARGET_DIR)/$(NAME).vst3/Contents/%)
clapfiles += $(BUNDLE_RESOURCES:%=$(TARGET_DIR)/$(NAME).clap/Contents/%)
endif

ifeq ($(WASM),true)
jackfiles += $(TARGET_DIR)/$(NAME).html
endif

ifneq ($(HAVE_DGL),true)
dssi_ui =
lv2_ui =
DGL_LIBS =
OBJS_UI =
endif

ifneq ($(HAVE_LIBLO),true)
dssi_ui =
endif

# ---------------------------------------------------------------------------------------------------------------------
# Set plugin symbols to export

ifeq ($(MACOS),true)
SYMBOLS_AU     = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/au.exp
SYMBOLS_CLAP   = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/clap.exp
SYMBOLS_DSSI   = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/dssi.exp
SYMBOLS_LADSPA = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/ladspa.exp
SYMBOLS_LV2    = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/lv2.exp
SYMBOLS_LV2DSP = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/lv2-dsp.exp
SYMBOLS_LV2UI  = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/lv2-ui.exp
SYMBOLS_MAPI   = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/mapi.exp
SYMBOLS_VST2   = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/vst2.exp
SYMBOLS_VST3   = -Wl,-exported_symbols_list,$(DAF_PATH)/utils/symbols/vst3.exp
else ifeq ($(WASM),true)
SYMBOLS_CLAP   = -sEXPORTED_FUNCTIONS="['clap_entry']"
SYMBOLS_DSSI   = -sEXPORTED_FUNCTIONS="['ladspa_descriptor','dssi_descriptor']"
SYMBOLS_LADSPA = -sEXPORTED_FUNCTIONS="['ladspa_descriptor']"
SYMBOLS_LV2    = -sEXPORTED_FUNCTIONS="['lv2_descriptor','lv2_generate_ttl','lv2ui_descriptor']"
SYMBOLS_LV2DSP = -sEXPORTED_FUNCTIONS="['lv2_descriptor','lv2_generate_ttl']"
SYMBOLS_LV2UI  = -sEXPORTED_FUNCTIONS="['lv2ui_descriptor']"
SYMBOLS_MAPI   = -sEXPORTED_FUNCTIONS="['_mapi_create','_mapi_process','_mapi_set_parameter','_mapi_set_state','_mapi_destroy']"
SYMBOLS_VST2   = -sEXPORTED_FUNCTIONS="['VSTPluginMain']"
SYMBOLS_VST3   = -sEXPORTED_FUNCTIONS="['GetPluginFactory','ModuleEntry','ModuleExit']"
else ifeq ($(WINDOWS),true)
SYMBOLS_CLAP   = $(DAF_PATH)/utils/symbols/clap.def
SYMBOLS_DSSI   = $(DAF_PATH)/utils/symbols/dssi.def
SYMBOLS_LADSPA = $(DAF_PATH)/utils/symbols/ladspa.def
SYMBOLS_LV2    = $(DAF_PATH)/utils/symbols/lv2.def
SYMBOLS_LV2DSP = $(DAF_PATH)/utils/symbols/lv2-dsp.def
SYMBOLS_LV2UI  = $(DAF_PATH)/utils/symbols/lv2-ui.def
SYMBOLS_MAPI   = $(DAF_PATH)/utils/symbols/mapi.def
SYMBOLS_VST2   = $(DAF_PATH)/utils/symbols/vst2.def
SYMBOLS_VST3   = $(DAF_PATH)/utils/symbols/vst3.def
else ifneq ($(DEBUG),true)
SYMBOLS_CLAP   = -Wl,--version-script=$(DAF_PATH)/utils/symbols/clap.version
SYMBOLS_DSSI   = -Wl,--version-script=$(DAF_PATH)/utils/symbols/dssi.version
SYMBOLS_LADSPA = -Wl,--version-script=$(DAF_PATH)/utils/symbols/ladspa.version
SYMBOLS_LV2    = -Wl,--version-script=$(DAF_PATH)/utils/symbols/lv2.version
SYMBOLS_LV2DSP = -Wl,--version-script=$(DAF_PATH)/utils/symbols/lv2-dsp.version
SYMBOLS_LV2UI  = -Wl,--version-script=$(DAF_PATH)/utils/symbols/lv2-ui.version
SYMBOLS_MAPI   = -Wl,--version-script=$(DAF_PATH)/utils/symbols/mapi.version
SYMBOLS_VST2   = -Wl,--version-script=$(DAF_PATH)/utils/symbols/vst2.version
SYMBOLS_VST3   = -Wl,--version-script=$(DAF_PATH)/utils/symbols/vst3.version
endif

# ---------------------------------------------------------------------------------------------------------------------
# Runtime test build

ifeq ($(DAF_RUNTIME_TESTING),true)
BUILD_CXX_FLAGS += -DDAF_RUNTIME_TESTING -Wno-pmf-conversions
endif

# ---------------------------------------------------------------------------------------------------------------------
# all needs to be first

all:

# ---------------------------------------------------------------------------------------------------------------------
# Common

$(BUILD_DIR)/%.S.o: %.S
	-@mkdir -p "$(shell dirname $@)"
	@echo "Compiling $<"
	@$(CC) $< $(BUILD_C_FLAGS) -c -o $@

$(BUILD_DIR)/%.c.o: %.c
	-@mkdir -p "$(shell dirname $@)"
	@echo "Compiling $<"
	$(SILENT)$(CC) $< $(BUILD_C_FLAGS) -c -o $@

$(BUILD_DIR)/%.cc.o: %.cc
	-@mkdir -p "$(shell dirname $@)"
	@echo "Compiling $<"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -c -o $@

$(BUILD_DIR)/%.cpp.o: %.cpp
	-@mkdir -p "$(shell dirname $@)"
	@echo "Compiling $<"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -c -o $@

$(BUILD_DIR)/%.m.o: %.m
	-@mkdir -p "$(shell dirname $@)"
	@echo "Compiling $<"
	$(SILENT)$(CC) $< $(BUILD_C_FLAGS) -ObjC -c -o $@

$(BUILD_DIR)/%.mm.o: %.mm
	-@mkdir -p "$(shell dirname $@)"
	@echo "Compiling $<"
	$(SILENT)$(CC) $< $(BUILD_CXX_FLAGS) -ObjC++ -c -o $@

clean:
	rm -rf $(BUILD_DIR)
ifeq ($(DAF_BUILD_DIR),)
	rm -rf $(BASE_PATH)/build-modgui/$(NAME)
	rm -rf $(DAF_PATH)/build-modgui
endif
	rm -rf $(TARGET_DIR)/$(NAME)
	rm -rf $(TARGET_DIR)/$(NAME)-*
	rm -rf $(TARGET_DIR)/$(NAME).clap
	rm -rf $(TARGET_DIR)/$(NAME).component
	rm -rf $(TARGET_DIR)/$(NAME).lv2
	rm -rf $(TARGET_DIR)/$(NAME).vst
	rm -rf $(TARGET_DIR)/$(NAME).vst3

# ---------------------------------------------------------------------------------------------------------------------
# DGL

DGL_POSSIBLE_DEPS = \
	$(DAF_PATH)/dgl/*.* \
	$(DAF_PATH)/dgl/src/*.* \
	$(DAF_PATH)/dgl/src/nanovg/*.* \
	$(DAF_PATH)/dgl/src/pugl-extra/*.* \
	$(DAF_PATH)/dgl/src/pugl-upstream/include/pugl/*.* \
	$(DAF_PATH)/dgl/src/pugl-upstream/src/*.*

$(DGL_BUILD_DIR)/libdgl-cairo.a: $(DGL_POSSIBLE_DEPS)
	$(MAKE) -C $(DAF_PATH)/dgl cairo

$(DGL_BUILD_DIR)/libdgl-gles2.a: $(DGL_POSSIBLE_DEPS)
	$(MAKE) -C $(DAF_PATH)/dgl gles2 USE_GLES2=true

$(DGL_BUILD_DIR)/libdgl-gles3.a: $(DGL_POSSIBLE_DEPS)
	$(MAKE) -C $(DAF_PATH)/dgl gles3 USE_GLES3=true

$(DGL_BUILD_DIR)/libdgl-opengl.a: $(DGL_POSSIBLE_DEPS)
	$(MAKE) -C $(DAF_PATH)/dgl opengl

$(DGL_BUILD_DIR)/libdgl-opengl3.a: $(DGL_POSSIBLE_DEPS)
	$(MAKE) -C $(DAF_PATH)/dgl opengl3

$(DGL_BUILD_DIR)/libdgl-stub.a: $(DGL_POSSIBLE_DEPS)
	$(MAKE) -C $(DAF_PATH)/dgl stub

$(DGL_BUILD_DIR)/libdgl-vulkan.a: $(DGL_POSSIBLE_DEPS)
	$(MAKE) -C $(DAF_PATH)/dgl vulkan

# ---------------------------------------------------------------------------------------------------------------------

$(BUILD_DIR)/DafPluginMain_%_single_obj.cpp.o: $(DAF_PATH)/daf/DafPluginMain.cpp $(EXTRA_DEPENDENCIES) $(EXTRA_DSP_DEPENDENCIES)
	-@mkdir -p $(BUILD_DIR)
	@echo "Compiling DafPluginMain.cpp ($*)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -DDAF_PLUGIN_TARGET_$* -DDAF_PLUGIN_AND_UI_IN_SINGLE_OBJECT=1 -c -o $@

$(BUILD_DIR)/DafPluginMain_%.cpp.o: $(DAF_PATH)/daf/DafPluginMain.cpp $(EXTRA_DEPENDENCIES) $(EXTRA_DSP_DEPENDENCIES)
	-@mkdir -p $(BUILD_DIR)
	@echo "Compiling DafPluginMain.cpp ($*)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -DDAF_PLUGIN_TARGET_$* -c -o $@

$(BUILD_DIR)/DafUIMain_%_single_obj.cpp.o: $(DAF_PATH)/daf/DafUIMain.cpp $(EXTRA_DEPENDENCIES) $(EXTRA_UI_DEPENDENCIES)
	-@mkdir -p $(BUILD_DIR)
	@echo "Compiling DafUIMain.cpp ($*)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -DDAF_PLUGIN_TARGET_$* -DDAF_PLUGIN_AND_UI_IN_SINGLE_OBJECT=1 -c -o $@

$(BUILD_DIR)/DafUIMain_%.cpp.o: $(DAF_PATH)/daf/DafUIMain.cpp $(EXTRA_DEPENDENCIES) $(EXTRA_UI_DEPENDENCIES)
	-@mkdir -p $(BUILD_DIR)
	@echo "Compiling DafUIMain.cpp ($*)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -DDAF_PLUGIN_TARGET_$* -c -o $@

$(BUILD_DIR)/DafUI_macOS_%.mm.o: $(DAF_PATH)/daf/DafUI_macOS.mm $(EXTRA_DEPENDENCIES) $(EXTRA_UI_DEPENDENCIES)
	-@mkdir -p $(BUILD_DIR)
	@echo "Compiling DafUI_macOS.mm ($*)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -ObjC++ -c -o $@

$(BUILD_DIR)/DafUI_win32.cpp.o: $(DAF_PATH)/daf/DafUI_win32.cpp $(EXTRA_DEPENDENCIES) $(EXTRA_UI_DEPENDENCIES)
	-@mkdir -p $(BUILD_DIR)
	@echo "Compiling DafUI_win32.cpp ($*)"
	$(SILENT)$(CXX) $< $(BUILD_CXX_FLAGS) -std=gnu++17 -c -o $@

$(BUILD_DIR)/DafPluginMain_AU.cpp.o: BUILD_CXX_FLAGS += -ObjC++

$(BUILD_DIR)/DafPluginMain_JACK.cpp.o: BUILD_CXX_FLAGS += $(JACK_FLAGS)

$(BUILD_DIR)/DafUIMain_AU.cpp.o: BUILD_CXX_FLAGS += -ObjC++

$(BUILD_DIR)/DafUIMain_DSSI.cpp.o: BUILD_CXX_FLAGS += $(LIBLO_FLAGS)

# ---------------------------------------------------------------------------------------------------------------------
# JACK

jack: $(jack) $(jackfiles)

ifeq ($(HAVE_DGL),true)
$(jack): $(OBJS_DSP) $(OBJS_UI) $(BUILD_DIR)/DafPluginMain_JACK.cpp.o $(BUILD_DIR)/DafUIMain_JACK.cpp.o $(DGL_LIB)
else
$(jack): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_JACK.cpp.o
endif
	-@mkdir -p $(shell dirname $@)
	@echo "Creating JACK standalone for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) $(JACK_LIBS) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# LADSPA

ladspa: $(ladspa_dsp)

$(ladspa_dsp): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_LADSPA.cpp.o
	-@mkdir -p $(shell dirname $@)
	@echo "Creating LADSPA plugin for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(SHARED) $(SYMBOLS_LADSPA) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# DSSI

dssi:     $(dssi_dsp) $(dssi_ui)
dssi_dsp: $(dssi_dsp)
dssi_ui:  $(dssi_ui)

$(dssi_dsp): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_DSSI.cpp.o
	-@mkdir -p $(shell dirname $@)
	@echo "Creating DSSI plugin library for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(SHARED) $(SYMBOLS_DSSI) -o $@

$(dssi_ui): $(OBJS_UI) $(BUILD_DIR)/DafUIMain_DSSI.cpp.o $(DGL_LIB)
	-@mkdir -p $(shell dirname $@)
	@echo "Creating DSSI UI for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) $(LIBLO_LIBS) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# LV2

lv2: $(lv2)
lv2_dsp: $(lv2_dsp)
lv2_sep: $(lv2_dsp) $(lv2_ui)

ifeq ($(HAVE_DGL),true)
$(lv2): $(OBJS_DSP) $(OBJS_UI) $(BUILD_DIR)/DafPluginMain_LV2_single_obj.cpp.o $(BUILD_DIR)/DafUIMain_LV2_single_obj.cpp.o $(DGL_LIB) $(DGL_LIB_SHARED)
else
$(lv2): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_LV2.cpp.o
endif
	-@mkdir -p $(shell dirname $@)
	@echo "Creating LV2 plugin for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) $(SHARED) $(SYMBOLS_LV2) -o $@

$(lv2_dsp): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_LV2.cpp.o
	-@mkdir -p $(shell dirname $@)
	@echo "Creating LV2 plugin library for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(SHARED) $(SYMBOLS_LV2DSP) -o $@

$(lv2_ui): $(OBJS_UI) $(BUILD_DIR)/DafUIMain_LV2.cpp.o $(DGL_LIB) $(DGL_LIB_SHARED)
	-@mkdir -p $(shell dirname $@)
	@echo "Creating LV2 plugin UI for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) $(SHARED) $(SYMBOLS_LV2UI) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# LV2 modgui

ifeq ($(MODGUI_BUILD),true)
ifeq ($(MODGUI_CLASS_NAME),)
$(error MODGUI_CLASS_NAME undefined)
endif
endif

# clear all possible flags coming from DAF, while keeping any extra flags specified for this build
MODGUI_IGNORED_FLAGS  = -fdata-sections
MODGUI_IGNORED_FLAGS += -ffast-math
MODGUI_IGNORED_FLAGS += -ffunction-sections
MODGUI_IGNORED_FLAGS += -fno-gnu-unique
MODGUI_IGNORED_FLAGS += -fprefetch-loop-arrays
MODGUI_IGNORED_FLAGS += -fvisibility=hidden
MODGUI_IGNORED_FLAGS += -fvisibility-inlines-hidden
MODGUI_IGNORED_FLAGS += -fPIC
MODGUI_IGNORED_FLAGS += -ldl
MODGUI_IGNORED_FLAGS += -mfpmath=sse
MODGUI_IGNORED_FLAGS += -msse
MODGUI_IGNORED_FLAGS += -msse2
MODGUI_IGNORED_FLAGS += -mtune=generic
MODGUI_IGNORED_FLAGS += -pipe
MODGUI_IGNORED_FLAGS += -std=gnu99
MODGUI_IGNORED_FLAGS += -std=gnu++11
MODGUI_IGNORED_FLAGS += -DDAF_PLUGIN_MODGUI_CLASS_NAME='"$(MODGUI_CLASS_NAME)"'
MODGUI_IGNORED_FLAGS += -DDGL_OPENGL
MODGUI_IGNORED_FLAGS += -DGL_SILENCE_DEPRECATION=1
MODGUI_IGNORED_FLAGS += -DHAVE_ALSA
MODGUI_IGNORED_FLAGS += -DHAVE_DGL
MODGUI_IGNORED_FLAGS += -DHAVE_JACK
MODGUI_IGNORED_FLAGS += -DHAVE_LIBLO
MODGUI_IGNORED_FLAGS += -DHAVE_OPENGL
MODGUI_IGNORED_FLAGS += -DHAVE_PULSEAUDIO
MODGUI_IGNORED_FLAGS += -DHAVE_RTAUDIO
MODGUI_IGNORED_FLAGS += -DHAVE_SDL2
MODGUI_IGNORED_FLAGS += -DNDEBUG
MODGUI_IGNORED_FLAGS += -DPIC
MODGUI_IGNORED_FLAGS += -I.
MODGUI_IGNORED_FLAGS += -I$(DAF_PATH)/daf
MODGUI_IGNORED_FLAGS += -I$(DAF_PATH)/dgl
MODGUI_IGNORED_FLAGS += -I$(MOD_WORKDIR)/modduo-static/staging/usr/include
MODGUI_IGNORED_FLAGS += -I$(MOD_WORKDIR)/modduox-static/staging/usr/include
MODGUI_IGNORED_FLAGS += -I$(MOD_WORKDIR)/moddwarf/staging/usr/include
MODGUI_IGNORED_FLAGS += -L$(MOD_WORKDIR)/modduo-static/staging/usr/lib
MODGUI_IGNORED_FLAGS += -L$(MOD_WORKDIR)/modduox-static/staging/usr/lib
MODGUI_IGNORED_FLAGS += -L$(MOD_WORKDIR)/moddwarf/staging/usr/lib
MODGUI_IGNORED_FLAGS += -MD
MODGUI_IGNORED_FLAGS += -MP
MODGUI_IGNORED_FLAGS += -O2
MODGUI_IGNORED_FLAGS += -O3
MODGUI_IGNORED_FLAGS += -Wall
MODGUI_IGNORED_FLAGS += -Wextra
MODGUI_IGNORED_FLAGS += -Wl,-O1,--as-needed,--gc-sections
MODGUI_IGNORED_FLAGS += -Wl,-dead_strip,-dead_strip_dylibs
MODGUI_IGNORED_FLAGS += -Wl,-x
MODGUI_IGNORED_FLAGS += -Wl,--gc-sections
MODGUI_IGNORED_FLAGS += -Wl,--no-undefined
MODGUI_IGNORED_FLAGS += -Wl,--strip-all
MODGUI_IGNORED_FLAGS += -Wno-deprecated-declarations
MODGUI_IGNORED_FLAGS += $(DGL_FLAGS)
MODGUI_CFLAGS = $(filter-out $(MODGUI_IGNORED_FLAGS),$(BUILD_C_FLAGS)) -D__MOD_DEVICES__
MODGUI_CXXFLAGS = $(filter-out $(MODGUI_IGNORED_FLAGS),$(BUILD_CXX_FLAGS)) -D__MOD_DEVICES__
MODGUI_LDFLAGS = $(filter-out $(MODGUI_IGNORED_FLAGS),$(LINK_FLAGS))

$(TARGET_DIR)/$(NAME).lv2/modgui/module.js: $(OBJS_UI) $(BUILD_DIR)/DafUIMain_LV2.cpp.o $(DGL_LIB)
	-@mkdir -p $(shell dirname $@)
	@echo "Creating LV2 plugin modgui for $(NAME)"
	$(SILENT)$(CXX) $^ $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) \
		-sALLOW_MEMORY_GROWTH -sALLOW_TABLE_GROWTH -sDISABLE_DEPRECATED_FIND_EVENT_TARGET_BEHAVIOR=0 -sLZ4=1 \
		-sMODULARIZE=1 -sMAIN_MODULE=2 \
		-sEXPORTED_FUNCTIONS="['_malloc','_free','_modgui_init','_modgui_param_set','_modgui_patch_set','_modgui_cleanup']" \
		-sEXPORTED_RUNTIME_METHODS=['addFunction','lengthBytesUTF8','stringToUTF8','UTF8ToString'] \
		-sEXPORT_NAME="Module_$(MODGUI_CLASS_NAME)" \
		-o $@

modgui:
	$(MAKE) $(TARGET_DIR)/$(NAME).lv2/modgui/module.js \
		EXE_WRAPPER= \
		HAVE_OPENGL=true \
		MODGUI_BUILD=true \
		NOOPT=true \
		PKG_CONFIG=false \
		USE_GLES2=true \
		AR=emar \
		CC=emcc \
		CXX=em++ \
		CFLAGS="-O3 $(MODGUI_CFLAGS)" \
		CXXFLAGS="-O3 $(MODGUI_CXXFLAGS)" \
		LDFLAGS="-O3 $(MODGUI_LDFLAGS)"

.PHONY: modgui

# ---------------------------------------------------------------------------------------------------------------------
# VST2

vst2 vst: $(vst2) $(vst2files)

ifeq ($(HAVE_DGL),true)
$(vst2): $(OBJS_DSP) $(OBJS_UI) $(BUILD_DIR)/DafPluginMain_VST2.cpp.o $(BUILD_DIR)/DafUIMain_VST2.cpp.o $(DGL_LIB) $(DGL_LIB_SHARED)
else
$(vst2): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_VST2.cpp.o
endif
	-@mkdir -p $(shell dirname $@)
	@echo "Creating VST2 plugin for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) $(SHARED) $(SYMBOLS_VST2) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# The VST3 and CLAP wrappers count the host's entry calls under a mutex, with a UI or without one. glibc 2.34 and later
# have the calls for it in libc, but older ones keep them in libpthread.

ifneq ($(HAIKU),true)
ifneq ($(WASM),true)
VST3_LIBS = -lpthread
CLAP_LIBS = -lpthread
endif
endif

# ---------------------------------------------------------------------------------------------------------------------
# VST3

vst3: $(vst3) $(vst3files)

ifeq ($(HAVE_DGL),true)
$(vst3): $(OBJS_DSP) $(OBJS_UI) $(BUILD_DIR)/DafPluginMain_VST3.cpp.o $(BUILD_DIR)/DafUIMain_VST3.cpp.o $(DGL_LIB) $(DGL_LIB_SHARED)
else
$(vst3): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_VST3.cpp.o
endif
	-@mkdir -p $(shell dirname $@)
	@echo "Creating VST3 plugin for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) $(VST3_LIBS) $(SHARED) $(SYMBOLS_VST3) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# CLAP

clap: $(clap) $(clapfiles)

ifeq ($(HAVE_DGL),true)
$(clap): $(OBJS_DSP) $(OBJS_UI) $(BUILD_DIR)/DafPluginMain_CLAP.cpp.o $(BUILD_DIR)/DafUIMain_CLAP.cpp.o $(DGL_LIB) $(DGL_LIB_SHARED)
else
$(clap): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_CLAP.cpp.o
endif
	-@mkdir -p $(shell dirname $@)
	@echo "Creating CLAP plugin for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) $(CLAP_LIBS) $(SHARED) $(SYMBOLS_CLAP) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# AU

au: $(au) $(aufiles)

ifeq ($(HAVE_DGL),true)
$(au): $(OBJS_DSP) $(OBJS_UI) $(BUILD_DIR)/DafPluginMain_AU.cpp.o $(BUILD_DIR)/DafUIMain_AU.cpp.o $(DGL_LIB)
else
$(au): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_AU.cpp.o
endif
	-@mkdir -p $(shell dirname $@)
	@echo "Creating AU component for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) -framework AudioToolbox -framework AudioUnit -framework CoreFoundation $(SHARED) $(SYMBOLS_AU) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# MAPI

mapi: $(mapi)

$(mapi): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_MAPI.cpp.o
	-@mkdir -p $(shell dirname $@)
	@echo "Creating MAPI for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) $(MAPI_SHARED) $(SYMBOLS_MAPI) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# Export

ifeq ($(HAVE_DGL),true)
$(BUILD_DIR)/export$(APP_EXT): $(OBJS_DSP) $(OBJS_UI) $(BUILD_DIR)/DafPluginMain_EXPORT.cpp.o $(BUILD_DIR)/DafUIMain_EXPORT.cpp.o $(DGL_LIB)
else
$(BUILD_DIR)/export$(APP_EXT): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_EXPORT.cpp.o
endif
	-@mkdir -p $(shell dirname $@)
	@echo "Creating export tool for $(NAME)"
	$(SILENT)$(CXX) $^ $(BUILD_CXX_FLAGS) $(LINK_FLAGS) $(EXTRA_LIBS) $(EXTRA_DSP_LIBS) $(EXTRA_UI_LIBS) $(DGL_LIBS) -o $@

# ---------------------------------------------------------------------------------------------------------------------
# Static

static: $(static)

ifeq ($(HAVE_DGL),true)
$(static): $(OBJS_DSP) $(OBJS_UI) $(BUILD_DIR)/DafPluginMain_STATIC.cpp.o $(BUILD_DIR)/DafUIMain_STATIC.cpp.o
else
$(static): $(OBJS_DSP) $(BUILD_DIR)/DafPluginMain_STATIC.cpp.o
endif
	-@mkdir -p $(shell dirname $@)
	@echo "Creating static library for $(NAME)"
	$(SILENT)rm -f $@
	$(SILENT)$(AR) crs $@ $^

# ---------------------------------------------------------------------------------------------------------------------
# macOS files

ifeq ($(MACOS),true)

$(TARGET_DIR)/%.app/Contents/Info.plist: $(DAF_PATH)/utils/plugin.app/Contents/Info.plist
	-@mkdir -p $(shell dirname $@)
	$(SILENT)sed -e "s/@INFO_PLIST_PROJECT_NAME@/$(NAME)/" $< > $@

$(TARGET_DIR)/%/Contents/Info.plist: $(DAF_PATH)/utils/plugin.bundle/Contents/Info.plist
	-@mkdir -p $(shell dirname $@)
	$(SILENT)sed -e "s/@INFO_PLIST_PROJECT_NAME@/$(NAME)/" $< > $@

$(TARGET_DIR)/%/Contents/PkgInfo: $(DAF_PATH)/utils/plugin.bundle/Contents/PkgInfo
	-@mkdir -p $(shell dirname $@)
	$(SILENT)cp $< $@

$(TARGET_DIR)/%/Resources/empty.lproj: $(DAF_PATH)/utils/plugin.bundle/Contents/Resources/empty.lproj
	-@mkdir -p $(shell dirname $@)
	$(SILENT)cp $< $@

endif

# ---------------------------------------------------------------------------------------------------------------------
# wasm files

ifeq ($(WASM),true)

$(TARGET_DIR)/$(NAME).html: $(DAF_PATH)/utils/emscripten.html.in
	-@mkdir -p $(shell dirname $@)
	$(SILENT)sed -e 's|@NAME@|$(NAME)|g' $< > $@

endif

# ---------------------------------------------------------------------------------------------------------------------
# auto-generated format-specific files

$(TARGET_DIR)/$(NAME).component/Contents/Info.plist: $(BUILD_DIR)/export$(APP_EXT)
	-@mkdir -p $(shell dirname $@)
	cd $(TARGET_DIR)/$(NAME).component/Contents && $(abspath $<) "$(NAME)"

# ---------------------------------------------------------------------------------------------------------------------

-include $(OBJS_DSP:%.o=%.d)
ifneq ($(UI_TYPE),)
-include $(OBJS_UI:%.o=%.d)
endif

-include $(BUILD_DIR)/DafPluginMain_AU.cpp.d
-include $(BUILD_DIR)/DafPluginMain_CLAP.cpp.d
-include $(BUILD_DIR)/DafPluginMain_DSSI.cpp.d
-include $(BUILD_DIR)/DafPluginMain_Export.cpp.d
-include $(BUILD_DIR)/DafPluginMain_JACK.cpp.d
-include $(BUILD_DIR)/DafPluginMain_LADSPA.cpp.d
-include $(BUILD_DIR)/DafPluginMain_LV2.cpp.d
-include $(BUILD_DIR)/DafPluginMain_LV2_single_obj.cpp.d
-include $(BUILD_DIR)/DafPluginMain_MAPI.cpp.d
-include $(BUILD_DIR)/DafPluginMain_STATIC.cpp.d
-include $(BUILD_DIR)/DafPluginMain_VST2.cpp.d
-include $(BUILD_DIR)/DafPluginMain_VST3.cpp.d

-include $(BUILD_DIR)/DafUIMain_AU.cpp.d
-include $(BUILD_DIR)/DafUIMain_CLAP.cpp.d
-include $(BUILD_DIR)/DafUIMain_DSSI.cpp.d
-include $(BUILD_DIR)/DafUIMain_JACK.cpp.d
-include $(BUILD_DIR)/DafUIMain_LV2.cpp.d
-include $(BUILD_DIR)/DafUIMain_LV2_single_obj.cpp.d
-include $(BUILD_DIR)/DafUIMain_STATIC.cpp.d
-include $(BUILD_DIR)/DafUIMain_VST2.cpp.d
-include $(BUILD_DIR)/DafUIMain_VST3.cpp.d

# ---------------------------------------------------------------------------------------------------------------------
