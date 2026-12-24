#!/usr/bin/make -f
# Makefile for DAF #
# ---------------- #
# Created by falkTX
#

include Makefile.base.mk

all: dgl widgets examples gen
ifneq ($(WASM),true)
all: audio midi
endif

# ---------------------------------------------------------------------------------------------------------------------

# needed for some example plugins
export USE_FILE_BROWSER = true
export USE_WEB_VIEW = true

ifneq ($(CROSS_COMPILING),true)
CAN_GENERATE_TTL = true
else ifneq ($(EXE_WRAPPER),)
CAN_GENERATE_TTL = true
endif

dgl:
ifeq ($(HAVE_DGL),true)
	$(MAKE) -C dgl
endif

widgets: dgl
ifeq ($(HAVE_OPENGL),true)
	$(MAKE) -C widgets/tests
endif

audio:
	$(MAKE) -C audio

midi:
	$(MAKE) -C midi

examples: dgl
	$(MAKE) all -C examples/CVPort
	$(MAKE) all -C examples/FileHandling
	$(MAKE) all -C examples/Info
	$(MAKE) all -C examples/Latency
	$(MAKE) all -C examples/Meters
	$(MAKE) all -C examples/Metronome
	$(MAKE) all -C examples/MidiThrough
	$(MAKE) all -C examples/Parameters
	$(MAKE) all -C examples/SendNote
	$(MAKE) all -C examples/States
ifeq ($(HAVE_CAIRO),true)
	$(MAKE) all -C examples/CairoUI
endif
ifeq ($(HAVE_DGL),true)
	$(MAKE) all -C examples/EmbedExternalUI
	$(MAKE) all -C examples/WebMeters
endif

ifeq ($(CAN_GENERATE_TTL),true)
gen: examples utils/lv2_ttl_generator
	@$(CURDIR)/utils/generate-ttl.sh

utils/lv2_ttl_generator: utils/lv2-ttl-generator/lv2_ttl_generator.c
	$(MAKE) -C utils/lv2-ttl-generator
else
gen:
endif

tests: dgl
	$(MAKE) -C tests

ifneq ($(WASM),true)
tests: audio midi
endif

# ---------------------------------------------------------------------------------------------------------------------

clean:
	$(MAKE) clean -C widgets/tests
	$(MAKE) clean -C dgl
	$(MAKE) clean -C examples/CVPort
	$(MAKE) clean -C examples/CairoUI
	$(MAKE) clean -C examples/EmbedExternalUI
	$(MAKE) clean -C examples/FileHandling
	$(MAKE) clean -C examples/Info
	$(MAKE) clean -C examples/Latency
	$(MAKE) clean -C examples/Meters
	$(MAKE) clean -C examples/Metronome
	$(MAKE) clean -C examples/MidiThrough
	$(MAKE) clean -C examples/Parameters
	$(MAKE) clean -C examples/SendNote
	$(MAKE) clean -C examples/States
	$(MAKE) clean -C examples/WebMeters
	$(MAKE) clean -C utils/lv2-ttl-generator
	rm -rf bin build

# ---------------------------------------------------------------------------------------------------------------------

.PHONY: all clean dgl widgets audio midi examples tests
