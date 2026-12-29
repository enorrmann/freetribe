# Freetribe build.
#
#   make APP=polysynth MODULE=polysynth   CPU application with DSP module.
#   make RELEASE=1 APP=... MODULE=...     Optimised, in cpu/build/release.
#   make diag                             Hardware diagnostics, optimised.
#   make bootloader                       Standalone serial echo, on-chip RAM.
#   make test                             Tests which run on the host.
#   make load PORT="name"                 Send to device over TRS MIDI.
#   make report PORT="name"               Same with diagnostics, saves build/report.txt.
#   make firmware                         SYSTEM.VSB: hacktribe with diagnostics.
#   make try PORT="name"                  Same launch, without installing it.
#   make launch PORT="name"               Run what SYSTEM.VSB installed.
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

report firmware try launch: BINARY = cpu/build/release/cpu.bin

LAUNCHER := cpu/build/launcher.bin
LOAD = $(PYTHON) tools/load.py --hacktribe "$(HACKTRIBE)" --in "$(PORT)" --out "$(PORT_OUT)"

.PHONY: all dsp cpu diag launcher bootloader test load report firmware try launch clean

all: cpu

dsp:
	$(MAKE) -C dsp

cpu: dsp
	$(MAKE) -C cpu

diag: launcher
	$(MAKE) all APP=diag MODULE=default RELEASE=1

launcher:
	$(MAKE) -C cpu launcher

bootloader:
	$(MAKE) -C cpu BOOT=1

test:
	$(MAKE) -C test

load:
	$(LOAD) $(BINARY)

report:
	$(LOAD) --report build/report.txt $(BINARY)

# None of these builds anything, run `make diag` before.
firmware:
	$(PYTHON) tools/package.py --hacktribe "$(HACKTRIBE)" --launcher $(LAUNCHER) $(BINARY) build/SYSTEM.VSB

try:
	$(LOAD) --launcher $(LAUNCHER) --report build/report-try.txt $(BINARY)

launch:
	$(LOAD) --installed --launcher $(LAUNCHER) --report build/report-installed.txt $(BINARY)

clean:
	$(MAKE) -C dsp clean
	$(MAKE) -C cpu clean
