include ../Makefile.base.mk

SOURCES = src/AudioDevice.cpp
AUDIO_LIBS = -pthread

ifeq ($(LINUX),true)
ifeq ($(HAVE_ALSA),true)
SOURCES += src/AlsaAudio.cpp
AUDIO_FLAGS += -DDAF_AUDIO_ALSA $(shell $(PKG_CONFIG) --cflags alsa)
AUDIO_LIBS += $(shell $(PKG_CONFIG) --libs alsa)
endif
ifeq ($(shell $(PKG_CONFIG) --exists 'libpipewire-0.3 >= 0.3.48' && echo true),true)
SOURCES += src/PipeWireAudio.cpp
# Match CMake's system include paths for the PipeWire and SPA headers.
AUDIO_FLAGS += -DDAF_AUDIO_PIPEWIRE $(patsubst -I%,-isystem %,$(shell $(PKG_CONFIG) --cflags libpipewire-0.3))
AUDIO_LIBS += $(shell $(PKG_CONFIG) --libs libpipewire-0.3)
endif
endif

ifeq ($(MACOS),true)
SOURCES += src/CoreAudio.mm
AUDIO_FLAGS += -DDAF_AUDIO_COREAUDIO
AUDIO_LIBS += -framework CoreAudio -framework CoreFoundation -framework Foundation -framework AVFoundation
endif

ifeq ($(WINDOWS),true)
SOURCES += src/WasapiAudio.cpp
AUDIO_FLAGS += -DDAF_AUDIO_WASAPI
AUDIO_LIBS += -lole32 -luuid -lavrt
ifneq ($(strip $(DAF_ASIO_SDK)),)
SOURCES += src/AsioAudio.cpp
AUDIO_FLAGS += -DDAF_AUDIO_ASIO -isystem "$(DAF_ASIO_SDK)/common"
AUDIO_LIBS += -ladvapi32 -luser32 -lwinmm
endif
endif

OBJECTS = $(addprefix ../build/audio/,$(addsuffix .o,$(notdir $(SOURCES))))
LIBRARY = ../build/audio/libdaf-audio.a
BACKEND_CONFIG = ../build/audio/backends
EXAMPLE = ../build/audio/daf-audio-devices$(APP_EXT)
TEST = ../build/tests/AudioDevice$(APP_EXT)
COMPILE_FLAGS = $(filter-out -ffast-math,$(BUILD_CXX_FLAGS)) -I.. $(AUDIO_FLAGS)

all: $(LIBRARY) $(EXAMPLE)

test-bin: $(TEST)

$(BACKEND_CONFIG): FORCE_AUDIO_CONFIG
	@mkdir -p ../build/audio
	@printf '%s\n' $(SOURCES) "$(DAF_ASIO_SDK)" > $@.tmp
	@cmp -s $@.tmp $@ || mv $@.tmp $@
	@rm -f $@.tmp

$(LIBRARY): $(OBJECTS)
	@rm -f $@
	$(SILENT)$(AR) rcs $@ $^

../build/audio/%.cpp.o: src/%.cpp $(BACKEND_CONFIG)
	@mkdir -p ../build/audio
	$(SILENT)$(CXX) $(COMPILE_FLAGS) -c $< -o $@

../build/audio/%.mm.o: src/%.mm $(BACKEND_CONFIG)
	@mkdir -p ../build/audio
	$(SILENT)$(CXX) $(COMPILE_FLAGS) -c $< -o $@

$(EXAMPLE): example/Devices.cpp AudioDevice.hpp $(LIBRARY)
	$(SILENT)$(CXX) $(COMPILE_FLAGS) $< $(LIBRARY) $(LINK_FLAGS) $(AUDIO_LIBS) -o $@

$(TEST): ../tests/AudioDevice.cpp AudioDevice.hpp $(LIBRARY)
	@mkdir -p ../build/tests
	$(SILENT)$(CXX) $(COMPILE_FLAGS) $< $(LIBRARY) $(LINK_FLAGS) $(AUDIO_LIBS) -o $@

-include $(OBJECTS:.o=.d)

.PHONY: all test-bin FORCE_AUDIO_CONFIG
.DEFAULT_GOAL := all
