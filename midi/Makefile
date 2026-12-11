include ../Makefile.base.mk

SOURCES = src/MidiDevice.cpp
MIDI_LIBS = -pthread

ifeq ($(LINUX),true)
ifeq ($(shell $(PKG_CONFIG) --exists alsa && echo true),true)
SOURCES += src/AlsaMidi.cpp
MIDI_FLAGS += -DDAF_MIDI_ALSA $(shell $(PKG_CONFIG) --cflags alsa)
MIDI_LIBS += $(shell $(PKG_CONFIG) --libs alsa)
endif
endif

ifeq ($(MACOS),true)
SOURCES += src/CoreMidi.mm
MIDI_FLAGS += -DDAF_MIDI_COREMIDI
MIDI_LIBS += -framework CoreMIDI -framework CoreFoundation
endif

ifeq ($(WINDOWS),true)
SOURCES += src/WinMmMidi.cpp
MIDI_FLAGS += -DDAF_MIDI_WINMM
MIDI_LIBS += -lwinmm
endif

OBJECTS = $(addprefix ../build/midi/,$(addsuffix .o,$(notdir $(SOURCES))))
LIBRARY = ../build/midi/libdaf-midi.a
BACKEND_CONFIG = ../build/midi/backends
TEST = ../build/tests/MidiDevice$(APP_EXT)
COMPILE_FLAGS = $(BUILD_CXX_FLAGS) -I.. $(MIDI_FLAGS)

all: $(LIBRARY)

test-bin: $(TEST)

$(BACKEND_CONFIG): FORCE_MIDI_CONFIG
	@mkdir -p ../build/midi
	@printf '%s\n' $(SOURCES) > $@.tmp
	@cmp -s $@.tmp $@ || mv $@.tmp $@
	@rm -f $@.tmp

$(LIBRARY): $(OBJECTS)
	@rm -f $@
	$(SILENT)$(AR) rcs $@ $^

../build/midi/%.cpp.o: src/%.cpp $(BACKEND_CONFIG)
	@mkdir -p ../build/midi
	$(SILENT)$(CXX) $(COMPILE_FLAGS) -c $< -o $@

../build/midi/%.mm.o: src/%.mm $(BACKEND_CONFIG)
	@mkdir -p ../build/midi
	$(SILENT)$(CXX) $(COMPILE_FLAGS) -c $< -o $@

$(TEST): ../tests/MidiDevice.cpp MidiDevice.hpp src/MidiBackends.hpp $(LIBRARY)
	@mkdir -p ../build/tests
	$(SILENT)$(CXX) $(COMPILE_FLAGS) $< $(LIBRARY) $(LINK_FLAGS) $(MIDI_LIBS) -o $@

-include $(OBJECTS:.o=.d)

.PHONY: all test-bin FORCE_MIDI_CONFIG
.DEFAULT_GOAL := all
