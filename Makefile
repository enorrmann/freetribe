# Freetribe build.
#
#   make APP=polysynth MODULE=polysynth   CPU application with DSP module.
#   make RELEASE=1 APP=... MODULE=...     Optimised, in cpu/build/release.
#   make diag                             Hardware diagnostics, optimised.
#   make bootloader                       Standalone serial echo, on-chip RAM.
#   make test                             Tests which run on the host.
#   make load PORT="name"                 Send to device over TRS MIDI.
#   make report PORT="name"               Same with diagnostics, saves report.txt.
#
# Local settings, such as toolchain location, go in config.mk (not tracked).

-include config.mk

ifndef MAKEFLAGS
CPUS ?= $(shell nproc)
MAKEFLAGS += -j $(CPUS) -l $(CPUS) -s
endif

# Command line and config.mk settings reach both sub-makes.
export BFIN_TOOLCHAIN BFIN_LIB OPTIMISE_CPU OPTIMISE_DSP MAP ANALYSE NEST_INT RELEASE

HACKTRIBE ?= ../hacktribe
PYTHON ?= python3
PORT ?=
PORT_OUT ?= $(PORT)

# What is sent to the device.
ifeq ($(RELEASE),1)
BINARY ?= cpu/build/release/cpu.bin
else
BINARY ?= cpu/build/cpu.bin
endif

report: BINARY = cpu/build/release/cpu.bin

.PHONY: all dsp cpu diag bootloader test load report clean

all: cpu

dsp:
	$(MAKE) -C dsp

cpu: dsp
	$(MAKE) -C cpu

diag:
	$(MAKE) all APP=diag MODULE=default RELEASE=1

bootloader:
	$(MAKE) -C cpu BOOT=1

test:
	$(MAKE) -C test

load:
	$(PYTHON) tools/load.py --hacktribe "$(HACKTRIBE)" --in "$(PORT)" --out "$(PORT_OUT)" $(BINARY)

report:
	$(PYTHON) tools/load.py --hacktribe "$(HACKTRIBE)" --in "$(PORT)" --out "$(PORT_OUT)" --report report.txt $(BINARY)

clean:
	$(MAKE) -C dsp clean
	$(MAKE) -C cpu clean
